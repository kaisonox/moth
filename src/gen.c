/* SPDX-License-Identifier: GPL-2.0-only */
/* The syntax tree into instructions, checking types and places on the way.
   One program for the top level, and one for each function literal a host
   function takes. Jumps only go forward: a loop is copies of its body, or
   its body once between a LOOP and a NEXT the VM repeats (gen_loop.c). */
#include "gen_int.h"

int gen_fail(gen_comp *g, const lang_node *n, const char *what)
{
    return LANG_FAIL_AT(g->e, n, what);
}

int gen_fail_plain(gen_comp *g, const lang_node *n, const char *what)
{
    return lang_fail(g->e, n->line, n->col, what, 0, 0);
}

/* `size` bytes of the compile arena, zeroed, or 0 with the chunk refused at
   `at`, or at the line being compiled where `at` is 0. */
void *gen_new(gen_comp *g, const lang_node *at, uint32_t size)
{
    void *p = lang_new(g->ar, size);

    if (p == 0)
        lang_fail(g->e, at != 0 ? at->line : g->line, at != 0 ? at->col : 0,
                  "the chunk is past the compile arena", 0, 0);
    return p;
}

/* An error about a whole expression points at where it starts. */
int gen_fail_start(gen_comp *g, const lang_node *n, const char *what)
{
    while (n->kind == N_CALL || n->kind == N_DOT || n->kind == N_BINARY)
        n = n->a;
    return gen_fail_plain(g, n, what);
}

/* ---- the instruction buffer ----------------------------------------------- */

int gen_emit(gen_comp *g, gen_code *c, moth_insn in)
{
    if (c->n == c->cap) {
        uint32_t cap = c->cap ? c->cap * 2 : 64;
        moth_insn *p;
        uint32_t i;

        if (c->cap >= g->max_insns)
            return lang_fail(g->e, g->line, 0, "a program past the instructions it may have", 0, 0);
        if (cap > g->max_insns)
            cap = g->max_insns;
        if ((p = g->a->alloc(g->a->ud, (size_t)cap * sizeof(*p))) == 0)
            return lang_fail(g->e, g->line, 0, "no memory for the code", 0, 0);
        for (i = 0; i < c->n; i++)
            p[i] = c->insns[i];
        if (c->insns != 0)
            g->a->free(g->a->ud, c->insns);
        c->insns = p;
        c->cap = cap;
    }
    c->insns[c->n++] = in;
    return 0;
}

gen_label *gen_label_new(gen_comp *g)
{
    gen_label *l = gen_new(g, 0, sizeof(*l));

    if (l == 0)
        return 0;
    l->head = -1;
    l->pos = -1;
    return l;
}

/* A jump to a label not placed yet: off holds the previous jump to it. */
int gen_jump(gen_comp *g, gen_code *c, uint8_t op, int dst, int src, int32_t imm, gen_label *l)
{
    moth_insn in = GEN_INSN(op, dst < 0 ? 0 : dst, src < 0 ? 0 : src, l->head, imm);

    l->head = (int32_t)c->n;
    return gen_emit(g, c, in);
}

void gen_place(gen_code *c, gen_label *l)
{
    int32_t j = l->head;

    l->pos = (int32_t)c->n;
    while (j >= 0) {
        int32_t prev = c->insns[j].off;

        c->insns[j].off = (int16_t)(l->pos - j - 1);
        j = prev;
    }
    l->head = -1;
}

/* ---- registers and the frame ---------------------------------------------- */

static const int gen_pool_fn[] = { 7, 8, 9, 0, 1, 2, 3, 4, 5 };
static const int gen_pool_top[] = { 6, 7, 8, 9, 0, 1, 2, 3, 4, 5 };

int gen_reg(gen_comp *g, gen_code *c, const lang_node *at)
{
    const int *pool = c->in_fn ? gen_pool_fn : gen_pool_top;
    int n = c->in_fn ? 9 : 10, i;

    for (i = 0; i < n; i++)
        if (!(c->busy & (1u << pool[i]))) {
            c->busy |= (uint16_t)(1u << pool[i]);
            return pool[i];
        }
    gen_fail_plain(g, at, "an expression that needs more than ten registers");
    return GEN_NOREG;
}

void gen_free(gen_code *c, gen_val *v)
{
    if (!gen_konst(v) && v->reg >= 0)
        gen_reg_free(c, v->reg);
    v->reg = GEN_NOREG;
}

int gen_slot(gen_comp *g, gen_code *c, const lang_node *at)
{
    c->frame += 8;
    if (c->frame > MOTH_STACK)
        return gen_fail_plain(g, at, "a program's values past its 512-byte stack"), 0;
    if (c->frame > c->frame_max)
        c->frame_max = c->frame;
    return -(int)c->frame;
}

/* `size` bytes of the frame, whole slots, that an address will reach: where
   the lowest is, or 0 when the stack has no room for them. */
int gen_held(gen_code *c, uint32_t size)
{
    uint32_t i;

    if (c->frame + size > MOTH_STACK)
        return 0;
    for (i = c->frame / 8; i < (c->frame + size) / 8; i++)
        c->held |= 1ull << i;
    c->frame += size;
    if (c->frame > c->frame_max)
        c->frame_max = c->frame;
    return -(int)c->frame;
}

int gen_fits32(int64_t k)
{
    return k >= -2147483648LL && k <= 2147483647LL;
}

int gen_mov_k(gen_comp *g, gen_code *c, int dst, int64_t k)
{
    if (gen_fits32(k))
        return gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_K | ISA_MOV, dst, 0, 0, k));
    if (gen_emit(g, c, GEN_INSN(ISA_LD_IMM64, dst, 0, 0, (int32_t)(uint32_t)k)) != 0)
        return -1;
    return gen_emit(g, c, GEN_INSN(0, 0, 0, 0, (int32_t)(uint32_t)((uint64_t)k >> 32)));
}

/* Into a register, whatever it was. */
int gen_inreg(gen_comp *g, gen_code *c, gen_val *v, const lang_node *at)
{
    int r;

    if (!gen_konst(v))
        return 0;
    if ((r = gen_reg(g, c, at)) < 0 || gen_mov_k(g, c, r, v->k) != 0)
        return -1;
    v->known = GEN_AT_RUN;
    v->reg = r;
    return 0;
}

int gen_map_addr(gen_comp *g, gen_code *c, int dst, uint32_t map, uint32_t off)
{
    if (gen_emit(g, c, GEN_INSN(ISA_LD_IMM64, dst, ISA_PSEUDO_MAP_VALUE, 0, map)) != 0)
        return -1;
    return gen_emit(g, c, GEN_INSN(0, 0, 0, 0, off));
}

/* ---- names ---------------------------------------------------------------- */

gen_local *gen_local_find(gen_code *c, const char *s, uint32_t n)
{
    gen_local *l;

    for (l = c->locals; l != 0; l = l->next)
        if (l->nlen == n && lang_same(l->name, s, n))
            return l;
    return 0;
}

static const chunk_name *gen_state_find(gen_comp *g, const char *s, uint32_t n)
{
    uint32_t i;

    for (i = 0; i < g->s->nnames; i++)
        if (g->s->names[i].space == g->space && g->s->names[i].nlen == n &&
            lang_same(g->s->names[i].name, s, n))
            return &g->s->names[i];
    return 0;
}

/* A name of the state by name, of whatever kind: this chunk's, or one the
   state has, which it takes a copy of here. 0 if neither has it, or with e
   set when the arena is full; the caller reads `kind` to know what it got. */
gen_sym *gen_sym_find(gen_comp *g, const char *s, uint32_t n)
{
    const chunk_name *cn;
    gen_sym *v;

    for (v = g->syms; v != 0; v = v->next)
        if (v->nlen == n && lang_same(v->name, s, n))
            return v;
    if ((cn = gen_state_find(g, s, n)) == 0)
        return 0;
    if ((v = gen_new(g, 0, sizeof(*v))) == 0)
        return 0;
    v->name = cn->name;
    v->nlen = cn->nlen;
    v->idx = cn->slot;
    v->count = cn->count;
    v->kind = cn->kind;
    v->type = cn->type;
    v->next = g->syms;
    g->syms = v;
    return v;
}

/* The same, of one kind only: 0 when the name is of another. */
gen_sym *gen_sym_of(gen_comp *g, const char *s, uint32_t n, uint8_t kind)
{
    gen_sym *v = gen_sym_find(g, s, n);

    return v != 0 && v->kind == kind ? v : 0;
}

/* A function the chunk declared before this point; 0 if none has the name. */
gen_fn *gen_fn_find(gen_comp *g, const char *s, uint32_t n)
{
    gen_fn *f;

    for (f = g->fns; f != 0; f = f->next)
        if (f->nlen == n && lang_same(f->name, s, n))
            return f;
    return 0;
}

/* A constant by name, one the chunk declared before this point or the
   provider's: 1, and its value and type in `m` where that is not 0. */
int gen_const_find(gen_comp *g, const char *s, uint32_t n, gen_meaning *m)
{
    const gen_const *k;
    int64_t v = 0;
    uint8_t type = MOTH_V_S64;
    uint32_t i;

    for (k = g->consts; k != 0; k = k->next)
        if (k->nlen == n && lang_same(k->name, s, n))
            break;
    if (k != 0) {
        v = k->k;
        type = k->type;
    } else {
        for (i = 0; i < g->pv->nconsts && !lang_eq(s, n, g->pv->consts[i].name); i++)
            ;
        if (i == g->pv->nconsts)
            return 0;
        v = g->pv->consts[i].value;
    }
    if (m != 0) {
        m->k = v;
        m->type = type;
    }
    return 1;
}

int gen_is_ctx(const gen_code *c, const lang_node *n)
{
    return c->in_fn && n->kind == N_NAME && n->nlen == c->cnlen &&
           lang_same(n->name, c->cname, n->nlen);
}

/* The context of the function a `fn` with a name is called inside: named
   there, it is not in scope, and that is what to say. */
static int gen_is_hidden(const gen_code *c, const lang_node *n)
{
    return c->hidden != 0 && n->kind == N_NAME && n->nlen == c->hiddenlen &&
           lang_same(n->name, c->hidden, c->hiddenlen);
}

/* What `n` means here, one of GEN_NAME_*, with what it is in `m` where that
   is not 0. Anything but a name is GEN_NAME_NONE. */
int gen_name_of(gen_comp *g, gen_code *c, const lang_node *n, gen_meaning *m)
{
    gen_meaning none;

    if (m == 0)
        m = &none;
    m->l = 0;
    m->sym = 0;
    if (n->kind != N_NAME)
        return GEN_NAME_NONE;
    if (gen_is_ctx(c, n))
        return GEN_NAME_CTX;
    if ((m->l = gen_local_find(c, n->name, n->nlen)) != 0)
        return GEN_NAME_LOCAL;
    if (c->outer != 0 && (m->l = gen_local_find(c->outer, n->name, n->nlen)) != 0)
        return GEN_NAME_OUTER;
    if ((m->sym = gen_sym_find(g, n->name, n->nlen)) != 0)
        return GEN_NAME_SYM;
    if (gen_const_find(g, n->name, n->nlen, m))
        return GEN_NAME_CONST;
    if (gen_is_hidden(c, n))
        return GEN_NAME_HIDDEN;
    return GEN_NAME_NONE;
}

/* The count of `n` into *count, a loop's max or an array's N: the integer it
   was written as, or the value of the constant it names, held to the same
   bounds. */
__attribute__((__noinline__)) int gen_count_of(gen_comp *g, gen_code *c, const lang_node *n, uint32_t *count)
{
    int loop = n->kind == N_FOR || n->kind == N_WHILE;
    uint32_t most = loop ? LANG_MAX_TRIPS : n->kind == N_LET ? LANG_MAX_BYTES / n->elem : LANG_MAX_SLOTS - 1;
    gen_meaning m;

    if (n->op != T_NAME) {
        *count = (uint32_t)n->ival;
        return 0;
    }
    if (gen_name_of(g, c, n->count, &m) != GEN_NAME_CONST || !gen_is_int(m.type))
        return gen_fail(g, n->count, loop ? LANG_WHAT_TRIPS : LANG_WHAT_ARRAY);
    if (m.k == 0 || (uint64_t)m.k > most)
        return gen_fail(g, n->count, loop ? LANG_WHY_TRIPS : n->kind == N_LET ? LANG_WHY_LET : LANG_WHY_STATE);
    *count = (uint32_t)m.k;
    return 0;
}

/* `a.b.c` as the text of a dotted path, or 0 when it is not one. The path
   is matched segment by segment, so it needs no buffer. */
static int gen_path_eq(const lang_node *n, const char *z, uint32_t zlen)
{
    uint32_t seg;

    if (n->kind == N_NAME)
        return n->nlen == zlen && lang_same(n->name, z, zlen);
    if (n->kind != N_DOT || zlen < n->nlen + 1)
        return 0;
    seg = zlen - n->nlen;
    if (z[seg - 1] != '.' || !lang_same(z + seg, n->name, n->nlen))
        return 0;
    return gen_path_eq(n->a, z, seg - 1);
}

__attribute__((__noinline__)) const moth_hostfn *gen_hostfn_find(gen_comp *g, const lang_node *callee)
{
    uint32_t i, len;

    for (i = 0; i < g->pv->nfns; i++) {
        for (len = 0; g->pv->fns[i].name[len] != 0; len++)
            ;
        if (gen_path_eq(callee, g->pv->fns[i].name, len))
            return &g->pv->fns[i];
    }
    return 0;
}

/* ---- types ---------------------------------------------------------------- */

/* An array type's element width in bytes, or 0: what a host function takes.
   A let's array is a MOTH_P_U8_ARRAY whatever its width, which its `elem` says. */
uint32_t gen_array_width(uint8_t t)
{
    return t == MOTH_P_U8_ARRAY ? 1 : t == MOTH_P_S64_ARRAY ? 8 : 0;
}

int gen_is_int(uint8_t t)
{
    return t == MOTH_V_S64 || t == MOTH_V_U64;
}

int gen_compatible(uint8_t to, uint8_t from)
{
    return to == from || (gen_is_int(to) && gen_is_int(from));
}

uint8_t gen_arith_type(uint8_t a, uint8_t b)
{
    return a == MOTH_V_U64 || b == MOTH_V_U64 ? MOTH_V_U64 : MOTH_V_S64;
}

/* ---- programs ------------------------------------------------------------- */

/* A call to code of the program's own, `call` its instruction: kept with
   where it is, to be patched once the program is laid out. */
int gen_call_site(gen_comp *g, gen_code *c, gen_ool *to, const lang_node *at, moth_insn call)
{
    gen_site *site = gen_new(g, at, sizeof(*site));

    if (site == 0)
        return -1;
    site->from = c->self;
    site->pc = c->n;
    site->loops = c->loops;
    site->to = to;
    site->next = c->prog->sites;
    c->prog->sites = site;
    return gen_emit(g, c, call);
}

/* The place in the text of `at`, for the call to a fault the language names
   that is c's next instruction: kept with where that is, to be moved with it
   once the program is laid out. */
int gen_fault_at(gen_comp *g, gen_code *c, const lang_node *at)
{
    gen_fault *f;

    if (g->nfaults == g->fcap) {
        uint32_t cap = g->fcap ? g->fcap * 2 : 16, i;

        if ((f = g->a->alloc(g->a->ud, (size_t)cap * sizeof(*f))) == 0)
            return lang_fail(g->e, g->line, 0, "no memory for the places of the faults", 0, 0);
        for (i = 0; i < g->nfaults; i++)
            f[i] = g->faults[i];
        if (g->faults != 0)
            g->a->free(g->a->ud, g->faults);
        g->faults = f;
        g->fcap = cap;
    }
    f = &g->faults[g->nfaults++];
    f->in = c->prog;
    f->from = c->self;
    f->prog = 0;
    f->pc = c->n;
    f->line = at->line;
    f->col = at->col;
    return 0;
}

/* A program's end: a fall off it answers 0, and a return comes to EXIT. */
static int gen_end(gen_comp *g, gen_code *c)
{
    if (gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_K | ISA_MOV, 0, 0, 0, 0)) != 0)
        return -1;
    gen_place(c, c->exit);
    return gen_emit(g, c, GEN_INSN(ISA_JMP | ISA_EXIT, 0, 0, 0, 0));
}

/* A function body: its block runs, and a fall off its end answers 0. */
int gen_body(gen_comp *g, gen_code *c, const lang_node *body)
{
    if (gen_block(g, c, body) != 0)
        return -1;
    return gen_end(g, c);
}

/* Lays out after the program's body every function compiled for it, each
   after every one that calls it, so each call goes forward; and patches the
   calls. Frames on the deepest way into a function fit the stack, or the
   chunk is refused at that function. */
static void gen_order(gen_code *prog, gen_ool *from, gen_ool **order, uint32_t *at)
{
    gen_site *s;

    for (s = prog->sites; s != 0; s = s->next)
        if (s->from == from && !s->to->seen) {
            s->to->seen = 1;
            gen_order(prog, s->to, order, at);
        }
    if (from != 0)
        order[--*at] = from;
}

static uint32_t gen_frame_of(const gen_code *c)
{
    return (c->frame_max + 7u) & ~7u;
}

/* What a call from code at `base` with `frame`, inside `depth` calls and
   loops, gives the code it enters. */
static void gen_enter(gen_ool *to, uint32_t base, uint32_t frame, uint32_t depth)
{
    if (to->base < base + frame)
        to->base = base + frame;
    if (to->depth < depth + 1)
        to->depth = depth + 1;
}

/* Whether function `o`, entered as deep as it is, holds with its loops more
   calls and loops open at once than the VM does: refused at the function,
   or at the first loop of the level past it. */
static int gen_too_deep(gen_comp *g, const gen_ool *o)
{
    if (o->depth > MOTH_MAX_CALLS)
        return gen_fail(g, o->at, GEN_TOO_DEEP);
    if (o->depth + o->code.loops_max > MOTH_MAX_CALLS)
        return gen_fail(g, o->deep[MOTH_MAX_CALLS - o->depth], GEN_TOO_DEEP);
    return 0;
}

/* Where code of program `prog` starts once it is laid out, which every place
   kept in that code counts from: a function compiled for it where it was
   put, and its body after the copy of the block of what it captured, which
   gen_cap_entry puts before the body once it is compiled. */
static uint32_t gen_origin(const gen_code *prog, const gen_ool *from)
{
    return from != 0 ? from->start : 2u * prog->nblock;
}

static int gen_lay(gen_comp *g, gen_code *prog)
{
    gen_ool **order, *o;
    gen_site *s;
    uint32_t n = 0, at, i, j;

    for (o = prog->ools; o != 0; o = o->next)
        n++;
    if (n == 0)
        return 0;
    if ((order = gen_new(g, 0, n * sizeof(*order))) == 0)
        return -1;
    at = n;
    gen_order(prog, 0, order, &at);

    for (s = prog->sites; s != 0; s = s->next)
        if (s->from == 0)
            gen_enter(s->to, 0, gen_frame_of(prog), s->loops);
    for (i = at; i < n; i++) {
        o = order[i];
        if (gen_too_deep(g, o) != 0)
            return -1;
        if (o->base + gen_frame_of(&o->code) > MOTH_STACK)
            return gen_fail(g, o->at, "functions called inside one another past the 512-byte stack");
        for (s = prog->sites; s != 0; s = s->next)
            if (s->from == o)
                gen_enter(s->to, o->base, gen_frame_of(&o->code), o->depth + s->loops);
        o->start = prog->n;
        for (j = 0; j < o->code.n; j++)
            if (gen_emit(g, prog, o->code.insns[j]) != 0)
                return -1;
        g->a->free(g->a->ud, o->code.insns);
        o->code.insns = 0;
    }
    for (s = prog->sites; s != 0; s = s->next) {
        uint32_t pc = gen_origin(prog, s->from) + s->pc;

        prog->insns[pc].imm = (int32_t)s->to->start - (int32_t)(pc + 1);
    }
    return 0;
}

/* Lays out program `idx`, and moves each of its faults to where its call
   now is; and makes one the host runs shorter. The top level runs once,
   which is not worth the time that takes. */
static int gen_link(gen_comp *g, gen_code *prog, uint32_t idx)
{
    uint32_t i;

    if (gen_lay(g, prog) != 0)
        return -1;
    for (i = 0; i < g->nfaults; i++) {
        gen_fault *f = &g->faults[i];

        if (f->in != prog)
            continue;
        f->pc += gen_origin(prog, f->from);
        f->prog = idx;
        f->in = 0;
        f->from = 0;
    }
    return prog->in_fn && !g->plain ? gen_opt(g, prog, idx) : 0;
}

/* The block of what literal `c` captured, copied onto its stack where it
   starts: two instructions a value, put before its body, which every place
   kept in the body counts from (gen_origin), and below everything else on
   its stack, where each read of a value is given its slot. */
static int gen_cap_entry(gen_comp *g, gen_code *c, const lang_node *lit)
{
    uint32_t p = gen_origin(c, 0), base = gen_frame_of(c), i, b = 0;
    gen_capread *rd;

    if (base + 8u * c->nblock > MOTH_STACK)
        return gen_fail_plain(g, lit, "a program's values past its 512-byte stack");
    for (i = 0; i < p; i++)
        if (gen_emit(g, c, GEN_INSN(0, 0, 0, 0, 0)) != 0)
            return -1;
    for (i = c->n; i-- > p;)
        c->insns[i] = c->insns[i - p];
    for (i = 0; i < c->ncap; i++) {
        int32_t slot = -(int32_t)(base + 8u * (b + 1));

        if (c->caps[i].l->konst)
            continue;
        c->insns[2 * b] = GEN_INSN(ISA_LDX | ISA_MEM | ISA_DW, 0, 2, 8 * b, 0);
        c->insns[2 * b + 1] = GEN_INSN(ISA_STX | ISA_MEM | ISA_DW, GEN_FP, 0, slot, 0);
        for (rd = c->caps[i].reads; rd != 0; rd = rd->next)
            c->insns[rd->pc + p].off = (int16_t)slot;
        b++;
    }
    c->frame_max = base + 8u * c->nblock;
    return 0;
}

/* A function literal a host function takes: a program of its own, whose
   index the host gets. Its one parameter, if the host gives it a context, is
   r1, kept in r6. */
__attribute__((__noinline__)) int gen_compile_fn(gen_comp *g, gen_code *outer, const moth_ctx_type *ctx,
                                             const lang_node *lit, uint32_t *idx)
{
    gen_code c;
    uint64_t reads = 0, *outer_reads;
    int np = 0;
    const lang_node *p;

    for (p = lit->a; p != 0; p = p->next)
        np++;
    if (ctx == 0 && np != 0)
        return gen_fail_plain(g, lit, "this host function's function takes no parameter: fn() { … }");
    if (ctx != 0 && np != 1)
        return gen_fail_plain(g, lit, "this host function's function takes one parameter, its context");
    if (g->nprogs == GEN_MAX_PROGS)
        return gen_fail_plain(g, lit, "more functions than a chunk holds");
    __builtin_memset(&c, 0, sizeof(c));
    c.in_fn = 1;
    c.ctx = ctx;
    c.outer = outer;
    c.prog = &c;
    c.busy = (1u << GEN_CTX);
    if ((c.exit = gen_label_new(g)) == 0)
        return -1;
    outer_reads = g->reading;
    g->reading = &reads;
    if (ctx != 0) {
        c.cname = lit->a->name;
        c.cnlen = lit->a->nlen;
        if (gen_emit(g, &c, GEN_INSN(ISA_ALU64 | ISA_X | ISA_MOV, GEN_CTX, 1, 0, 0)) != 0)
            goto fail;
    }
    if (lit->c != 0 && gen_when(g, &c, lit->c) != 0)
        goto fail;
    if (gen_body(g, &c, lit->b) != 0)
        goto fail;
    if (g->nprogs == GEN_MAX_PROGS) {   /* the functions in its body took the last place */
        gen_fail_plain(g, lit, "more functions than a chunk holds");
        goto fail;
    }
    if ((c.nblock != 0 && gen_cap_entry(g, &c, lit) != 0) || gen_link(g, &c, g->nprogs) != 0)
        goto fail;
    *idx = g->nprogs;
    g->reads[g->nprogs] = reads;
    g->progs[g->nprogs++] = c;
    g->reading = outer_reads;
    return 0;
fail:
    if (c.insns != 0)
        g->a->free(g->a->ud, c.insns);
    g->reading = outer_reads;
    return -1;
}

int gen_chunk(gen_comp *g, const lang_node *chunk)
{
    gen_code c;
    const lang_node *only = chunk->a;

    __builtin_memset(&c, 0, sizeof(c));
    c.prog = &c;
    if ((c.exit = gen_label_new(g)) == 0)
        return -1;
    /* the top level is program 0; a function compiled inside it comes after */
    g->nprogs = 1;
    /* a chunk that is one expression answers it */
    if (only != 0 && only->next == 0 && only->kind == N_EXPR) {
        const moth_hostfn *fn = only->a->kind == N_CALL ? gen_hostfn_find(g, only->a->a) : 0;

        if (fn == 0 || fn->result != MOTH_V_VOID) {
            if (gen_return(g, &c, only->a, only->a) != 0 || gen_end(g, &c) != 0 || gen_link(g, &c, 0) != 0)
                goto fail;
            g->progs[0] = c;
            return 0;
        }
    }
    if (gen_body(g, &c, chunk) != 0 || gen_link(g, &c, 0) != 0)
        goto fail;
    g->progs[0] = c;
    return 0;
fail:
    if (c.insns != 0)
        g->a->free(g->a->ud, c.insns);
    return -1;
}
