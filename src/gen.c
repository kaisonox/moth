/* The syntax tree into instructions, checking types and places on the way.
   One program for the top level, and one for each function literal a host
   function takes. Jumps only go forward, because nothing here loops. */
#include "lang.h"
#include "gen.h"
#include "isa.h"

#define GEN_INSN(op_, d, s, o, k) \
    ((moth_insn){ .op = (uint8_t)(op_), .regs = (uint8_t)(((s) << 4) | (d)), .off = (int16_t)(o), .imm = (int32_t)(k) })

#define GEN_FP      10
#define GEN_CTX     6       /* r1 on entry to a function the host runs, kept here */
#define GEN_NOREG   (-1)

/* A value an expression has left: in a register, or a constant not yet in one. */
typedef struct gen_val {
    int reg;
    uint8_t type;
    uint8_t is_const;
    uint8_t copy;           /* a constant only in this copy of an unrolled loop, which knows
                               the loop's name: where the VM repeats the loop it is a value */
    int64_t k;
} gen_val;

typedef struct gen_label {
    int32_t head;           /* the last jump to it, chained through off; -1 for none */
    int32_t pos;            /* -1 until placed */
} gen_label;

static int gen_fail(gen_comp *g, const lang_node *n, const char *what)
{
    return LANG_FAIL_AT(g->e, n, what);
}

static int gen_fail_plain(gen_comp *g, const lang_node *n, const char *what)
{
    return lang_fail(g->e, n->line, n->col, what, 0, 0);
}

/* An error about a whole expression points at where it starts. */
static int gen_fail_start(gen_comp *g, const lang_node *n, const char *what)
{
    while (n->kind == N_CALL || n->kind == N_DOT || n->kind == N_BINARY)
        n = n->a;
    return gen_fail_plain(g, n, what);
}

/* ---- the instruction buffer ----------------------------------------------- */

static int gen_emit(gen_comp *g, gen_code *c, moth_insn in)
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

static gen_label *gen_label_new(gen_comp *g)
{
    gen_label *l = lang_new(g->ar, sizeof(*l));

    if (l == 0) {
        lang_fail(g->e, g->line, 0, "the chunk is past the compile arena", 0, 0);
        return 0;
    }
    l->head = -1;
    l->pos = -1;
    return l;
}

/* A jump to a label not placed yet: off holds the previous jump to it. */
static int gen_jump(gen_comp *g, gen_code *c, uint8_t op, int dst, int src, int32_t imm, gen_label *l)
{
    moth_insn in = GEN_INSN(op, dst < 0 ? 0 : dst, src < 0 ? 0 : src, l->head, imm);

    l->head = (int32_t)c->n;
    return gen_emit(g, c, in);
}

static void gen_place(gen_code *c, gen_label *l)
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

static int gen_reg(gen_comp *g, gen_code *c, const lang_node *at)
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

static void gen_free(gen_code *c, gen_val *v)
{
    if (!v->is_const && v->reg >= 0)
        c->busy &= (uint16_t)~(1u << v->reg);
    v->reg = GEN_NOREG;
}

static int gen_slot(gen_comp *g, gen_code *c, const lang_node *at)
{
    c->frame += 8;
    if (c->frame > MOTH_STACK)
        return gen_fail_plain(g, at, "a program's values past its 512-byte stack"), 0;
    if (c->frame > c->frame_max)
        c->frame_max = c->frame;
    return -(int)c->frame;
}

static int gen_fits32(int64_t k)
{
    return k >= -2147483648LL && k <= 2147483647LL;
}

static int gen_mov_k(gen_comp *g, gen_code *c, int dst, int64_t k)
{
    if (gen_fits32(k))
        return gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_K | ISA_MOV, dst, 0, 0, k));
    if (gen_emit(g, c, GEN_INSN(ISA_LD_IMM64, dst, 0, 0, (int32_t)(uint32_t)k)) != 0)
        return -1;
    return gen_emit(g, c, GEN_INSN(0, 0, 0, 0, (int32_t)(uint32_t)((uint64_t)k >> 32)));
}

/* Ends the run here with `code`, whatever the registers hold. The load does
   not know the helper never returns, so what follows is code it walks and
   counts, and no run reaches. */
static int gen_fault_now(gen_comp *g, gen_code *c, int32_t code)
{
    if (gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_K | ISA_MOV, 1, 0, 0, code)) != 0)
        return -1;
    return gen_emit(g, c, GEN_INSN(ISA_JMP | ISA_CALL, 0, 0, 0, LANG_H_FAULT));
}

/* Ends the run with MOTH_LANG_RANGE unless `reg` is below `count`, read as
   unsigned, so a negative index is past it too. */
static int gen_range_check(gen_comp *g, gen_code *c, int reg, uint32_t count)
{
    if (gen_emit(g, c, GEN_INSN(ISA_JMP | ISA_K | ISA_JLT, reg, 0, 2, (int32_t)count)) != 0)
        return -1;
    return gen_fault_now(g, c, MOTH_LANG_RANGE);
}

/* Into a register, whatever it was. */
static int gen_inreg(gen_comp *g, gen_code *c, gen_val *v, const lang_node *at)
{
    int r;

    if (!v->is_const)
        return 0;
    if ((r = gen_reg(g, c, at)) < 0 || gen_mov_k(g, c, r, v->k) != 0)
        return -1;
    v->is_const = 0;
    v->reg = r;
    return 0;
}

static int gen_map_addr(gen_comp *g, gen_code *c, int dst, uint32_t map, uint32_t off)
{
    if (gen_emit(g, c, GEN_INSN(ISA_LD_IMM64, dst, ISA_PSEUDO_MAP_VALUE, 0, map)) != 0)
        return -1;
    return gen_emit(g, c, GEN_INSN(0, 0, 0, 0, off));
}

/* ---- names ---------------------------------------------------------------- */

static gen_local *gen_local_find(gen_code *c, const char *s, uint32_t n)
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
static gen_sym *gen_sym_find(gen_comp *g, const char *s, uint32_t n)
{
    const chunk_name *cn;
    gen_sym *v;

    for (v = g->syms; v != 0; v = v->next)
        if (v->nlen == n && lang_same(v->name, s, n))
            return v;
    if ((cn = gen_state_find(g, s, n)) == 0)
        return 0;
    if ((v = lang_new(g->ar, sizeof(*v))) == 0) {
        lang_fail(g->e, g->line, 0, "the chunk is past the compile arena", 0, 0);
        return 0;
    }
    v->name = cn->name;
    v->nlen = cn->nlen;
    v->idx = cn->slot;
    v->kind = cn->kind;
    v->type = cn->type;
    v->next = g->syms;
    g->syms = v;
    return v;
}

/* The same, of one kind only: 0 when the name is of another. */
static gen_sym *gen_sym_of(gen_comp *g, const char *s, uint32_t n, uint8_t kind)
{
    gen_sym *v = gen_sym_find(g, s, n);

    return v != 0 && v->kind == kind ? v : 0;
}

/* A function the chunk declared before this point; 0 if none has the name. */
static gen_fn *gen_fn_find(gen_comp *g, const char *s, uint32_t n)
{
    gen_fn *f;

    for (f = g->fns; f != 0; f = f->next)
        if (f->nlen == n && lang_same(f->name, s, n))
            return f;
    return 0;
}

static const moth_const *gen_const_find(gen_comp *g, const char *s, uint32_t n)
{
    uint32_t i;

    for (i = 0; i < g->pv->nconsts; i++)
        if (lang_eq(s, n, g->pv->consts[i].name))
            return &g->pv->consts[i];
    return 0;
}

static int gen_is_ctx(const gen_code *c, const lang_node *n)
{
    return c->in_fn && n->kind == N_NAME && n->nlen == c->cnlen &&
           lang_same(n->name, c->cname, n->nlen);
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

__attribute__((noinline)) static const moth_libfn *gen_libfn_find(gen_comp *g, const lang_node *callee)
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

/* u8 … s64(x): what width, and whether the sign extends. 0 when not one. */
__attribute__((noinline)) static int gen_conv(const lang_node *callee, int *is_signed)
{
    static const struct { const char *s; int w, sg; } conv[] = {
        { "u8", 8, 0 }, { "u16", 16, 0 }, { "u32", 32, 0 }, { "u64", 64, 0 },
        { "s8", 8, 1 }, { "s16", 16, 1 }, { "s32", 32, 1 }, { "s64", 64, 1 },
    };
    uint32_t i;

    if (callee->kind != N_NAME)
        return 0;
    for (i = 0; i < sizeof(conv) / sizeof(conv[0]); i++)
        if (lang_eq(callee->name, callee->nlen, conv[i].s)) {
            *is_signed = conv[i].sg;
            return conv[i].w;
        }
    return 0;
}

/* ---- expressions ---------------------------------------------------------- */

static int gen_expr(gen_comp *g, gen_code *c, const lang_node *n, gen_val *v);
static int gen_branch(gen_comp *g, gen_code *c, const lang_node *n, int when, gen_label *l);
static int gen_block(gen_comp *g, gen_code *c, const lang_node *b);
static int gen_stmt(gen_comp *g, gen_code *c, const lang_node *n);
static int gen_return(gen_comp *g, gen_code *c, const lang_node *n);
static int gen_bool_value(gen_comp *g, gen_code *c, const lang_node *n, gen_val *v);
static const gen_local *gen_array_arg(gen_comp *g, gen_code *c, const lang_node *n, const char *what);

/* The context of the function a `fn` with a name is called inside: named
   there, it is not in scope, and that is what to say. */
static int gen_is_hidden(const gen_code *c, const lang_node *n)
{
    return c->hidden != 0 && n->kind == N_NAME && n->nlen == c->hiddenlen &&
           lang_same(n->name, c->hidden, c->hiddenlen);
}

#define GEN_NO_CTX "a function with a name does not see the context of the function it is called inside"

/* An array type's element width in bytes, or 0. */
static uint32_t gen_array_width(uint8_t t)
{
    return t == MOTH_T_U8_ARRAY ? 1 : 0;
}

static int gen_is_int(uint8_t t)
{
    return t == MOTH_T_S64 || t == MOTH_T_U64;
}

static int gen_compatible(uint8_t to, uint8_t from)
{
    return to == from || (gen_is_int(to) && gen_is_int(from));
}

static uint8_t gen_arith_type(uint8_t a, uint8_t b)
{
    return a == MOTH_T_U64 || b == MOTH_T_U64 ? MOTH_T_U64 : MOTH_T_S64;
}

/* Calls a helper with the values in r1.., and leaves its r0 in a register.
   A value in r0 to r5 that is live across the call is kept on the stack for
   it; the frame the call used is given back after. With `to`, the call is
   to one of the chunk's own functions compiled for this program, which
   keeps the same registers a helper does. */
__attribute__((noinline)) static int gen_call_helper(gen_comp *g, gen_code *c, int32_t id, gen_val *args, int nargs,
                           uint8_t result, gen_val *out, const lang_node *at, gen_ool *to)
{
    int slot[5], spill[6], spilled = 0, i, r, res;
    uint32_t frame = c->frame;

    for (i = 0; i < nargs; i++) {
        if (args[i].is_const)
            continue;
        if ((slot[i] = gen_slot(g, c, at)) == 0)
            return -1;
        if (gen_emit(g, c, GEN_INSN(ISA_STX | ISA_MEM | ISA_DW, GEN_FP, args[i].reg, slot[i], 0)) != 0)
            return -1;
        gen_free(c, &args[i]);
    }
    for (r = 0; r <= 5; r++) {
        spill[r] = 0;
        if (!(c->busy & (1u << r)))
            continue;
        if ((spill[r] = gen_slot(g, c, at)) == 0 ||
            gen_emit(g, c, GEN_INSN(ISA_STX | ISA_MEM | ISA_DW, GEN_FP, r, spill[r], 0)) != 0)
            return -1;
        spilled = 1;
    }
    for (i = 0; i < nargs; i++) {
        if (args[i].is_const) {
            if (gen_mov_k(g, c, i + 1, args[i].k) != 0)
                return -1;
        } else if (gen_emit(g, c, GEN_INSN(ISA_LDX | ISA_MEM | ISA_DW, i + 1, GEN_FP, slot[i], 0)) != 0) {
            return -1;
        }
    }
    if (to != 0) {
        gen_site *site = lang_new(g->ar, sizeof(*site));

        if (site == 0)
            return lang_fail(g->e, at->line, at->col, "the chunk is past the compile arena", 0, 0);
        site->from = c->self;
        site->pc = c->n;
        site->to = to;
        site->next = c->prog->sites;
        c->prog->sites = site;
        if (gen_emit(g, c, GEN_INSN(ISA_JMP | ISA_CALL, 0, ISA_PSEUDO_CALL, 0, 0)) != 0)
            return -1;
    } else if (gen_emit(g, c, GEN_INSN(ISA_JMP | ISA_CALL, 0, 0, 0, id)) != 0) {
        return -1;
    }
    out->is_const = 0;
    out->type = result;
    out->reg = GEN_NOREG;
    if (result == MOTH_T_VOID) {
        res = 0;
    } else if (!spilled) {
        int t = gen_reg(g, c, at);

        if (t < 0 || (t != 0 && gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_X | ISA_MOV, t, 0, 0, 0)) != 0))
            return -1;
        out->reg = t;
        res = 0;
    } else {
        int s = gen_slot(g, c, at), t;

        if (s == 0 || gen_emit(g, c, GEN_INSN(ISA_STX | ISA_MEM | ISA_DW, GEN_FP, 0, s, 0)) != 0)
            return -1;
        for (r = 0; r <= 5; r++)
            if (spill[r] != 0 &&
                gen_emit(g, c, GEN_INSN(ISA_LDX | ISA_MEM | ISA_DW, r, GEN_FP, spill[r], 0)) != 0)
                return -1;
        if ((t = gen_reg(g, c, at)) < 0 ||
            gen_emit(g, c, GEN_INSN(ISA_LDX | ISA_MEM | ISA_DW, t, GEN_FP, s, 0)) != 0)
            return -1;
        out->reg = t;
        res = 0;
    }
    if (spilled && result == MOTH_T_VOID)
        for (r = 0; r <= 5; r++)
            if (spill[r] != 0 &&
                gen_emit(g, c, GEN_INSN(ISA_LDX | ISA_MEM | ISA_DW, r, GEN_FP, spill[r], 0)) != 0)
                return -1;
    c->frame = frame;
    return res;
}

static int gen_compile_fn(gen_comp *g, gen_code *outer, const moth_ctx_type *ctx,
                          const lang_node *lit, uint32_t *idx);

/* The global `swap` and `cas` act on: their first argument, by name. */
static const gen_sym *gen_atomic_target(gen_comp *g, const lang_node *callee, const lang_node *arg)
{
    const gen_sym *sym;

    if (arg == 0 || arg->kind != N_NAME)
        return gen_fail_start(g, arg != 0 ? arg : callee, "the first argument is a global, by name"), (const gen_sym *)0;
    if ((sym = gen_sym_find(g, arg->name, arg->nlen)) == 0 || sym->kind != MOTH_K_GLOBAL) {
        gen_fail(g, arg, sym != 0 && sym->kind == MOTH_K_PERCPU
                             ? "a percpu value only adds: += or -="
                             : "the first argument is a global, by name");
        return 0;
    }
    if (!gen_is_int(sym->type) && sym->type != MOTH_T_BOOL && sym->type != MOTH_T_HANDLE) {
        gen_fail(g, arg, "this global's type is not one word");
        return 0;
    }
    return sym;
}

/* swap(g, v): stores v and answers what g held, in one XCHG. */
__attribute__((noinline)) static int gen_swap(gen_comp *g, gen_code *c, const lang_node *n, gen_val *v)
{
    const lang_node *callee = n->a;
    const gen_sym *sym;
    int ra;

    if (n->b == 0 || n->b->next == 0 || n->b->next->next != 0)
        return gen_fail_start(g, callee, "swap takes a global and a value: swap(g, v)");
    if ((sym = gen_atomic_target(g, callee, n->b)) == 0)
        return -1;
    if (gen_expr(g, c, n->b->next, v) != 0)
        return -1;
    if (!gen_compatible(sym->type, v->type))
        return gen_fail_start(g, n->b->next, "a value of another type than the global");
    if (gen_inreg(g, c, v, n) != 0 || (ra = gen_reg(g, c, n)) < 0 ||
        gen_map_addr(g, c, ra, sym->kind, sym->idx * 8) != 0 ||
        gen_emit(g, c, GEN_INSN(ISA_STX | ISA_ATOMIC | ISA_DW, ra, v->reg, 0, ISA_XCHG)) != 0)
        return -1;
    c->busy &= (uint16_t)~(1u << ra);
    v->type = sym->type;
    return 0;
}

/* cas(g, old, new): stores new if g holds old, and answers whether it did, in
   one CMPXCHG. The instruction compares against r0 and leaves g's value
   there, so whatever r0 held is kept on the stack meanwhile. */
__attribute__((noinline)) static int gen_cas(gen_comp *g, gen_code *c, const lang_node *n, gen_val *v)
{
    const lang_node *callee = n->a;
    const gen_sym *sym;
    gen_val o, nw;
    int ra, t, s0 = 0;
    uint32_t frame = c->frame;

    if (n->b == 0 || n->b->next == 0 || n->b->next->next == 0 || n->b->next->next->next != 0)
        return gen_fail_start(g, callee, "cas takes a global, the value it holds, and a new one: cas(g, old, new)");
    if ((sym = gen_atomic_target(g, callee, n->b)) == 0)
        return -1;
    if (gen_expr(g, c, n->b->next, &o) != 0 || gen_inreg(g, c, &o, n) != 0)
        return -1;
    if (gen_expr(g, c, n->b->next->next, &nw) != 0 || gen_inreg(g, c, &nw, n) != 0)
        return -1;
    if (!gen_compatible(sym->type, o.type) || !gen_compatible(sym->type, nw.type))
        return gen_fail_start(g, n, "a value of another type than the global");
    /* r0 holding something else: onto the stack */
    if ((c->busy & 1u) && o.reg != 0 && nw.reg != 0) {
        if ((s0 = gen_slot(g, c, n)) == 0 ||
            gen_emit(g, c, GEN_INSN(ISA_STX | ISA_MEM | ISA_DW, GEN_FP, 0, s0, 0)) != 0)
            return -1;
    }
    c->busy |= 1u;
    if (nw.reg == 0) {
        if ((t = gen_reg(g, c, n)) < 0 || gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_X | ISA_MOV, t, 0, 0, 0)) != 0)
            return -1;
        nw.reg = t;
    }
    if (o.reg == 0) {
        if ((t = gen_reg(g, c, n)) < 0 || gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_X | ISA_MOV, t, 0, 0, 0)) != 0)
            return -1;
        o.reg = t;
    } else if (gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_X | ISA_MOV, 0, o.reg, 0, 0)) != 0) {
        return -1;
    }
    if ((ra = gen_reg(g, c, n)) < 0 || gen_map_addr(g, c, ra, sym->kind, sym->idx * 8) != 0 ||
        gen_emit(g, c, GEN_INSN(ISA_STX | ISA_ATOMIC | ISA_DW, ra, nw.reg, 0, ISA_CMPXCHG)) != 0)
        return -1;
    /* the answer in new's register: r0 still equal to old is a store that landed */
    if (gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_K | ISA_MOV, nw.reg, 0, 0, 1)) != 0 ||
        gen_emit(g, c, GEN_INSN(ISA_JMP | ISA_X | ISA_JEQ, 0, o.reg, 1, 0)) != 0 ||
        gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_K | ISA_MOV, nw.reg, 0, 0, 0)) != 0)
        return -1;
    c->busy &= (uint16_t)~((1u << ra) | (1u << o.reg) | 1u);
    if (s0 != 0) {
        if (gen_emit(g, c, GEN_INSN(ISA_LDX | ISA_MEM | ISA_DW, 0, GEN_FP, s0, 0)) != 0)
            return -1;
        c->busy |= 1u;
    }
    c->frame = frame;
    v->is_const = 0;
    v->reg = nw.reg;
    v->type = MOTH_T_BOOL;
    return 0;
}

/* The registers a host function's parameters take: an array takes two. */
static int gen_fn_regs(const moth_libfn *fn)
{
    int p, r = 0;

    for (p = 0; p < fn->nparams && p < 5; p++)
        r += gen_array_width(fn->param[p]) != 0 ? 2 : 1;
    return r;
}

/* Whether every path through a block ends by leaving it. */
static int gen_leaves(const lang_node *b)
{
    const lang_node *s = b->a;

    if (s == 0)
        return 0;
    while (s->next != 0)
        s = s->next;
    if (s->kind == N_RETURN)
        return 1;
    if (s->kind != N_IF || s->c == 0)
        return 0;
    if (!gen_leaves(s->b))
        return 0;
    if (s->c->kind == N_BLOCK)
        return gen_leaves(s->c);
    {
        lang_node one;

        __builtin_memset(&one, 0, sizeof(one));
        one.a = s->c;
        return gen_leaves(&one);
    }
}

/* A call that fails: 8 bytes on the stack hold 0, the helper gets their
   address after its parameters, and what it writes there sends the run to
   the `else`. A value there lands in the call's register; a block runs with
   the error as `err`, and leaves. */
__attribute__((noinline)) static int gen_fallible(gen_comp *g, gen_code *c, const lang_node *n,
                                                  const moth_libfn *fn, gen_val *args, int nargs, gen_val *v)
{
    const lang_node *alt = n->c;
    gen_label *ok;
    gen_val e;
    int slot, r;

    if (gen_fn_regs(fn) > 4)
        return gen_fail_start(g, n->a, "a host function that fails takes at most 4 registers of parameters");
    if (alt->kind != N_RETURN && alt->kind != N_BLOCK && fn->result == MOTH_T_VOID)
        return gen_fail_start(g, alt, "a call that answers nothing takes else return or else { … }");
    if (alt->kind == N_BLOCK && !gen_leaves(alt))
        return gen_fail_plain(g, alt, "this else must leave: its every path ends in return");
    while (nargs < gen_fn_regs(fn)) {
        args[nargs].is_const = 1;
        args[nargs].k = 0;
        args[nargs].type = MOTH_T_U64;
        args[nargs].reg = GEN_NOREG;
        nargs++;
    }
    if ((slot = gen_slot(g, c, n)) == 0 ||
        gen_emit(g, c, GEN_INSN(ISA_ST | ISA_MEM | ISA_DW, GEN_FP, 0, slot, 0)) != 0 ||
        (r = gen_reg(g, c, n)) < 0 ||
        gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_X | ISA_MOV, r, GEN_FP, 0, 0)) != 0 ||
        gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_K | ISA_ADD, r, 0, 0, slot)) != 0)
        return -1;
    args[nargs].is_const = 0;
    args[nargs].reg = r;
    args[nargs].type = MOTH_T_U64;
    nargs++;
    if (gen_call_helper(g, c, fn->helper, args, nargs, fn->result, v, n, 0) != 0)
        return -1;
    if ((ok = gen_label_new(g)) == 0 || (r = gen_reg(g, c, n)) < 0 ||
        gen_emit(g, c, GEN_INSN(ISA_LDX | ISA_MEM | ISA_DW, r, GEN_FP, slot, 0)) != 0 ||
        gen_jump(g, c, ISA_JMP | ISA_K | ISA_JEQ, r, -1, 0, ok) != 0)
        return -1;
    c->busy &= (uint16_t)~(1u << r);
    if (alt->kind == N_RETURN || alt->kind == N_BREAK || alt->kind == N_CONTINUE) {
        if (gen_stmt(g, c, alt) != 0)
            return -1;
    } else if (alt->kind == N_BLOCK) {
        gen_local *scope = c->locals, *err = lang_new(g->ar, sizeof(*err));

        if (err == 0)
            return lang_fail(g->e, alt->line, alt->col, "the chunk is past the compile arena", 0, 0);
        err->name = "err";
        err->nlen = 3;
        err->type = MOTH_T_S64;
        err->slot = slot;
        err->next = c->locals;
        c->locals = err;
        if (gen_block(g, c, alt) != 0)
            return -1;
        c->locals = scope;
    } else {
        if (gen_expr(g, c, alt, &e) != 0)
            return -1;
        if (!gen_compatible(fn->result, e.type))
            return gen_fail_start(g, alt, "a value of another type than the call answers");
        if (e.is_const) {
            if (gen_mov_k(g, c, v->reg, e.k) != 0)
                return -1;
        } else if (gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_X | ISA_MOV, v->reg, e.reg, 0, 0)) != 0) {
            return -1;
        }
        gen_free(c, &e);
    }
    gen_place(c, ok);
    return 0;
}

/* A function's body where it is called: like gen_body, but what follows is
   the caller's code, so it ends at a label rather than at EXIT. A body that
   can fall off its end answers 0, as one the host runs does. */
static int gen_body_inline(gen_comp *g, gen_code *c, const lang_node *lit)
{
    if (lit->arrow) {
        lang_node ret;

        __builtin_memset(&ret, 0, sizeof(ret));
        ret.kind = N_RETURN;
        ret.line = lit->b->line;
        ret.col = lit->b->col;
        ret.a = (lang_node *)lit->b;
        if (gen_return(g, c, &ret) != 0)
            return -1;
    } else if (gen_block(g, c, lit->b) != 0) {
        return -1;
    }
    if (!lit->arrow && !gen_leaves(lit->b) &&
        gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_K | ISA_MOV, 0, 0, 0, 0)) != 0)
        return -1;
    gen_place(c, c->exit);
    return 0;
}

/* A call to one of the chunk's own functions: its body, compiled here. The
   arguments land in slots of their own, and the body sees those and nothing
   else of the caller's, so a name it does not declare is a global, a percpu
   value or a constant, never a let or a context around it. `return` inside
   it leaves the body and not the program: it moves its value to r0 and jumps
   to a label at the end of what is compiled here. The place of the call is
   the place the body is checked against, so one function called at top level
   and inside a host's function is checked once for each. */
__attribute__((noinline)) static int gen_inline(gen_comp *g, gen_code *c, const lang_node *n,
                                                gen_fn *f, gen_val *v)
{
    const lang_node *lit = f->node, *p, *arg;
    gen_local *params = 0, *l, *scope = c->locals;
    gen_label *exit = c->exit, *brk = c->brk, *cont = c->cont, *done;
    const char *cname = c->cname;
    uint32_t cnlen = c->cnlen, frame = c->frame;
    const char *hidden = c->hidden;
    uint32_t hiddenlen = c->hiddenlen;
    uint8_t answer = c->answer, voids = c->returns_void, result;
    gen_val av;
    int slot[GEN_MAX_PARAMS], np = 0, i, s0 = 0, t, rc;

    if (f->inlining)
        return gen_fail_start(g, n->a, "a call to a function the call is inside: a cycle");
    if (g->inlining == GEN_MAX_INLINE)
        return gen_fail_start(g, n->a, "calls inside calls past what a chunk holds");
    for (p = lit->a; p != 0; p = p->next)
        np++;
    for (arg = n->b, i = 0; arg != 0; arg = arg->next)
        i++;
    if (i != np)
        return gen_fail_start(g, n->a, "the wrong number of arguments");

    /* the arguments, read where the call is, each into a slot of its own */
    for (arg = n->b, p = lit->a, i = 0; arg != 0; arg = arg->next, p = p->next, i++) {
        if (gen_expr(g, c, arg, &av) != 0)
            return -1;
        if (av.type == MOTH_T_VOID || !gen_compatible(p->type, av.type))
            return gen_fail_start(g, arg, "an argument of another type than the parameter");
        if ((slot[i] = gen_slot(g, c, arg)) == 0 || gen_inreg(g, c, &av, arg) != 0 ||
            gen_emit(g, c, GEN_INSN(ISA_STX | ISA_MEM | ISA_DW, GEN_FP, av.reg, slot[i], 0)) != 0)
            return -1;
        gen_free(c, &av);
    }
    for (p = lit->a, i = 0; p != 0; p = p->next, i++) {
        if ((l = lang_new(g->ar, sizeof(*l))) == 0)
            return lang_fail(g->e, n->line, n->col, "the chunk is past the compile arena", 0, 0);
        l->name = p->name;
        l->nlen = p->nlen;
        l->type = p->type;
        l->slot = slot[i];
        l->next = params;
        params = l;
    }
    /* r0 is where the body leaves its answer: what the caller holds there waits */
    if ((c->busy & 1u) &&
        ((s0 = gen_slot(g, c, n)) == 0 ||
         gen_emit(g, c, GEN_INSN(ISA_STX | ISA_MEM | ISA_DW, GEN_FP, 0, s0, 0)) != 0))
        return -1;
    if ((done = gen_label_new(g)) == 0)
        return -1;

    c->locals = params;
    c->cname = 0;                       /* nor the context of a function around it */
    c->cnlen = 0;
    c->hidden = cname;
    c->hiddenlen = cnlen;
    c->exit = done;
    c->brk = 0;                         /* a loop around the call is not its own */
    c->cont = 0;
    c->answer = lit->type;
    c->returns_void = 0;
    f->inlining = 1;
    g->inlining++;
    rc = gen_body_inline(g, c, lit);
    g->inlining--;
    f->inlining = 0;
    result = c->answer;                 /* declared, or what its returns answered */
    c->locals = scope;
    c->cname = cname;
    c->cnlen = cnlen;
    c->hidden = hidden;
    c->hiddenlen = hiddenlen;
    c->exit = exit;
    c->brk = brk;
    c->cont = cont;
    c->answer = answer;
    c->returns_void = voids;
    if (rc != 0)
        return -1;

    v->is_const = 0;
    v->type = result;
    v->reg = GEN_NOREG;
    if (result != MOTH_T_VOID) {
        if ((t = gen_reg(g, c, n)) < 0 ||
            (t != 0 && gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_X | ISA_MOV, t, 0, 0, 0)) != 0))
            return -1;
        v->reg = t;
    }
    if (s0 != 0 && gen_emit(g, c, GEN_INSN(ISA_LDX | ISA_MEM | ISA_DW, 0, GEN_FP, s0, 0)) != 0)
        return -1;
    c->frame = frame;
    return 0;
}

/* Whether `n` and what follows it fit in `budget` nodes with no loop among
   them: what is left of the budget, or -1. A function's body that fits
   GEN_INLINE_NODES is inlined where it is called; any other is compiled once
   for each program that calls it, and called. */
static int gen_small(const lang_node *n, int budget)
{
    for (; n != 0; n = n->next) {
        if (n->kind == N_FOR || n->kind == N_WHILE || --budget < 0)
            return -1;
        if ((budget = gen_small(n->a, budget)) < 0 || (budget = gen_small(n->b, budget)) < 0 ||
            (budget = gen_small(n->c, budget)) < 0)
            return -1;
    }
    return budget;
}

static int gen_body(gen_comp *g, gen_code *c, const lang_node *body, int arrow);

/* One of the chunk's own functions, compiled for the program `c` is part of:
   once, the first time it is called there, into code of its own. It sees
   what an inlined one does: its parameters, which arrive in r1 to r5 and go
   each to a slot of its own, and the state's names; it is checked against
   the program's place. */
static gen_ool *gen_ool_get(gen_comp *g, gen_code *c, gen_fn *f, const lang_node *at)
{
    gen_code *prog = c->prog, *k;
    const lang_node *lit = f->node, *p;
    gen_local *params = 0, *l;
    gen_ool *o;
    int i, s, rc;

    for (o = prog->ools; o != 0; o = o->next)
        if (o->f == f)
            return o;
    if ((o = lang_new(g->ar, sizeof(*o))) == 0) {
        lang_fail(g->e, at->line, at->col, "the chunk is past the compile arena", 0, 0);
        return 0;
    }
    o->f = f;
    o->at = f->node;
    o->all = g->ools;
    g->ools = o;
    k = &o->code;
    k->in_fn = prog->in_fn;
    k->prog = prog;
    k->self = o;
    k->outer = c->outer;
    k->hidden = prog->cname;    /* the context of the program is not the function's */
    k->hiddenlen = prog->cnlen;
    k->answer = lit->type;
    if ((k->exit = gen_label_new(g)) == 0)
        return 0;
    for (p = lit->a, i = 1; p != 0; p = p->next, i++) {
        if ((s = gen_slot(g, k, p)) == 0 ||
            gen_emit(g, k, GEN_INSN(ISA_STX | ISA_MEM | ISA_DW, GEN_FP, i, s, 0)) != 0)
            return 0;
        if ((l = lang_new(g->ar, sizeof(*l))) == 0) {
            lang_fail(g->e, p->line, p->col, "the chunk is past the compile arena", 0, 0);
            return 0;
        }
        l->name = p->name;
        l->nlen = p->nlen;
        l->type = p->type;
        l->slot = s;
        l->next = params;
        params = l;
    }
    k->locals = params;
    f->inlining = 1;
    g->inlining++;
    rc = gen_body(g, k, lit->b, lit->arrow);
    g->inlining--;
    f->inlining = 0;
    if (rc != 0)
        return 0;
    o->result = k->answer;
    o->next = prog->ools;
    prog->ools = o;
    return o;
}

/* A call to one of the chunk's own functions that is not inlined: its
   arguments in r1 to r5, its answer in r0, as a helper's. */
__attribute__((noinline)) static int gen_call_own(gen_comp *g, gen_code *c, const lang_node *n,
                                                  gen_fn *f, gen_val *v)
{
    const lang_node *lit = f->node, *p, *arg;
    gen_val args[GEN_MAX_PARAMS];
    gen_ool *o;
    int np = 0, i;

    if (f->inlining)
        return gen_fail_start(g, n->a, "a call to a function the call is inside: a cycle");
    if (g->inlining == GEN_MAX_INLINE)
        return gen_fail_start(g, n->a, "calls inside calls past what a chunk holds");
    for (p = lit->a; p != 0; p = p->next)
        np++;
    for (arg = n->b, i = 0; arg != 0; arg = arg->next)
        i++;
    if (i != np)
        return gen_fail_start(g, n->a, "the wrong number of arguments");
    for (arg = n->b, p = lit->a, i = 0; arg != 0; arg = arg->next, p = p->next, i++) {
        if (gen_expr(g, c, arg, &args[i]) != 0)
            return -1;
        if (args[i].type == MOTH_T_VOID || !gen_compatible(p->type, args[i].type))
            return gen_fail_start(g, arg, "an argument of another type than the parameter");
    }
    if ((o = gen_ool_get(g, c, f, n)) == 0)
        return -1;
    return gen_call_helper(g, c, 0, args, np, o->result, v, n, o);
}

static int gen_call(gen_comp *g, gen_code *c, const lang_node *n, gen_val *v)
{
    const lang_node *callee = n->a, *arg;
    const moth_libfn *fn;
    gen_val args[5];
    int nargs = 0, conv, sg, p, argc = 0;

    if (n->c != 0 && ((fn = gen_libfn_find(g, callee)) == 0 || !fn->fails))
        return gen_fail_start(g, n->c, "else follows only a call that can fail");
    if (callee->kind == N_NAME && lang_eq(callee->name, callee->nlen, "starts"))
        return gen_bool_value(g, c, n, v);

    /* e.field(i), on the context */
    if (callee->kind == N_DOT && gen_is_ctx(c, callee->a)) {
        const moth_field *f = 0;
        uint32_t i;

        for (i = 0; i < c->ctx->nfields; i++)
            if (lang_eq(callee->name, callee->nlen, c->ctx->fields[i].name))
                f = &c->ctx->fields[i];
        if (f == 0)
            return gen_fail(g, callee, "the context has no such field");
        if (f->count == 0)
            return gen_fail(g, callee, "this field takes no index");
        if (n->b == 0 || n->b->next != 0)
            return gen_fail(g, callee, "an indexed field takes one index");
        if (gen_expr(g, c, n->b, &args[0]) != 0)
            return -1;
        if (!gen_is_int(args[0].type))
            return gen_fail_plain(g, n->b, "an index is an integer");
        v->is_const = 0;
        v->type = f->type;
        /* a constant one is an offset, and the load proves the read; one past
           the count is refused, unless only this copy of an unrolled loop
           knows it, which ends the run where it runs, as a[i] does */
        if (args[0].is_const) {
            int64_t k = (uint64_t)args[0].k < f->count ? args[0].k : 0;

            if (k != args[0].k) {
                if (!args[0].copy)
                    return gen_fail(g, callee, "an index outside the field's count");
                if (gen_fault_now(g, c, MOTH_LANG_RANGE) != 0)
                    return -1;
            }
            if ((v->reg = gen_reg(g, c, n)) < 0)
                return -1;
            return gen_emit(g, c, GEN_INSN(ISA_LDX | ISA_MEM | ISA_DW, v->reg, GEN_CTX,
                                           f->off + 8 * (int)k, 0));
        }
        /* one that is a value is tested against the count, read as unsigned,
           and the read is checked where it lands as it runs */
        if (gen_range_check(g, c, args[0].reg, f->count) != 0 ||
            gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_K | ISA_LSH, args[0].reg, 0, 0, 3)) != 0 ||
            gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_X | ISA_ADD, args[0].reg, GEN_CTX, 0, 0)) != 0 ||
            gen_emit(g, c, GEN_INSN(ISA_LDX | ISA_MEM | ISA_DW, args[0].reg, args[0].reg, f->off, 0)) != 0)
            return -1;
        v->reg = args[0].reg;           /* the index's register holds the value */
        return 0;
    }

    if (callee->kind == N_NAME && lang_eq(callee->name, callee->nlen, "swap"))
        return gen_swap(g, c, n, v);
    if (callee->kind == N_NAME && lang_eq(callee->name, callee->nlen, "cas"))
        return gen_cas(g, c, n, v);

    if ((conv = gen_conv(callee, &sg)) != 0) {
        if (n->b == 0 || n->b->next != 0)
            return gen_fail(g, callee, "a conversion takes one value");
        if (gen_expr(g, c, n->b, v) != 0)
            return -1;
        if (!gen_is_int(v->type))
            return gen_fail(g, callee, "a conversion takes an integer");
        v->type = sg ? MOTH_T_S64 : MOTH_T_U64;
        if (v->is_const) {
            uint64_t k = (uint64_t)v->k;

            if (conv < 64) {
                k &= (1ULL << conv) - 1;
                if (sg && (k >> (conv - 1)) & 1)
                    k |= ~((1ULL << conv) - 1);
            }
            v->k = (int64_t)k;
            return 0;
        }
        if (conv == 64)
            return 0;
        if (sg)
            return gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_X | ISA_MOV, v->reg, v->reg, conv, 0));
        if (conv == 32)
            return gen_emit(g, c, GEN_INSN(ISA_ALU | ISA_X | ISA_MOV, v->reg, v->reg, 0, 0));
        return gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_K | ISA_AND, v->reg, 0, 0, (1 << conv) - 1));
    }

    if (callee->kind == N_NAME) {
        gen_fn *own = gen_fn_find(g, callee->name, callee->nlen);

        if (own != 0)
            return own->inline_ok ? gen_inline(g, c, n, own, v) : gen_call_own(g, c, n, own, v);
    }

    if ((fn = gen_libfn_find(g, callee)) == 0)
        return gen_fail_start(g, callee, "no such function");
    if (!(fn->where & (c->in_fn ? MOTH_AT_FN : MOTH_AT_TOP)))
        return gen_fail_start(g, callee, c->in_fn ? "this host function is called at top level only"
                                                  : "this host function is called only inside a function it runs");
    for (arg = n->b; arg != 0; arg = arg->next)
        argc++;
    if (argc > fn->nparams || argc < fn->nparams - fn->nopt)
        return gen_fail_start(g, callee, "the wrong number of arguments");

    if (gen_fn_regs(fn) > 5)
        return gen_fail_start(g, callee, "this host function takes more than five registers");
    arg = n->b;
    for (p = 0; p < fn->nparams && arg != 0; p++, arg = arg->next) {
        uint8_t want = fn->param[p];

        if (gen_array_width(want) != 0) {
            const gen_local *bl = gen_array_arg(g, c, arg, "a u8 array by name goes here: a let b: u8[N]");
            int r;

            if (bl == 0 || (r = gen_reg(g, c, arg)) < 0 ||
                gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_X | ISA_MOV, r, GEN_FP, 0, 0)) != 0 ||
                gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_K | ISA_ADD, r, 0, 0, bl->slot)) != 0)
                return -1;
            args[nargs].is_const = 0;
            args[nargs].reg = r;
            args[nargs].type = MOTH_T_U64;
            nargs++;
            args[nargs].is_const = 1;
            if (bl->elem != 1)
                return gen_fail_start(g, arg, "a host function takes an array of u8");
            args[nargs].k = bl->count;
            args[nargs].type = MOTH_T_U64;
            args[nargs].reg = GEN_NOREG;
            nargs++;
            continue;
        }

        if (want == MOTH_T_FN) {
            uint32_t idx;

            if (arg->kind != N_FN)
                return gen_fail_start(g, arg, "a function literal goes here: fn(e) { … }");
            if (gen_compile_fn(g, c, fn->ctx, arg, &idx) != 0)
                return -1;
            args[nargs].is_const = 1;
            args[nargs].k = idx;
            args[nargs].type = MOTH_T_U64;
            args[nargs].reg = GEN_NOREG;
            nargs++;
            continue;
        }
        if (arg->kind == N_FN)
            return gen_fail_start(g, arg, "a function where a value goes");
        if (gen_expr(g, c, arg, &args[nargs]) != 0)
            return -1;
        if (!gen_compatible(want, args[nargs].type))
            return gen_fail_start(g, arg, "an argument of the wrong type");
        nargs++;
    }
    if (fn->fails && n->c == 0)
        return gen_fail_start(g, callee, "this call can fail: say what then with else");
    if (fn->fails)
        return gen_fallible(g, c, n, fn, args, nargs, v);
    return gen_call_helper(g, c, fn->helper, args, nargs, fn->result, v, n, 0);
}

/* Inside a function, a global read and also set with `=` is a read and a
   write another CPU can come between. */
static int gen_touch_global(gen_comp *g, gen_code *c, const gen_sym *sym, int set, const lang_node *at)
{
    gen_touch *t;

    if (!c->in_fn)
        return 0;
    c = c->prog;                /* a function compiled for a program touches what it does */
    for (t = c->touched; t != 0 && t->sym != sym; t = t->next)
        ;
    if (t == 0) {
        if ((t = lang_new(g->ar, sizeof(*t))) == 0)
            return lang_fail(g->e, at->line, at->col, "the chunk is past the compile arena", 0, 0);
        t->sym = sym;
        t->next = c->touched;
        c->touched = t;
    }
    if (set ? t->read : t->set)
        return gen_fail(g, at, set ? "this function reads it, so = is not whole: another CPU can "
                                     "write between; use += -= |= &= ^=, swap or cas"
                                   : "this function sets it with =, so reading it is not whole: "
                                     "another CPU can write between; use += -= |= &= ^=, swap or cas");
    if (set)
        t->set = 1;
    else
        t->read = 1;
    return 0;
}

__attribute__((noinline)) static int gen_name(gen_comp *g, gen_code *c, const lang_node *n, gen_val *v)
{
    gen_local *l;
    gen_sym *sym;
    const moth_const *k;

    if (gen_is_ctx(c, n))
        return gen_fail(g, n, "the context is not a value: read one of its fields");
    if ((l = gen_local_find(c, n->name, n->nlen)) != 0) {
        if (gen_array_width(l->type) != 0)
            return gen_fail(g, n, "an array is indexed, compared with a string, or passed to a host function");
        if (l->konst) {
            v->is_const = 1;
            v->copy = 1;
            v->k = l->k;
            v->type = l->type;
            v->reg = GEN_NOREG;
            return 0;
        }
        if ((v->reg = gen_reg(g, c, n)) < 0)
            return -1;
        v->is_const = 0;
        v->type = l->type;
        return gen_emit(g, c, GEN_INSN(ISA_LDX | ISA_MEM | ISA_DW, v->reg, GEN_FP, l->slot, 0));
    }
    if (c->outer != 0 && gen_local_find(c->outer, n->name, n->nlen) != 0)
        return gen_fail(g, n, "a function cannot read a let of the code around it: a capture is not built");
    if ((sym = gen_sym_find(g, n->name, n->nlen)) != 0 && sym->kind == MOTH_K_PERCPU) {
        gen_val slot;

        if (c->in_fn)
            return gen_fail(g, n, "a percpu value is read summed at top level; "
                                  "reading one in a function is not built");
        slot.is_const = 1;
        slot.k = sym->idx;
        slot.type = MOTH_T_U64;
        return gen_call_helper(g, c, LANG_H_SUM, &slot, 1, sym->type, v, n, 0);
    }
    if (sym != 0) {
        if (gen_touch_global(g, c, sym, 0, n) != 0)
            return -1;
        if ((v->reg = gen_reg(g, c, n)) < 0 || gen_map_addr(g, c, v->reg, sym->kind, sym->idx * 8) != 0)
            return -1;
        v->is_const = 0;
        v->type = sym->type;
        return gen_emit(g, c, GEN_INSN(ISA_LDX | ISA_MEM | ISA_DW, v->reg, v->reg, 0, 0));
    }
    if ((k = gen_const_find(g, n->name, n->nlen)) != 0) {
        v->is_const = 1;
        v->k = k->value;
        v->type = MOTH_T_S64;
        v->reg = GEN_NOREG;
        return 0;
    }
    if (gen_is_hidden(c, n))
        return gen_fail(g, n, GEN_NO_CTX);
    return gen_fail(g, n, "no such name");
}

/* Folds two constants the way the instructions would compute them; 1 when
   it did. Division by a constant 0 is refused here rather than at run time. */
__attribute__((noinline)) static int gen_fold(gen_comp *g, const lang_node *n, gen_val *a, const gen_val *b, int *err)
{
    uint64_t x = (uint64_t)a->k, y = (uint64_t)b->k, r;
    int sg = a->type == MOTH_T_S64;

    *err = 0;
    switch (n->op) {
    case T_PLUS: r = x + y; break;
    case T_MINUS: r = x - y; break;
    case T_STAR: r = x * y; break;
    case T_AMP: r = x & y; break;
    case T_PIPE: r = x | y; break;
    case T_CARET: r = x ^ y; break;
    case T_SHL: r = x << (y & 63); break;
    case T_SHR: r = sg ? (uint64_t)(a->k >> (y & 63)) : x >> (y & 63); break;
    case T_SLASH:
    case T_PERCENT:
        if (y == 0) {
            *err = gen_fail_plain(g, n, "a division by a constant 0");
            return 1;
        }
        if (sg && (int64_t)y == -1)
            r = n->op == T_SLASH ? (uint64_t)0 - x : 0;
        else if (sg)
            r = (uint64_t)(n->op == T_SLASH ? (int64_t)x / (int64_t)y : (int64_t)x % (int64_t)y);
        else
            r = n->op == T_SLASH ? x / y : x % y;
        break;
    default:
        return 0;
    }
    a->k = (int64_t)r;
    return 1;
}

static uint8_t gen_alu_code(int op)
{
    switch (op) {
    case T_PLUS: return ISA_ADD;
    case T_MINUS: return ISA_SUB;
    case T_STAR: return ISA_MUL;
    case T_SLASH: return ISA_DIV;
    case T_PERCENT: return ISA_MOD;
    case T_AMP: return ISA_AND;
    case T_PIPE: return ISA_OR;
    case T_CARET: return ISA_XOR;
    case T_SHL: return ISA_LSH;
    default: return ISA_RSH;
    }
}

static int gen_is_compare(int op)
{
    return op == T_EQ || op == T_NE || op == T_LT || op == T_LE || op == T_GT || op == T_GE;
}

static uint8_t gen_size_of(uint8_t elem)
{
    return elem == 8 ? ISA_DW : elem == 4 ? ISA_W : elem == 2 ? ISA_H : ISA_B;
}

/* The load an element needs: a narrow signed one extends its sign. */
static uint8_t gen_elem_load(const gen_local *l)
{
    return (uint8_t)(ISA_LDX | (l->esign && l->elem < 8 ? ISA_MEMSX : ISA_MEM) | gen_size_of(l->elem));
}

/* Where `a[i]` is: `*reg` a register holding its address, or -1 and `*off`
   an offset off the frame when the index is a constant. An index that is not
   ends the run with MOTH_LANG_RANGE when it is past the last element; it is
   read as unsigned, so a negative one is past it too. A constant one past it
   is refused, unless it is a constant only in this copy of an unrolled loop:
   that copy ends the run where it runs, as the loop the VM repeats would,
   and one a test steps over does nothing. */
__attribute__((noinline)) static int gen_index_at(gen_comp *g, gen_code *c, const lang_node *n,
                                                  const gen_local **out, int *reg, int *off)
{
    const lang_node *an = n->a;
    const gen_local *l;
    gen_val iv;
    int r;

    if (an->kind != N_NAME || (l = gen_local_find(c, an->name, an->nlen)) == 0 ||
        gen_array_width(l->type) == 0)
        return gen_fail_plain(g, n, "an array of a let is indexed, by name: a let a: w[N]");
    *out = l;
    if (gen_expr(g, c, n->b, &iv) != 0)
        return -1;
    if (!gen_is_int(iv.type))
        return gen_fail_plain(g, n, "an index is an integer");
    if (iv.is_const) {
        *reg = -1;
        if ((uint64_t)iv.k < l->count) {
            *off = l->slot + (int)(iv.k * (int64_t)l->elem);
            return 0;
        }
        if (!iv.copy)
            return gen_fail_plain(g, n, "an index outside the array");
        *off = l->slot;                 /* the element no run reaches: the first */
        return gen_fault_now(g, c, MOTH_LANG_RANGE);
    }
    if (gen_inreg(g, c, &iv, n) != 0)
        return -1;
    if (gen_range_check(g, c, iv.reg, l->count) != 0)
        return -1;
    /* r10 and the slot first: the load sees where the array is, and counts
       it in the frame a call of the program's own goes below */
    if ((r = gen_reg(g, c, n)) < 0 ||
        gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_X | ISA_MOV, r, GEN_FP, 0, 0)) != 0 ||
        gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_K | ISA_ADD, r, 0, 0, l->slot)) != 0)
        return -1;
    if (l->elem > 1 && gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_K | ISA_MUL, iv.reg, 0, 0, l->elem)) != 0)
        return -1;
    if (gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_X | ISA_ADD, r, iv.reg, 0, 0)) != 0)
        return -1;
    gen_free(c, &iv);
    *reg = r;
    *off = 0;
    return 0;
}

/* `a[i]`: the element, widened as its width is declared. */
__attribute__((noinline)) static int gen_index(gen_comp *g, gen_code *c, const lang_node *n, gen_val *v)
{
    const gen_local *l;
    int reg, off, dst;

    if (gen_index_at(g, c, n, &l, &reg, &off) != 0)
        return -1;
    if (reg >= 0) {
        dst = reg;                      /* the address is done with: its register holds the value */
    } else if ((dst = gen_reg(g, c, n)) < 0) {
        return -1;
    }
    if (gen_emit(g, c, GEN_INSN(gen_elem_load(l), dst, reg < 0 ? GEN_FP : reg, off, 0)) != 0)
        return -1;
    v->is_const = 0;
    v->reg = dst;
    v->type = l->esign ? MOTH_T_S64 : MOTH_T_U64;
    return 0;
}

/* A divisor that is 0 ends the run with MOTH_LANG_DIV0. */
static int gen_div_check(gen_comp *g, gen_code *c, int reg)
{
    if (gen_emit(g, c, GEN_INSN(ISA_JMP | ISA_K | ISA_JNE, reg, 0, 2, 0)) != 0)
        return -1;
    return gen_fault_now(g, c, MOTH_LANG_DIV0);
}

static int gen_arith(gen_comp *g, gen_code *c, const lang_node *n, gen_val *v)
{
    gen_val b;
    uint8_t code;
    int sg, err;

    if (gen_expr(g, c, n->a, v) != 0)
        return -1;
    if (gen_expr(g, c, n->b, &b) != 0)
        return -1;
    if (!gen_is_int(v->type) || !gen_is_int(b.type))
        return gen_fail_plain(g, n, "arithmetic on something not an integer");
    v->type = (n->op == T_SHL || n->op == T_SHR) ? v->type : gen_arith_type(v->type, b.type);
    sg = v->type == MOTH_T_S64;
    v->copy |= b.copy;
    /* a divisor of 0 that only this copy of an unrolled loop knows ends the
       run where it runs, as the loop the VM repeats would; any other is refused */
    if ((n->op == T_SLASH || n->op == T_PERCENT) && b.is_const && b.k == 0) {
        if (!b.copy)
            return gen_fail_plain(g, n, "a division by a constant 0");
        gen_free(c, v);
        v->is_const = 1;
        v->k = 0;                       /* what no run reaches */
        return gen_fault_now(g, c, MOTH_LANG_DIV0);
    }
    if (v->is_const && b.is_const) {
        if (gen_fold(g, n, v, &b, &err))
            return err;
    }
    code = gen_alu_code(n->op);
    if (n->op == T_SHR && sg)
        code = ISA_ARSH;
    if (gen_inreg(g, c, v, n) != 0)
        return -1;
    if (b.is_const && gen_fits32(b.k) &&
        !((n->op == T_SHL || n->op == T_SHR) && (b.k < 0 || b.k > 63))) {
        return gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_K | code, v->reg, 0,
                                       (sg && (n->op == T_SLASH || n->op == T_PERCENT)) ? 1 : 0, b.k));
    }
    if (gen_inreg(g, c, &b, n) != 0)
        return -1;
    if ((n->op == T_SLASH || n->op == T_PERCENT) && gen_div_check(g, c, b.reg) != 0)
        return -1;
    if (gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_X | code, v->reg, b.reg,
                                (sg && (n->op == T_SLASH || n->op == T_PERCENT)) ? 1 : 0, 0)) != 0)
        return -1;
    gen_free(c, &b);
    return 0;
}

/* A condition's value as 0 or 1. */
static int gen_bool_value(gen_comp *g, gen_code *c, const lang_node *n, gen_val *v)
{
    gen_label *l = gen_label_new(g);
    int r;

    if (l == 0 || (r = gen_reg(g, c, n)) < 0)
        return -1;
    if (gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_K | ISA_MOV, r, 0, 0, 1)) != 0 ||
        gen_branch(g, c, n, 1, l) != 0 ||
        gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_K | ISA_MOV, r, 0, 0, 0)) != 0)
        return -1;
    gen_place(c, l);
    v->reg = r;
    v->is_const = 0;
    v->type = MOTH_T_BOOL;
    return 0;
}

static int gen_expr(gen_comp *g, gen_code *c, const lang_node *n, gen_val *v)
{
    if (lang_too_deep(g->floor))
        return gen_fail_plain(g, n, "an expression " LANG_TOO_DEEP);
    g->line = n->line;
    v->reg = GEN_NOREG;
    v->is_const = 0;
    v->copy = 0;
    switch (n->kind) {
    case N_INT:
        v->is_const = 1;
        v->k = (int64_t)n->ival;
        v->type = n->ival >> 63 ? MOTH_T_U64 : MOTH_T_S64;
        return 0;
    case N_BOOL:
        v->is_const = 1;
        v->k = (int64_t)n->ival;
        v->type = MOTH_T_BOOL;
        return 0;
    case N_NAME:
        return gen_name(g, c, n, v);
    case N_STRING:
        return gen_fail_plain(g, n, "a string is compared with a u8 array, b == \"…\", or passed to starts");
    case N_INDEX:
        return gen_index(g, c, n, v);
    case N_DOT: {
        const moth_field *f = 0;
        uint32_t i;

        if (gen_is_hidden(c, n->a))
            return gen_fail(g, n->a, GEN_NO_CTX);
        if (!gen_is_ctx(c, n->a))
            return gen_fail_plain(g, n, "a name with a dot is a library function, and this one is not called");
        for (i = 0; i < c->ctx->nfields; i++)
            if (lang_eq(n->name, n->nlen, c->ctx->fields[i].name))
                f = &c->ctx->fields[i];
        if (f == 0)
            return gen_fail(g, n, "the context has no such field");
        if (f->count != 0)
            return gen_fail(g, n, "this field takes an index: name(i)");
        if ((v->reg = gen_reg(g, c, n)) < 0)
            return -1;
        v->type = f->type;
        return gen_emit(g, c, GEN_INSN(ISA_LDX | ISA_MEM | ISA_DW, v->reg, GEN_CTX, f->off, 0));
    }
    case N_CALL:
        if (gen_call(g, c, n, v) != 0)
            return -1;
        if (v->type == MOTH_T_VOID)
            return gen_fail_start(g, n, "this call answers nothing");
        return 0;
    case N_FN:
        return gen_fail_plain(g, n, "a function literal goes straight to a host function that takes it");
    case N_UNARY:
        if (n->op == T_BANG)
            return gen_bool_value(g, c, n, v);
        if (gen_expr(g, c, n->a, v) != 0)
            return -1;
        if (!gen_is_int(v->type))
            return gen_fail_plain(g, n, "- and ~ take an integer");
        if (v->is_const) {
            v->k = n->op == T_MINUS ? (int64_t)(0 - (uint64_t)v->k) : ~v->k;
            return 0;
        }
        if (n->op == T_MINUS)
            return gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_K | ISA_NEG, v->reg, 0, 0, 0));
        return gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_K | ISA_XOR, v->reg, 0, 0, -1));
    case N_BINARY:
        if (n->op == T_ANDAND || n->op == T_OROR || gen_is_compare(n->op))
            return gen_bool_value(g, c, n, v);
        return gen_arith(g, c, n, v);
    default:
        return gen_fail_plain(g, n, "not an expression");
    }
}

/* Jumps to `l` when the condition is `when`, and falls through otherwise. */
/* A `let b: u8[N]` of this code, named where an array goes. */
static const gen_local *gen_array_arg(gen_comp *g, gen_code *c, const lang_node *n, const char *what)
{
    const gen_local *l;

    if (n->kind != N_NAME)
        return gen_fail_start(g, n, what), (const gen_local *)0;
    if ((l = gen_local_find(c, n->name, n->nlen)) == 0) {
        if (c->outer != 0 && gen_local_find(c->outer, n->name, n->nlen) != 0)
            gen_fail(g, n, "a function cannot read a let of the code around it: a capture is not built");
        else
            gen_fail(g, n, what);
        return 0;
    }
    if (l->type != MOTH_T_U8_ARRAY)
        return gen_fail(g, n, what), (const gen_local *)0;
    return l;
}

/* Jumps to `l` when a u8 array matches the string as `when` says: `whole`,
   the string and then a 0 unless it fills the array; otherwise only its
   bytes, as a prefix. Eight bytes at a time, the last word shifted to the
   length. */
__attribute__((noinline)) static int gen_string_test(gen_comp *g, gen_code *c, const lang_node *at,
                                                    const gen_local *b, const lang_node *str,
                                                    int whole, int when, gen_label *l)
{
    const uint8_t *lit = (const uint8_t *)str->name;
    uint32_t m = str->nlen, i, j;
    gen_label *miss = l;
    int rv, rk;

    if (b->elem != 1)
        return gen_fail_plain(g, str, "a string is compared with an array of u8");
    if (str->nlen > b->count)
        return gen_fail_plain(g, str, "a string longer than the array it is compared with");
    if (whole && m < b->count)
        m++;                        /* the 0 after it */
    if (m == 0)
        return when ? gen_jump(g, c, ISA_JMP | ISA_JA, -1, -1, 0, l) : 0;
    if (when && (miss = gen_label_new(g)) == 0)
        return -1;
    if ((rv = gen_reg(g, c, at)) < 0 || (rk = gen_reg(g, c, at)) < 0)
        return -1;
    for (i = 0; i < m; i += 8) {
        uint32_t k = m - i < 8 ? m - i : 8;
        uint64_t w = 0;

        for (j = 0; j < k; j++)
            w |= (uint64_t)(j + i < str->nlen ? lit[i + j] : 0) << (8 * j);
        if (gen_emit(g, c, GEN_INSN(ISA_LDX | ISA_MEM | ISA_DW, rv, GEN_FP, b->slot + (int)i, 0)) != 0)
            return -1;
        if (k < 8 && gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_K | ISA_LSH, rv, 0, 0, 64 - 8 * (int)k)) != 0)
            return -1;
        if (k < 8)
            w <<= 64 - 8 * k;
        if (gen_mov_k(g, c, rk, (int64_t)w) != 0 ||
            gen_jump(g, c, ISA_JMP | ISA_X | ISA_JNE, rv, rk, 0, miss) != 0)
            return -1;
    }
    c->busy &= (uint16_t)~((1u << rv) | (1u << rk));
    if (!when)
        return 0;
    if (gen_jump(g, c, ISA_JMP | ISA_JA, -1, -1, 0, l) != 0)
        return -1;
    gen_place(c, miss);
    return 0;
}

static int gen_branch(gen_comp *g, gen_code *c, const lang_node *n, int when, gen_label *l)
{
    gen_val a, b;

    if (lang_too_deep(g->floor))
        return gen_fail_plain(g, n, "a condition " LANG_TOO_DEEP);
    g->line = n->line;
    if (n->kind == N_UNARY && n->op == T_BANG)
        return gen_branch(g, c, n->a, !when, l);
    if (n->kind == N_BINARY && (n->op == T_ANDAND || n->op == T_OROR)) {
        int both = n->op == T_ANDAND;   /* && falls through only when both hold */

        if (when != both) {
            /* && jumping on false, || jumping on true: either side decides */
            if (gen_branch(g, c, n->a, when, l) != 0)
                return -1;
            return gen_branch(g, c, n->b, when, l);
        } else {
            gen_label *skip = gen_label_new(g);

            if (skip == 0 || gen_branch(g, c, n->a, !when, skip) != 0 ||
                gen_branch(g, c, n->b, when, l) != 0)
                return -1;
            gen_place(c, skip);
            return 0;
        }
    }
    if (n->kind == N_BINARY && (n->op == T_EQ || n->op == T_NE) &&
        (n->a->kind == N_STRING || n->b->kind == N_STRING)) {
        const lang_node *b = n->a->kind == N_STRING ? n->b : n->a, *s = n->a->kind == N_STRING ? n->a : n->b;
        const gen_local *bl = gen_array_arg(g, c, b, "a string is compared with a u8 array by name: b == \"…\"");

        return bl == 0 ? -1 : gen_string_test(g, c, n, bl, s, 1, n->op == T_EQ ? when : !when, l);
    }
    if (n->kind == N_CALL && n->a->kind == N_NAME && lang_eq(n->a->name, n->a->nlen, "starts")) {
        const lang_node *b = n->b, *s = b != 0 ? b->next : 0;
        const gen_local *bl;

        if (b == 0 || s == 0 || s->next != 0 || s->kind != N_STRING)
            return gen_fail_start(g, n, "starts takes a u8 array and a string: starts(b, \"…\")");
        if ((bl = gen_array_arg(g, c, b, "starts takes a u8 array by name: starts(b, \"…\")")) == 0)
            return -1;
        return gen_string_test(g, c, n, bl, s, 0, when, l);
    }
    if (n->kind == N_BINARY && gen_is_compare(n->op)) {
        static const struct { int op; uint8_t u, s, inv; } cmp[] = {
            { T_EQ, ISA_JEQ, ISA_JEQ, T_NE }, { T_NE, ISA_JNE, ISA_JNE, T_EQ },
            { T_LT, ISA_JLT, ISA_JSLT, T_GE }, { T_LE, ISA_JLE, ISA_JSLE, T_GT },
            { T_GT, ISA_JGT, ISA_JSGT, T_LE }, { T_GE, ISA_JGE, ISA_JSGE, T_LT },
        };
        int op = n->op, i, sg, swapped = 0;

        if (gen_expr(g, c, n->a, &a) != 0 || gen_expr(g, c, n->b, &b) != 0)
            return -1;
        if (gen_is_int(a.type) && gen_is_int(b.type)) {
            sg = gen_arith_type(a.type, b.type) == MOTH_T_S64;
        } else if (a.type == b.type && (op == T_EQ || op == T_NE) && a.type != MOTH_T_VOID) {
            sg = 0;
        } else {
            return gen_fail_plain(g, n, "a comparison of two things that do not compare");
        }
        if (!when) {
            for (i = 0; cmp[i].op != op; i++)
                ;
            op = cmp[i].inv;
        }
        if (a.is_const && b.is_const) {
            int64_t x = a.k, y = b.k;
            int r;

            switch (op) {
            case T_EQ: r = x == y; break;
            case T_NE: r = x != y; break;
            case T_LT: r = sg ? x < y : (uint64_t)x < (uint64_t)y; break;
            case T_LE: r = sg ? x <= y : (uint64_t)x <= (uint64_t)y; break;
            case T_GT: r = sg ? x > y : (uint64_t)x > (uint64_t)y; break;
            default: r = sg ? x >= y : (uint64_t)x >= (uint64_t)y; break;
            }
            return r ? gen_jump(g, c, ISA_JMP | ISA_JA, -1, -1, 0, l) : 0;
        }
        if (a.is_const) {   /* k < x is x > k */
            gen_val t = a;

            a = b;
            b = t;
            swapped = 1;
        }
        if (swapped) {
            switch (op) {
            case T_LT: op = T_GT; break;
            case T_LE: op = T_GE; break;
            case T_GT: op = T_LT; break;
            case T_GE: op = T_LE; break;
            default: break;
            }
        }
        for (i = 0; cmp[i].op != op; i++)
            ;
        if (b.is_const && gen_fits32(b.k)) {
            if (gen_jump(g, c, ISA_JMP | ISA_K | (sg ? cmp[i].s : cmp[i].u), a.reg, -1, (int32_t)b.k, l) != 0)
                return -1;
        } else {
            if (gen_inreg(g, c, &b, n) != 0 ||
                gen_jump(g, c, ISA_JMP | ISA_X | (sg ? cmp[i].s : cmp[i].u), a.reg, b.reg, 0, l) != 0)
                return -1;
        }
        gen_free(c, &a);
        gen_free(c, &b);
        return 0;
    }
    if (gen_expr(g, c, n, &a) != 0)
        return -1;
    if (a.type != MOTH_T_BOOL)
        return gen_fail_start(g, n, "a condition is a bool: write x != 0");
    if (a.is_const)
        return (a.k != 0) == when ? gen_jump(g, c, ISA_JMP | ISA_JA, -1, -1, 0, l) : 0;
    if (gen_jump(g, c, ISA_JMP | ISA_K | (when ? ISA_JNE : ISA_JEQ), a.reg, -1, 0, l) != 0)
        return -1;
    gen_free(c, &a);
    return 0;
}

/* ---- statements ----------------------------------------------------------- */

/* Whether an expression reads `name`. */
static int gen_mentions(const lang_node *n, const lang_node *name)
{
    const lang_node *arg;

    switch (n->kind) {
    case N_NAME:
        return n->nlen == name->nlen && lang_same(n->name, name->name, n->nlen);
    case N_CALL:
        for (arg = n->b; arg != 0; arg = arg->next)
            if (gen_mentions(arg, name))
                return 1;
        return gen_mentions(n->a, name);
    case N_UNARY:
    case N_DOT:
        return gen_mentions(n->a, name);
    case N_BINARY:
        return gen_mentions(n->a, name) || gen_mentions(n->b, name);
    default:
        return 0;
    }
}

__attribute__((noinline)) static int gen_store_global(gen_comp *g, gen_code *c, const gen_sym *sym, gen_val *v, const lang_node *at)
{
    int r;

    if (gen_inreg(g, c, v, at) != 0 || (r = gen_reg(g, c, at)) < 0)
        return -1;
    if (gen_map_addr(g, c, r, sym->kind, sym->idx * 8) != 0 ||
        gen_emit(g, c, GEN_INSN(ISA_STX | ISA_MEM | ISA_DW, r, v->reg, 0, 0)) != 0)
        return -1;
    c->busy &= (uint16_t)~(1u << r);
    gen_free(c, v);
    return 0;
}

/* `x += e` on a percpu value: this CPU's copy, which the host's held CPU makes
   this run's alone, so the add is plain. */
__attribute__((noinline)) static int gen_assign_percpu(gen_comp *g, gen_code *c, const lang_node *n,
                                                       const gen_sym *sym)
{
    int ra, rv;
    gen_val v;

    if (!c->in_fn)
        return gen_fail(g, n->a, "a percpu value is added to inside a function the host runs");
    if (n->op != T_ADDEQ && n->op != T_SUBEQ)
        return gen_fail(g, n->a, "a percpu value only adds: += or -=");
    if (gen_expr(g, c, n->b, &v) != 0)
        return -1;
    if (!gen_is_int(v.type))
        return gen_fail_plain(g, n, "a percpu value adds an integer");
    if ((ra = gen_reg(g, c, n)) < 0 || (rv = gen_reg(g, c, n)) < 0)
        return -1;
    if (gen_map_addr(g, c, ra, sym->kind, sym->idx * 8) != 0 ||
        gen_emit(g, c, GEN_INSN(ISA_LDX | ISA_MEM | ISA_DW, rv, ra, 0, 0)) != 0)
        return -1;
    if (v.is_const && gen_fits32(v.k)) {
        if (gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_K | (n->op == T_ADDEQ ? ISA_ADD : ISA_SUB),
                                    rv, 0, 0, v.k)) != 0)
            return -1;
    } else if (gen_inreg(g, c, &v, n) != 0 ||
               gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_X | (n->op == T_ADDEQ ? ISA_ADD : ISA_SUB),
                                       rv, v.reg, 0, 0)) != 0) {
        return -1;
    }
    if (gen_emit(g, c, GEN_INSN(ISA_STX | ISA_MEM | ISA_DW, ra, rv, 0, 0)) != 0)
        return -1;
    gen_free(c, &v);
    c->busy &= (uint16_t)~((1u << ra) | (1u << rv));
    return 0;
}

/* `a[i] = e`, and `a[i] += e` and the rest: the element's address is worked
   out once, so what the index does happens once. */
__attribute__((noinline)) static int gen_assign_index(gen_comp *g, gen_code *c, const lang_node *n)
{
    const gen_local *l;
    gen_val v;
    int reg, off, base, t;
    uint8_t code;

    if (gen_index_at(g, c, n->a, &l, &reg, &off) != 0)
        return -1;
    base = reg < 0 ? GEN_FP : reg;
    if (gen_expr(g, c, n->b, &v) != 0)
        return -1;
    if (!gen_is_int(v.type))
        return gen_fail_plain(g, n, "an array holds integers");
    if (n->op != T_ASSIGN) {
        if ((t = gen_reg(g, c, n)) < 0 ||
            gen_emit(g, c, GEN_INSN(gen_elem_load(l), t, base, off, 0)) != 0 ||
            gen_inreg(g, c, &v, n) != 0)
            return -1;
        code = n->op == T_ADDEQ ? ISA_ADD : n->op == T_SUBEQ ? ISA_SUB :
               n->op == T_OREQ ? ISA_OR : n->op == T_ANDEQ ? ISA_AND : ISA_XOR;
        if (gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_X | code, t, v.reg, 0, 0)) != 0)
            return -1;
        gen_free(c, &v);
        v.is_const = 0;
        v.reg = t;
    }
    if (gen_inreg(g, c, &v, n) != 0 ||
        gen_emit(g, c, GEN_INSN(ISA_STX | ISA_MEM | gen_size_of(l->elem), base, v.reg, off, 0)) != 0)
        return -1;
    gen_free(c, &v);
    if (reg >= 0)
        c->busy &= (uint16_t)~(1u << reg);
    return 0;
}

__attribute__((noinline)) static int gen_assign(gen_comp *g, gen_code *c, const lang_node *n)
{
    const lang_node *lv = n->a;
    gen_local *l = 0;
    gen_sym *sym = 0;
    gen_val v, old;
    uint8_t type;

    if (lv->kind == N_DOT && gen_is_ctx(c, lv->a))
        return gen_fail(g, lv, "the context is read only");
    if (lv->kind == N_INDEX)
        return gen_assign_index(g, c, n);
    if (lv->kind != N_NAME)
        return gen_fail_plain(g, lv, "only a name is assigned to");
    if (gen_is_ctx(c, lv))
        return gen_fail(g, lv, "the context is read only");
    if ((l = gen_local_find(c, lv->name, lv->nlen)) == 0) {
        if ((sym = gen_sym_find(g, lv->name, lv->nlen)) != 0 && sym->kind == MOTH_K_PERCPU)
            return gen_assign_percpu(g, c, n, sym);
        if (sym == 0) {
            if (c->outer != 0 && gen_local_find(c->outer, lv->name, lv->nlen) != 0)
                return gen_fail(g, lv, "a function cannot write a let of the code around it");
            return gen_fail(g, lv, gen_const_find(g, lv->name, lv->nlen) ? "a constant is not assigned"
                                                                           : "no such name");
        }
    }
    if (l != 0 && l->fixed)
        return gen_fail(g, lv, "a loop's own name is read, not assigned");
    type = l != 0 ? l->type : sym->type;
    if (n->op != T_ASSIGN && !gen_is_int(type))
        return gen_fail(g, lv, "+= and the rest take an integer");

    /* a global inside a function the host runs: any CPU may run it at once,
       so only operations that are whole */
    if (sym != 0 && c->in_fn) {
        uint8_t aop;
        int r;

        if (n->op == T_ASSIGN && gen_mentions(n->b, lv))
            return gen_fail(g, lv, "another CPU can write it between the read and the write: "
                                   "use += -= |= &= ^=");
        if (n->op == T_ASSIGN && gen_touch_global(g, c, sym, 1, lv) != 0)
            return -1;
        if (gen_expr(g, c, n->b, &v) != 0)
            return -1;
        if (!gen_compatible(type, v.type))
            return gen_fail_plain(g, n, "a value of the wrong type");
        if (n->op == T_ASSIGN)
            return gen_store_global(g, c, sym, &v, n);
        if (gen_inreg(g, c, &v, n) != 0)
            return -1;
        switch (n->op) {
        case T_ADDEQ: aop = ISA_ADD; break;
        case T_SUBEQ:
            aop = ISA_ADD;
            if (gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_K | ISA_NEG, v.reg, 0, 0, 0)) != 0)
                return -1;
            break;
        case T_OREQ: aop = ISA_OR; break;
        case T_ANDEQ: aop = ISA_AND; break;
        default: aop = ISA_XOR; break;
        }
        if ((r = gen_reg(g, c, n)) < 0 || gen_map_addr(g, c, r, sym->kind, sym->idx * 8) != 0 ||
            gen_emit(g, c, GEN_INSN(ISA_STX | ISA_ATOMIC | ISA_DW, r, v.reg, 0, aop)) != 0)
            return -1;
        c->busy &= (uint16_t)~(1u << r);
        gen_free(c, &v);
        return 0;
    }

    if (gen_expr(g, c, n->b, &v) != 0)
        return -1;
    if (!gen_compatible(type, v.type))
        return gen_fail_plain(g, n, "a value of the wrong type");
    if (n->op != T_ASSIGN) {
        lang_node fake = *lv;
        uint8_t code;

        fake.next = 0;
        if (gen_expr(g, c, &fake, &old) != 0 || gen_inreg(g, c, &v, n) != 0)
            return -1;
        code = n->op == T_ADDEQ ? ISA_ADD : n->op == T_SUBEQ ? ISA_SUB :
               n->op == T_OREQ ? ISA_OR : n->op == T_ANDEQ ? ISA_AND : ISA_XOR;
        if (gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_X | code, old.reg, v.reg, 0, 0)) != 0)
            return -1;
        gen_free(c, &v);
        v = old;
    }
    if (l != 0) {
        if (gen_inreg(g, c, &v, n) != 0 ||
            gen_emit(g, c, GEN_INSN(ISA_STX | ISA_MEM | ISA_DW, GEN_FP, v.reg, l->slot, 0)) != 0)
            return -1;
        gen_free(c, &v);
        return 0;
    }
    return gen_store_global(g, c, sym, &v, n);
}

/* `let b: u8[N]`: N elements, their bytes rounded up to 8, on the stack,
   zeroed: a slot given back by a call may hold what was spilled there. */
static int gen_let_array(gen_comp *g, gen_code *c, const lang_node *n)
{
    uint32_t size = ((uint32_t)n->ival * n->elem + 7u) & ~7u, i;
    gen_local *l;

    if (c->frame + size > MOTH_STACK)
        return gen_fail(g, n, "a program's values past its 512-byte stack");
    if ((l = lang_new(g->ar, sizeof(*l))) == 0)
        return lang_fail(g->e, n->line, n->col, "the chunk is past the compile arena", 0, 0);
    c->frame += size;
    if (c->frame > c->frame_max)
        c->frame_max = c->frame;
    l->name = n->name;
    l->nlen = n->nlen;
    l->type = n->type;
    l->count = (uint32_t)n->ival;
    l->elem = n->elem;
    l->esign = n->esign;
    l->slot = -(int)c->frame;
    for (i = 0; i < size; i += 8)
        if (gen_emit(g, c, GEN_INSN(ISA_ST | ISA_MEM | ISA_DW, GEN_FP, 0, l->slot + (int)i, 0)) != 0)
            return -1;
    l->next = c->locals;
    c->locals = l;
    return 0;
}

__attribute__((noinline)) static int gen_let(gen_comp *g, gen_code *c, const lang_node *n)
{
    gen_local *l;
    gen_val v;

    if (gen_local_find(c, n->name, n->nlen) != 0)
        return gen_fail(g, n, "a let by this name is already in scope");
    if (gen_array_width(n->type) != 0)
        return gen_let_array(g, c, n);
    if (gen_expr(g, c, n->a, &v) != 0)
        return -1;
    if (v.type == MOTH_T_VOID)
        return gen_fail(g, n, "a let needs a value");
    if (n->type != MOTH_T_VOID && !gen_compatible(n->type, v.type))
        return gen_fail(g, n, "a value of another type than the let says");
    if ((l = lang_new(g->ar, sizeof(*l))) == 0)
        return lang_fail(g->e, n->line, n->col, "the chunk is past the compile arena", 0, 0);
    l->name = n->name;
    l->nlen = n->nlen;
    l->type = n->type != MOTH_T_VOID ? n->type : v.type;
    if ((l->slot = gen_slot(g, c, n)) == 0)
        return -1;
    if (gen_inreg(g, c, &v, n) != 0 ||
        gen_emit(g, c, GEN_INSN(ISA_STX | ISA_MEM | ISA_DW, GEN_FP, v.reg, l->slot, 0)) != 0)
        return -1;
    gen_free(c, &v);
    l->next = c->locals;
    c->locals = l;
    return 0;
}

/* A name the chunk declares at top level: one namespace for globals,
   percpu values and the provider's constants, shared with the state. A name
   the state has is kept when it is declared again with its kind and type. */
static int gen_name_check(gen_comp *g, const lang_node *n, uint8_t kind)
{
    const gen_sym *sym;

    if (gen_const_find(g, n->name, n->nlen) != 0)
        return gen_fail(g, n, "a declaration by the name of a constant");
    sym = gen_sym_find(g, n->name, n->nlen);
    if (g->e->what != 0)
        return -1;
    if (sym != 0 && sym->declared)
        return gen_fail(g, n, "a name declared twice in one chunk");
    if (sym != 0 && sym->kind != kind)
        return gen_fail(g, n, kind == MOTH_K_PERCPU ? "the state has this name as a global"
                                                    : "the state has this name as a percpu value");
    return 0;
}

/* The next slot of a kind's table, or a refusal naming the name that does
   not fit. */
static int gen_state_slot(gen_comp *g, const lang_node *n, uint8_t kind, uint32_t *idx)
{
    uint32_t used = g->s->used[kind] + g->ndecl[kind];

    if (used >= g->s->cap[kind])
        return gen_fail(g, n, kind == MOTH_K_GLOBAL ? "the state holds no more globals"
                                                    : "the state holds no more percpu values");
    *idx = used;
    return 0;
}

__attribute__((noinline)) static int gen_global_decl(gen_comp *g, gen_code *c, const lang_node *n)
{
    gen_sym *sym;
    gen_val v;
    uint8_t type = n->type;

    if (gen_name_check(g, n, MOTH_K_GLOBAL) != 0)
        return -1;
    /* its own initializer reads what the state holds, or cannot name it */
    if (n->a != 0) {
        if (gen_expr(g, c, n->a, &v) != 0)
            return -1;
        if (v.type == MOTH_T_VOID)
            return gen_fail(g, n, "a global needs a value");
        if (type != MOTH_T_VOID && !gen_compatible(type, v.type))
            return gen_fail(g, n, "a value of another type than the global says");
        if (type == MOTH_T_VOID)
            type = v.type;
    }
    if ((sym = gen_sym_of(g, n->name, n->nlen, MOTH_K_GLOBAL)) != 0) {
        if (sym->type != type && !(n->type == MOTH_T_VOID && gen_compatible(sym->type, type)))
            return gen_fail(g, n, "the state has this global with another type");
    } else {
        if (g->e->what != 0)
            return -1;
        if ((sym = lang_new(g->ar, sizeof(*sym))) == 0)
            return lang_fail(g->e, n->line, n->col, "the chunk is past the compile arena", 0, 0);
        if (gen_state_slot(g, n, MOTH_K_GLOBAL, &sym->idx) != 0)
            return -1;
        sym->name = n->name;
        sym->nlen = n->nlen;
        sym->kind = MOTH_K_GLOBAL;
        sym->type = type;
        g->ndecl[MOTH_K_GLOBAL]++;
        sym->next = g->syms;
        g->syms = sym;
    }
    sym->declared = 1;
    return n->a != 0 ? gen_store_global(g, c, sym, &v, n) : 0;
}

/* `fn name(p: T, …) -> T …` at top level: the chunk's own, which its code
   from here on may call. One namespace with the state's names, the
   provider's functions and its constants. It is not in the state, so a
   later chunk does not see it. */
__attribute__((noinline)) static int gen_fn_decl(gen_comp *g, const lang_node *n)
{
    lang_node as_name;
    const lang_node *p, *q;
    gen_fn *f;
    int np = 0;

    __builtin_memset(&as_name, 0, sizeof(as_name));
    as_name.kind = N_NAME;
    as_name.name = n->name;
    as_name.nlen = n->nlen;
    if (gen_fn_find(g, n->name, n->nlen) != 0)
        return gen_fail(g, n, "a function by this name is already in the chunk");
    if (gen_const_find(g, n->name, n->nlen) != 0)
        return gen_fail(g, n, "a declaration by the name of a constant");
    if (gen_libfn_find(g, &as_name) != 0)
        return gen_fail(g, n, "a declaration by the name of a host function");
    if (gen_sym_find(g, n->name, n->nlen) != 0)
        return gen_fail(g, n, "a declaration by the name of a value in the state");
    if (g->e->what != 0)
        return -1;
    for (p = n->a; p != 0; p = p->next) {
        np++;
        for (q = n->a; q != p; q = q->next)
            if (q->nlen == p->nlen && lang_same(q->name, p->name, p->nlen))
                return gen_fail(g, p, "two parameters by one name");
    }
    if (np > GEN_MAX_PARAMS)
        return gen_fail(g, n, "a function of more parameters than a chunk holds");
    if ((f = lang_new(g->ar, sizeof(*f))) == 0)
        return lang_fail(g->e, n->line, n->col, "the chunk is past the compile arena", 0, 0);
    f->name = n->name;
    f->nlen = n->nlen;
    f->node = n;
    f->inline_ok = gen_small(n->b, GEN_INLINE_NODES) >= 0;
    f->next = g->fns;
    g->fns = f;
    return 0;
}

__attribute__((noinline)) static int gen_percpu_decl(gen_comp *g, const lang_node *n)
{
    gen_sym *sym;

    if (gen_name_check(g, n, MOTH_K_PERCPU) != 0)
        return -1;
    if ((sym = gen_sym_of(g, n->name, n->nlen, MOTH_K_PERCPU)) != 0) {
        if (sym->type != n->type)
            return gen_fail(g, n, "the state has this percpu value with another type");
    } else {
        if (g->e->what != 0)
            return -1;
        if ((sym = lang_new(g->ar, sizeof(*sym))) == 0)
            return lang_fail(g->e, n->line, n->col, "the chunk is past the compile arena", 0, 0);
        if (gen_state_slot(g, n, MOTH_K_PERCPU, &sym->idx) != 0)
            return -1;
        sym->name = n->name;
        sym->nlen = n->nlen;
        sym->kind = MOTH_K_PERCPU;
        sym->type = n->type;
        g->ndecl[MOTH_K_PERCPU]++;
        sym->next = g->syms;
        g->syms = sym;
    }
    sym->declared = 1;
    return 0;
}

static int gen_return(gen_comp *g, gen_code *c, const lang_node *n)
{
    gen_val v;

    if (n->a == 0) {
        if (c->answer != MOTH_T_VOID)
            return gen_fail_plain(g, n, "a return with no value where another returns one");
        c->returns_void = 1;
        if (gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_K | ISA_MOV, 0, 0, 0, 0)) != 0)
            return -1;
        return gen_jump(g, c, ISA_JMP | ISA_JA, -1, -1, 0, c->exit);
    }
    if (gen_expr(g, c, n->a, &v) != 0)
        return -1;
    if (v.type == MOTH_T_VOID || c->returns_void ||
        (c->answer != MOTH_T_VOID && !gen_compatible(c->answer, v.type)))
        return gen_fail_plain(g, n, "a return of another type than this function's other returns");
    if (c->answer == MOTH_T_VOID)
        c->answer = v.type;
    if (v.is_const) {
        if (gen_mov_k(g, c, 0, v.k) != 0)
            return -1;
    } else if (v.reg != 0 && gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_X | ISA_MOV, 0, v.reg, 0, 0)) != 0) {
        return -1;
    }
    gen_free(c, &v);
    return gen_jump(g, c, ISA_JMP | ISA_JA, -1, -1, 0, c->exit);
}

/* A loop, unrolled: the VM has no backward jump, so `max` is not a hint but
   what lets a loop be written at all, and the chunk says it. The copies run
   one after another, each behind the test its kind needs; `break` leaves
   them and `continue` goes on to the next. A loop that runs out of its `max`
   with its test still true falls into the `else`, where a chunk counts what
   it did not get to; one that ended because its test said so, or by `break`,
   steps over it.

   A range whose start is a constant gives each copy its name as a constant,
   so what the body does with it folds; one that starts at a value keeps it in
   a slot and adds 1 at the end of each copy. */
#define GEN_COUNT_CAP   (1u << 20)

/* The copies a loop is weighed by before it is compiled: its max, or the
   span of a range of two integers written as such when that is fewer. A
   bound that is a constant only once compiled, a name or a sum, does not
   lower it: then a loop around this one, weighing it before it is compiled,
   sees what it will be. */
static uint64_t gen_trips(const lang_node *n)
{
    uint64_t trips = n->ival;

    if (n->kind == N_FOR && n->a->kind == N_INT && n->a->next->kind == N_INT) {
        int64_t span = (int64_t)n->a->next->ival - (int64_t)n->a->ival;

        if (span < 0)
            span = 0;
        if ((uint64_t)span < trips)
            trips = (uint64_t)span;
    }
    return trips;
}

static uint64_t gen_count(const lang_node *n, uint32_t unroll);

/* What one copy of a loop's body weighs: a while's test is in each. */
static uint64_t gen_loop_body(const lang_node *n, uint32_t unroll)
{
    return gen_count(n->b, unroll) + (n->kind == N_WHILE ? gen_count(n->a, unroll) : 0);
}

/* The nodes of `n` and what follows it, to a cap, each as it compiles: a
   loop the VM repeats as its body once, and one that unrolls as a body for
   each copy, so the loops around it weigh it as they will hold it. */
static uint64_t gen_count(const lang_node *n, uint32_t unroll)
{
    uint64_t k = 0;

    for (; n != 0 && k < GEN_COUNT_CAP; n = n->next) {
        if (n->kind == N_FOR || n->kind == N_WHILE) {
            uint64_t per = gen_loop_body(n, unroll), all = gen_trips(n) * per;

            if (all == 0)
                all = per;              /* no copies: the body, compiled where no run reaches */

            k += 1 + gen_count(n->a, unroll) + (all > unroll ? per : all) + gen_count(n->c, unroll);
        } else {
            k += 1 + gen_count(n->a, unroll) + gen_count(n->b, unroll) + gen_count(n->c, unroll);
        }
    }
    return k < GEN_COUNT_CAP ? k : GEN_COUNT_CAP;
}

/* A loop the VM repeats: its body once, as code laid out after the program
   the way a function is, which a repeated call runs up to its max times in
   the frame of the code around it, so it reads that code's lets by r10 as
   that code does. The count arrives in r1, and the body answers what ends
   it: 0 to go on, which is `continue` and the end of the body; 1 for `break`
   and for a while whose test is false; 2 for `return`, whose value waits in
   a slot of the frame for the code after the call to take on to the exit.
   The else falls in where the unrolled loop's would: every copy ran. */
__attribute__((noinline)) static int gen_loop_rolled(gen_comp *g, gen_code *c, const lang_node *n,
                                                     gen_local *var, int64_t from, int konst, int test,
                                                     int cut, uint64_t trips, int ilim, int ivar)
{
    const lang_node *els = n->c;
    gen_local *scope = c->locals;
    gen_label *exit = c->exit, *brk = c->brk, *cont = c->cont, *out, *nxt, *bl, *rl;
    moth_insn *insns;
    uint32_t ninsns, cap;
    gen_ool *self = c->self, *o;
    gen_site *site;
    uint16_t busy = c->busy;
    int span = n->kind == N_FOR && test;
    int islot = 0, rslot, kslot = 0, r, rc, ra, returned;

    if ((rslot = gen_slot(g, c, n)) == 0 || (n->kind == N_FOR && (islot = gen_slot(g, c, n)) == 0))
        return -1;

    /* the count: a range's span, or none, where a bound is not a constant */
    if ((rc = gen_reg(g, c, n)) < 0)
        return -1;
    if (span) {
        if ((ra = gen_reg(g, c, n)) < 0 ||
            gen_emit(g, c, GEN_INSN(ISA_LDX | ISA_MEM | ISA_DW, rc, GEN_FP, ilim, 0)) != 0 ||
            (konst ? gen_mov_k(g, c, ra, from)
                   : gen_emit(g, c, GEN_INSN(ISA_LDX | ISA_MEM | ISA_DW, ra, GEN_FP, ivar, 0))) != 0 ||
            gen_emit(g, c, GEN_INSN(ISA_JMP | ISA_X | (var->type == MOTH_T_S64 ? ISA_JSGT : ISA_JGT),
                                    rc, ra, 1, 0)) != 0 ||
            gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_X | ISA_MOV, rc, ra, 0, 0)) != 0 ||
            gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_X | ISA_SUB, rc, ra, 0, 0)) != 0)
            return -1;
        c->busy &= (uint16_t)~(1u << ra);
        if (els != 0 && ((kslot = gen_slot(g, c, n)) == 0 ||
                         gen_emit(g, c, GEN_INSN(ISA_STX | ISA_MEM | ISA_DW, GEN_FP, rc, kslot, 0)) != 0))
            return -1;
    } else if (gen_mov_k(g, c, rc, (int64_t)trips) != 0) {
        return -1;
    }
    /* r0 to r5 are the VM's across it. A loop is a statement, and a statement
       inside an expression is in an else that leaves, so what the code around
       holds there is not read after it: nothing waits */
    if (rc != 1 && gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_X | ISA_MOV, 1, rc, 0, 0)) != 0)
        return -1;
    c->busy &= (uint16_t)~(1u << rc);

    if ((o = lang_new(g->ar, sizeof(*o))) == 0 || (site = lang_new(g->ar, sizeof(*site))) == 0)
        return lang_fail(g->e, n->line, n->col, "the chunk is past the compile arena", 0, 0);
    o->at = n;
    o->share = c;
    o->all = g->ools;
    g->ools = o;
    site->from = self;
    site->pc = c->n;
    site->to = o;
    site->next = c->prog->sites;
    c->prog->sites = site;
    if (gen_emit(g, c, GEN_INSN(ISA_JMP | ISA_CALL, 0, ISA_MOTH_REPEAT, (int32_t)trips, 0)) != 0)
        return -1;

    /* the body, in code of its own: r6 to r9 are the caller's at each call */
    if ((nxt = gen_label_new(g)) == 0 || (bl = gen_label_new(g)) == 0 || (rl = gen_label_new(g)) == 0 ||
        (out = gen_label_new(g)) == 0)
        return -1;
    insns = c->insns;           /* the code around, until the body is done */
    ninsns = c->n;
    cap = c->cap;
    c->insns = 0;
    c->n = 0;
    c->cap = 0;
    c->self = o;
    c->busy = busy & 0x3c0u;
    c->exit = rl;
    c->brk = bl;
    c->cont = nxt;
    if (n->kind == N_FOR) {
        if ((r = gen_reg(g, c, n)) < 0 ||
            (r != 1 && gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_X | ISA_MOV, r, 1, 0, 0)) != 0))
            goto fail;
        if (konst && gen_fits32(from)) {
            if (from != 0 && gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_K | ISA_ADD, r, 0, 0, (int32_t)from)) != 0)
                goto fail;
        } else if ((ra = gen_reg(g, c, n)) < 0 ||
                   (konst ? gen_mov_k(g, c, ra, from)
                          : gen_emit(g, c, GEN_INSN(ISA_LDX | ISA_MEM | ISA_DW, ra, GEN_FP, ivar, 0))) != 0 ||
                   gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_X | ISA_ADD, r, ra, 0, 0)) != 0) {
            goto fail;
        } else {
            c->busy &= (uint16_t)~(1u << ra);
        }
        if (gen_emit(g, c, GEN_INSN(ISA_STX | ISA_MEM | ISA_DW, GEN_FP, r, islot, 0)) != 0)
            goto fail;
        c->busy &= (uint16_t)~(1u << r);
        var->konst = 0;
        var->slot = islot;
        var->next = scope;
        c->locals = var;
    } else if (gen_branch(g, c, n->a, 0, bl) != 0) {       /* false: it ends */
        goto fail;
    }
    if (gen_block(g, c, n->b) != 0)
        goto fail;
    c->locals = scope;
    gen_place(c, nxt);
    if (gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_K | ISA_MOV, 0, 0, 0, 0)) != 0 ||
        gen_emit(g, c, GEN_INSN(ISA_JMP | ISA_EXIT, 0, 0, 0, 0)) != 0)
        goto fail;
    if (bl->head >= 0) {
        gen_place(c, bl);
        if (gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_K | ISA_MOV, 0, 0, 0, 1)) != 0 ||
            gen_emit(g, c, GEN_INSN(ISA_JMP | ISA_EXIT, 0, 0, 0, 0)) != 0)
            goto fail;
    }
    returned = rl->head >= 0;
    if (returned) {
        gen_place(c, rl);
        if (gen_emit(g, c, GEN_INSN(ISA_STX | ISA_MEM | ISA_DW, GEN_FP, 0, rslot, 0)) != 0 ||
            gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_K | ISA_MOV, 0, 0, 0, 2)) != 0 ||
            gen_emit(g, c, GEN_INSN(ISA_JMP | ISA_EXIT, 0, 0, 0, 0)) != 0)
            goto fail;
    }
    o->code.insns = c->insns;
    o->code.n = c->n;
    o->code.cap = c->cap;
    o->next = c->prog->ools;
    c->prog->ools = o;
    c->insns = insns;
    c->n = ninsns;
    c->cap = cap;
    c->self = self;
    c->busy = busy;
    c->exit = exit;
    c->brk = brk;
    c->cont = cont;

    /* after it: r0 says how it ended */
    if (returned &&
        (gen_emit(g, c, GEN_INSN(ISA_JMP | ISA_K | ISA_JNE, 0, 0, 2, 2)) != 0 ||
         gen_emit(g, c, GEN_INSN(ISA_LDX | ISA_MEM | ISA_DW, 0, GEN_FP, rslot, 0)) != 0 ||
         gen_jump(g, c, ISA_JMP | ISA_JA, -1, -1, 0, c->exit) != 0))
        return -1;
    if (els != 0) {
        if (n->kind == N_FOR && !test && !cut) {
            if (gen_jump(g, c, ISA_JMP | ISA_JA, -1, -1, 0, out) != 0)   /* the range ends first */
                return -1;
        } else if (gen_jump(g, c, ISA_JMP | ISA_K | ISA_JNE, 0, -1, 0, out) != 0) {
            return -1;
        } else if (span) {
            if (gen_emit(g, c, GEN_INSN(ISA_LDX | ISA_MEM | ISA_DW, 0, GEN_FP, kslot, 0)) != 0 ||
                gen_jump(g, c, ISA_JMP | ISA_K | ISA_JLT, 0, -1, (int32_t)trips, out) != 0)
                return -1;
        }
        if (gen_block(g, c, els) != 0)
            return -1;
    }
    gen_place(c, out);
    return 0;

fail:
    /* the body's code is the arena's to keep, and the chunk's to free */
    o->code.insns = c->insns;
    c->insns = insns;
    c->n = ninsns;
    c->cap = cap;
    c->self = self;
    c->locals = scope;
    c->busy = busy;
    c->exit = exit;
    c->brk = brk;
    c->cont = cont;
    return -1;
}

__attribute__((noinline)) static int gen_loop(gen_comp *g, gen_code *c, const lang_node *n)
{
    const lang_node *body = n->b, *els = n->c;
    gen_local *scope = c->locals, var;
    gen_label *out, *nxt, *brk = c->brk, *cont = c->cont;
    uint32_t frame = c->frame, start = c->n, per = 0;
    uint64_t trips = n->ival, i;
    int ivar = 0, ilim = 0, konst = 0, test = 1, cut = 1, r;
    gen_val a, b;

    __builtin_memset(&var, 0, sizeof(var));
    if (n->kind == N_FOR) {
        const lang_node *from = n->a, *to = n->a->next;

        if (gen_local_find(c, n->name, n->nlen) != 0)
            return gen_fail(g, n, "a let by this name is already in scope");
        if (gen_expr(g, c, from, &a) != 0 || gen_expr(g, c, to, &b) != 0)
            return -1;
        if (!gen_is_int(a.type) || !gen_is_int(b.type))
            return gen_fail_plain(g, n, "a range runs between two integers");
        var.name = n->name;
        var.nlen = n->nlen;
        var.type = gen_arith_type(a.type, b.type);
        var.fixed = 1;
        konst = a.is_const;
        if (a.is_const && b.is_const) {
            int64_t span = b.k - a.k;

            test = 0;
            if (span < 0)
                span = 0;
            cut = (uint64_t)span > trips;       /* the bound, not the range, ended it */
            if ((uint64_t)span < trips)
                trips = (uint64_t)span;
            gen_free(c, &a);
            gen_free(c, &b);
        } else {
            if ((ilim = gen_slot(g, c, n)) == 0 || gen_inreg(g, c, &b, n) != 0 ||
                gen_emit(g, c, GEN_INSN(ISA_STX | ISA_MEM | ISA_DW, GEN_FP, b.reg, ilim, 0)) != 0)
                return -1;
            gen_free(c, &b);
            if (konst) {
                gen_free(c, &a);
            } else if ((ivar = gen_slot(g, c, n)) == 0 || gen_inreg(g, c, &a, n) != 0 ||
                       gen_emit(g, c, GEN_INSN(ISA_STX | ISA_MEM | ISA_DW, GEN_FP, a.reg, ivar, 0)) != 0) {
                return -1;
            } else {
                gen_free(c, &a);
                var.slot = ivar;
            }
        }
    }
    /* past a few copies, the VM repeats it. Weighed as gen_count weighs it
       for the loops around it, so what they counted is what it is: no more
       copies than gen_trips, each no more than its body counted */
    if (trips != 0 && gen_trips(n) * gen_loop_body(n, g->unroll) > g->unroll) {
        r = gen_loop_rolled(g, c, n, &var, konst ? a.k : 0, konst, test, cut, trips, ilim, ivar);
        c->frame = frame;
        return r;
    }
    if ((out = gen_label_new(g)) == 0 || (nxt = gen_label_new(g)) == 0)
        return -1;
    /* a range of no copies has its body compiled and checked all the same,
       once, where no run reaches, as its else is: what it says is refused
       here as it is where the VM repeats it */
    if (trips == 0) {
        if (gen_jump(g, c, ISA_JMP | ISA_JA, -1, -1, 0, out) != 0)
            return -1;
        trips = 1;
    }

    for (i = 0; i < trips; i++) {
        if (n->kind == N_WHILE) {
            if (gen_branch(g, c, n->a, 0, out) != 0)       /* false: out of the loop */
                return -1;
        } else if (test && konst) {
            /* this copy's name is a constant: the limit needs a register, and
               the name one too where an instruction's 32 bits do not hold it */
            int64_t at = (int64_t)((uint64_t)a.k + i);
            uint8_t le = var.type == MOTH_T_S64 ? ISA_JSLE : ISA_JLE;
            int rk = -1;

            if ((r = gen_reg(g, c, n)) < 0 ||
                gen_emit(g, c, GEN_INSN(ISA_LDX | ISA_MEM | ISA_DW, r, GEN_FP, ilim, 0)) != 0)
                return -1;
            if (gen_fits32(at)) {
                if (gen_jump(g, c, ISA_JMP | ISA_K | le, r, -1, (int32_t)at, out) != 0)
                    return -1;
            } else if ((rk = gen_reg(g, c, n)) < 0 || gen_mov_k(g, c, rk, at) != 0 ||
                       gen_jump(g, c, ISA_JMP | ISA_X | le, r, rk, 0, out) != 0) {
                return -1;
            }
            c->busy &= (uint16_t)~(1u << r);
            if (rk >= 0)
                c->busy &= (uint16_t)~(1u << rk);
        } else if (test) {
            int rl;

            if ((r = gen_reg(g, c, n)) < 0 || (rl = gen_reg(g, c, n)) < 0 ||
                gen_emit(g, c, GEN_INSN(ISA_LDX | ISA_MEM | ISA_DW, r, GEN_FP, ivar, 0)) != 0 ||
                gen_emit(g, c, GEN_INSN(ISA_LDX | ISA_MEM | ISA_DW, rl, GEN_FP, ilim, 0)) != 0 ||
                gen_jump(g, c, ISA_JMP | ISA_X |
                         (var.type == MOTH_T_S64 ? ISA_JSGE : ISA_JGE), r, rl, 0, out) != 0)
                return -1;
            c->busy &= (uint16_t)~((1u << r) | (1u << rl));
        }
        if (n->kind == N_FOR) {
            var.konst = (uint8_t)konst;
            var.k = konst ? (int64_t)((uint64_t)a.k + i) : 0;
            var.next = scope;
            c->locals = &var;
        }
        c->brk = out;
        c->cont = nxt;
        if (gen_block(g, c, body) != 0)
            return -1;
        c->locals = scope;
        gen_place(c, nxt);
        if (n->kind == N_FOR && !konst) {
            if ((r = gen_reg(g, c, n)) < 0 ||
                gen_emit(g, c, GEN_INSN(ISA_LDX | ISA_MEM | ISA_DW, r, GEN_FP, ivar, 0)) != 0 ||
                gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_K | ISA_ADD, r, 0, 0, 1)) != 0 ||
                gen_emit(g, c, GEN_INSN(ISA_STX | ISA_MEM | ISA_DW, GEN_FP, r, ivar, 0)) != 0)
                return -1;
            c->busy &= (uint16_t)~(1u << r);
        }
        /* what one copy costs, and so what the rest of them would */
        if (i == 0) {
            per = c->n - start;
            if (per != 0 && (uint64_t)start + (uint64_t)per * trips > g->max_insns)
                return lang_fail(g->e, n->line, n->col,
                                 "a loop that unrolls past the instructions a program may have: "
                                 "lower its max", 0, 0);
        }
    }
    c->brk = brk;
    c->cont = cont;
    /* falling past the last copy is the bound reached; a range that ended
       inside it steps over the else, which is still compiled and checked */
    if (els != 0) {
        if (!cut && gen_jump(g, c, ISA_JMP | ISA_JA, -1, -1, 0, out) != 0)
            return -1;
        if (gen_block(g, c, els) != 0)
            return -1;
    }
    gen_place(c, out);
    c->frame = frame;
    return 0;
}

static int gen_stmt(gen_comp *g, gen_code *c, const lang_node *n)
{
    gen_val v;

    if (lang_too_deep(g->floor))
        return gen_fail_plain(g, n, "a statement " LANG_TOO_DEEP);
    g->line = n->line;
    switch (n->kind) {
    case N_LET:
        return gen_let(g, c, n);
    case N_GLOBAL:
        if (c->in_fn)
            return gen_fail(g, n, "a global is declared at top level");
        return gen_global_decl(g, c, n);
    case N_PERCPU:
        if (c->in_fn)
            return gen_fail(g, n, "a percpu value is declared at top level");
        return gen_percpu_decl(g, n);
    case N_FN:
        if (c->in_fn)
            return gen_fail(g, n, "a function with a name is declared at top level");
        return gen_fn_decl(g, n);
    case N_ASSIGN:
        return gen_assign(g, c, n);
    case N_IF: {
        gen_label *els = gen_label_new(g), *end;

        if (els == 0 || gen_branch(g, c, n->a, 0, els) != 0 || gen_block(g, c, n->b) != 0)
            return -1;
        if (n->c == 0) {
            gen_place(c, els);
            return 0;
        }
        if ((end = gen_label_new(g)) == 0 || gen_jump(g, c, ISA_JMP | ISA_JA, -1, -1, 0, end) != 0)
            return -1;
        gen_place(c, els);
        if ((n->c->kind == N_IF ? gen_stmt(g, c, n->c) : gen_block(g, c, n->c)) != 0)
            return -1;
        gen_place(c, end);
        return 0;
    }
    case N_RETURN:
        return gen_return(g, c, n);
    case N_FOR: case N_WHILE:
        return gen_loop(g, c, n);
    case N_BREAK: case N_CONTINUE: {
        gen_label *l = n->kind == N_BREAK ? c->brk : c->cont;

        if (l == 0)
            return gen_fail_plain(g, n, n->kind == N_BREAK ? "break is inside a loop"
                                                           : "continue is inside a loop");
        return gen_jump(g, c, ISA_JMP | ISA_JA, -1, -1, 0, l);
    }
    case N_EXPR:
        if (n->a->kind != N_CALL)
            return gen_fail_start(g, n->a, "a value nothing uses");
        if (gen_call(g, c, n->a, &v) != 0)
            return -1;
        gen_free(c, &v);
        return 0;
    default:
        return gen_fail_plain(g, n, "not a statement");
    }
}

static int gen_block(gen_comp *g, gen_code *c, const lang_node *b)
{
    gen_local *scope = c->locals;
    uint32_t frame = c->frame;
    const lang_node *s;

    for (s = b->a; s != 0; s = s->next)
        if (gen_stmt(g, c, s) != 0)
            return -1;
    /* What this block took is the next one's to take again: its names are
       out of scope, so nothing can reach the bytes. Two arms of an `if`
       cost the larger, not both, and a chunk of blocks one after another
       costs its largest. */
    c->locals = scope;
    c->frame = frame;
    return 0;
}

/* ---- programs ------------------------------------------------------------- */

/* A function body: `=> e` answers e, a block runs. Either way a fall off the
   end answers 0. */
static int gen_body(gen_comp *g, gen_code *c, const lang_node *body, int arrow)
{
    if (arrow) {
        lang_node ret;

        __builtin_memset(&ret, 0, sizeof(ret));
        ret.kind = N_RETURN;
        ret.line = body->line;
        ret.col = body->col;
        ret.a = (lang_node *)body;
        if (gen_return(g, c, &ret) != 0)
            return -1;
    } else if (gen_block(g, c, body) != 0) {
        return -1;
    }
    if (gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_K | ISA_MOV, 0, 0, 0, 0)) != 0)
        return -1;
    gen_place(c, c->exit);
    return gen_emit(g, c, GEN_INSN(ISA_JMP | ISA_EXIT, 0, 0, 0, 0));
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

/* A loop's body runs in the frame of the code it is in, all of it. */
static uint32_t gen_ool_frame(const gen_ool *o)
{
    return gen_frame_of(o->share != 0 ? o->share : &o->code);
}

/* What a call from code at `base` with `frame` gives the code it enters. */
static void gen_enter(gen_ool *to, uint32_t base, uint32_t frame, uint32_t depth)
{
    uint32_t b = to->share != 0 ? base : base + frame;

    if (to->base < b)
        to->base = b;
    if (to->depth < depth + 1)
        to->depth = depth + 1;
}

static int gen_link(gen_comp *g, gen_code *prog)
{
    gen_ool **order, *o;
    gen_site *s;
    uint32_t n = 0, at, i, j;

    for (o = prog->ools; o != 0; o = o->next)
        n++;
    if (n == 0)
        return 0;
    if ((order = lang_new(g->ar, n * sizeof(*order))) == 0)
        return lang_fail(g->e, g->line, 0, "the chunk is past the compile arena", 0, 0);
    at = n;
    gen_order(prog, 0, order, &at);

    for (s = prog->sites; s != 0; s = s->next)
        if (s->from == 0)
            gen_enter(s->to, 0, gen_frame_of(prog), 0);
    for (i = at; i < n; i++) {
        o = order[i];
        if (o->depth > MOTH_MAX_CALLS)
            return gen_fail(g, o->at, "functions and loops the VM runs, inside one another, past 8 deep");
        if (o->base + gen_ool_frame(o) > MOTH_STACK)
            return gen_fail(g, o->at, "functions called inside one another past the 512-byte stack");
        for (s = prog->sites; s != 0; s = s->next)
            if (s->from == o)
                gen_enter(s->to, o->base, gen_ool_frame(o), o->depth);
        o->start = prog->n;
        for (j = 0; j < o->code.n; j++)
            if (gen_emit(g, prog, o->code.insns[j]) != 0)
                return -1;
        g->a->free(g->a->ud, o->code.insns);
        o->code.insns = 0;
    }
    for (s = prog->sites; s != 0; s = s->next) {
        uint32_t pc = (s->from != 0 ? s->from->start : 0) + s->pc;

        prog->insns[pc].imm = (int32_t)s->to->start - (int32_t)(pc + 1);
    }
    return 0;
}

/* A function literal a host function takes: a program of its own, whose
   index the host gets. Its one parameter, if the host gives it a context, is
   r1, kept in r6. */
__attribute__((noinline)) static int gen_compile_fn(gen_comp *g, gen_code *outer, const moth_ctx_type *ctx,
                                                    const lang_node *lit, uint32_t *idx)
{
    gen_code c;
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
    if (ctx != 0) {
        c.cname = lit->a->name;
        c.cnlen = lit->a->nlen;
        if (ctx->size > g->ctx_size)
            g->ctx_size = ctx->size;
        if (gen_emit(g, &c, GEN_INSN(ISA_ALU64 | ISA_X | ISA_MOV, GEN_CTX, 1, 0, 0)) != 0)
            goto fail;
    }
    if (gen_body(g, &c, lit->b, lit->arrow) != 0 || gen_link(g, &c) != 0)
        goto fail;
    *idx = g->nprogs;
    g->progs[g->nprogs++] = c;
    return 0;
fail:
    if (c.insns != 0)
        g->a->free(g->a->ud, c.insns);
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
        const moth_libfn *fn = only->a->kind == N_CALL ? gen_libfn_find(g, only->a->a) : 0;

        if (fn == 0 || fn->result != MOTH_T_VOID) {
            if (gen_body(g, &c, only->a, 1) != 0 || gen_link(g, &c) != 0)
                goto fail;
            g->progs[0] = c;
            return 0;
        }
    }
    if (gen_body(g, &c, chunk, 0) != 0 || gen_link(g, &c) != 0)
        goto fail;
    g->progs[0] = c;
    return 0;
fail:
    if (c.insns != 0)
        g->a->free(g->a->ud, c.insns);
    return -1;
}
