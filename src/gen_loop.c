/* SPDX-License-Identifier: GPL-2.0-only */
/* The code generator's loops, unrolled or repeated by the VM. gen_int.h says
   how its files divide. */
#include "gen_int.h"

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

/* `for x in a`: a walk over the array `a`, whose count bounds it. */
static int gen_is_walk(const lang_node *n)
{
    return n->kind == N_FOR && n->a->next == 0;
}

/* The lists of statements a weighing is inside, innermost first: each from
   `first` up to `at`, the statement it is weighing, so the lets before it.
   The last, whose `up` is 0, is a gen_weigh's, of no list. */
typedef struct gen_seen {
    const lang_node *first, *at;
    const struct gen_seen *up;
} gen_seen;

/* What a weighing is of: the code the loop it began at compiles in, whose
   names in scope are those before that loop. */
typedef struct gen_weigh {
    gen_seen seen;
    gen_comp *g;
    gen_code *c;
    const lang_node *loop;      /* and that loop: its name is in scope inside it */
} gen_weigh;

static const gen_weigh *gen_weigh_of(const gen_seen *s)
{
    while (s->up != 0)
        s = s->up;
    return (const gen_weigh *)s;
}

/* Whether `s`, a statement of kind `kind`, declares `name`. */
static int gen_weigh_names(const lang_node *s, lang_kind kind, const lang_node *name)
{
    return s->kind == kind && s->nlen == name->nlen && lang_same(s->name, name->name, name->nlen);
}

/* Whether `n`, in the range of loop `at` or the count of let `at`, is an
   integer before the loops around it are compiled: one written as such, or a
   constant's name, which no let before `at` and no loop around it has taken;
   into *k. */
static int gen_weigh_int(const lang_node *n, const lang_node *at, const gen_seen *up, int64_t *k)
{
    const gen_weigh *w = gen_weigh_of(up);
    int inside = up->up != 0;       /* the loop the weighing began at, and is not it */
    const lang_node *s;
    gen_meaning m;

    if (n->kind == N_INT) {
        *k = (int64_t)n->ival;
        return 1;
    }
    if (n->kind != N_NAME || (inside && gen_weigh_names(w->loop, N_FOR, n)))
        return 0;
    for (; up->up != 0; up = up->up, at = 0) {
        if (at == 0 && gen_weigh_names(at = up->at, N_FOR, n))
            return 0;
        for (s = up->first; s != at; s = s->next)
            if (gen_weigh_names(s, N_LET, n))
                return 0;
    }
    if (gen_name_of(w->g, w->c, n, &m) != GEN_NAME_CONST || !gen_is_int(m.type))
        return 0;
    *k = m.k;
    return 1;
}

/* The count of `n`, a loop's max or a let's N, as gen_count_of will find it;
   what it will refuse weighs as 1. */
static uint64_t gen_weigh_max(const lang_node *n, const gen_seen *up)
{
    int64_t k;

    if (n->op != T_NAME)
        return n->ival;
    return gen_weigh_int(n->count, n, up, &k) && k > 0 && k <= LANG_MAX_TRIPS ? (uint64_t)k : 1;
}

/* The count of the array `a` a walk names, as the names in scope say: a
   let's, an array of the state's, or a field of the context's that takes an
   index; or a list's; 0 for any other. */
static uint32_t gen_walk_count(gen_comp *g, gen_code *c, const lang_node *a)
{
    gen_meaning m;
    uint32_t i, k = 0;

    if (a->kind == N_LIST)
        return (uint32_t)a->ival;
    if (a->kind == N_NAME) {
        switch (gen_name_of(g, c, a, &m)) {
        case GEN_NAME_LOCAL:
            return gen_array_width(m.l->type) != 0 ? m.l->count : 0;
        case GEN_NAME_SYM:
            return m.sym->count;
        default:
            return 0;
        }
    }
    if (a->kind == N_DOT && a->a->kind == N_NAME && gen_name_of(g, c, a->a, 0) == GEN_NAME_CTX)
        for (i = 0; i < c->ctx->nfields; i++)
            if (lang_eq(a->name, a->nlen, c->ctx->fields[i].name))
                k = c->ctx->fields[i].count;   /* the last of a name, as gen_ctx_field takes */
    return k;
}

/* The count of a walk's array as it will compile: a let declared before it
   in the lists a weighing is inside, the last of its name, which is not yet
   in scope; else what the names in scope say. */
static uint32_t gen_walk_trips(const lang_node *a, const gen_seen *up)
{
    const gen_weigh *w = gen_weigh_of(up);
    const lang_node *s, *let;

    if (a->kind == N_NAME)
        for (; up->up != 0; up = up->up) {
            for (let = 0, s = up->first; s != up->at; s = s->next)
                if (s->kind == N_LET && s->nlen == a->nlen && lang_same(s->name, a->name, a->nlen))
                    let = s;
            if (let != 0)
                return gen_array_width(let->type) != 0 ? (uint32_t)gen_weigh_max(let, up) : 0;
        }
    return gen_walk_count(w->g, w->c, a);
}

/* The copies a loop is weighed by before it is compiled: its max, or the
   span of a range of two integers, or constants by name, when that is fewer.
   A bound that is a constant only once compiled, a sum, does not lower it:
   then a loop around this one, weighing it before it is compiled, sees what
   it will be. A walk's is its array's count. */
static uint64_t gen_trips(const lang_node *n, const gen_seen *up)
{
    uint64_t trips;
    int64_t from, to;

    if (gen_is_walk(n))
        return gen_walk_trips(n->a, up);
    trips = gen_weigh_max(n, up);
    if (n->kind == N_FOR && gen_weigh_int(n->a, n, up, &from) && gen_weigh_int(n->a->next, n, up, &to)) {
        int64_t span = (int64_t)((uint64_t)to - (uint64_t)from);

        if (span < 0)
            span = 0;
        if ((uint64_t)span < trips)
            trips = (uint64_t)span;
    }
    return trips;
}

static uint64_t gen_count(const lang_node *n, const gen_seen *up);

/* What one copy of a loop's body weighs: a while's test is in each, and a
   walk's read of its element, a[i]. */
static uint64_t gen_loop_body(const lang_node *n, const gen_seen *up)
{
    return gen_count(n->b, up) + (n->kind == N_WHILE ? gen_count(n->a, up) : 0) + (gen_is_walk(n) ? 2 : 0);
}

/* Whether the VM repeats loop `n`, whose body weighs `per` a copy, past the
   compile's unroll nodes as copies, rather than it unrolling; and into
   `*weight` what the loop weighs as it compiles: its body once where it is
   repeated, once where a range has no copies, which is compiled where no run
   reaches, and else once for each copy. gen_count and gen_loop both ask
   here, so what the loops around one counted is what it is. */
static int gen_loop_rolls(const lang_node *n, uint64_t per, uint64_t *weight, const gen_seen *up)
{
    uint64_t all = gen_trips(n, up) * per;
    int rolls = all > gen_weigh_of(up)->g->unroll;

    *weight = all == 0 || rolls ? per : all;
    return rolls;
}

/* The nodes of a chain that ends at `n`, an operator and its operands. */
__attribute__((__noinline__)) static uint64_t gen_count_chain(const lang_node *n, const gen_seen *up)
{
    const lang_node *d;
    uint64_t k = 0;

    for (; (d = lang_link(n)) != 0; n = d)
        k += 1 + gen_count(n->b, up);
    return k + 1 + gen_count(n->a, up) + gen_count(n->b, up);
}

/* The nodes of `n` and what follows it, to a cap, each as it compiles: a
   loop as gen_loop_rolls weighs it, so the loops around it weigh it as they
   will hold it. */
static uint64_t gen_count(const lang_node *n, const gen_seen *up)
{
    gen_seen here;
    uint64_t k = 0, body;

    here.first = n;
    here.up = up;
    for (; n != 0 && k < GEN_COUNT_CAP; n = n->next) {
        here.at = n;
        if (n->kind == N_FOR || n->kind == N_WHILE) {
            gen_loop_rolls(n, gen_loop_body(n, &here), &body, &here);
            k += 1 + gen_count(n->a, &here) + body + gen_count(n->c, &here);
        } else if (lang_link(n) != 0) {
            k += gen_count_chain(n, &here);
        } else {
            k += 1 + gen_count(n->a, &here) + gen_count(n->b, &here) + gen_count(n->c, &here);
        }
    }
    return k < GEN_COUNT_CAP ? k : GEN_COUNT_CAP;
}

/* A loop's range, worked out before it is compiled either way. A while has
   no name and is tested before each copy; a for's name is a constant in
   each copy where its start is one, and otherwise lives in a slot. */
typedef struct gen_range {
    gen_local var;              /* a for's name; a walk's index, which no name reaches */
    int64_t from;               /* its start, where that is a constant */
    uint64_t trips;             /* the copies at most: max, or a constant range's span if fewer */
    int ilim;                   /* the slot of the end, unless both ends are constants: a copy
                                   is then tested against it, as a while's is against its test */
    int ivar;                   /* the slot of the name, where its start is a value */
    uint32_t start;             /* where the loop's code begins, its range's included */
    uint8_t konst;              /* the start is a constant */
    uint8_t cut;                /* the bound and not the range ends it, so its else may run */
    uint8_t rolls;              /* the VM repeats it */
    struct gen_walk *walk;      /* a walk's element, or 0 */
} gen_range;

/* A walk's element: `x`, the name its body reads it by, and `read`, a[i] of
   the walk's index, which each pass reads into x's slot as it starts. A
   list's values are worked out before its first pass, into `k` where a copy
   of an unrolled walk knows one, and else into `arr`, an array no name
   reaches, where `ran` says so. */
typedef struct gen_walk {
    gen_local x, arr;
    lang_node idx, read, name;
    int64_t *k;
    uint8_t *ran;
} gen_walk;

/* The names of a walk's index and a list's array: none a chunk can write. */
static const char gen_walk_index[] = "for x in";
static const char gen_walk_list[] = "for x in [";

/* A list's values, each worked out in turn before the walk's first pass,
   their type x's, an s64 when every one is one and else a u64: a constant
   kept for a copy to know, and any other, or every one where the VM repeats
   the walk, stored into the list's array, 8 bytes each. */
__attribute__((__noinline__)) static int gen_walk_values(gen_comp *g, gen_code *c, const lang_node *list,
                                                     gen_walk *w, int rolls)
{
    uint32_t n = (uint32_t)list->ival, size = n * 8u, i;
    const lang_node *e;
    gen_val v;

    if ((w->k = gen_new(g, list, n * (uint32_t)(sizeof(*w->k) + 1))) == 0)
        return -1;
    w->ran = (uint8_t *)(w->k + n);
    w->x.type = MOTH_V_S64;
    for (i = 0, e = list->a; e != 0; i++, e = e->next) {
        if (gen_expr(g, c, e, &v) != 0)
            return -1;
        if (!gen_is_int(v.type))
            return gen_fail_start(g, e, "a list walked holds integers");
        if (v.type == MOTH_V_U64)
            w->x.type = MOTH_V_U64;
        w->k[i] = v.k;
        w->ran[i] = rolls || !gen_konst(&v);
        if (!w->ran[i])
            continue;
        if (w->arr.slot == 0 && (w->arr.slot = gen_held(c, size)) == 0)
            return gen_fail_plain(g, list, "a program's values past its 512-byte stack");
        if (gen_konst(&v) && gen_fits32(v.k)) {
            if (gen_emit(g, c, GEN_INSN(ISA_ST | ISA_MEM | ISA_DW, GEN_FP, 0, w->arr.slot + (int)i * 8,
                                        (int32_t)v.k)) != 0)
                return -1;
            continue;
        }
        if (gen_inreg(g, c, &v, e) != 0 ||
            gen_emit(g, c, GEN_INSN(ISA_STX | ISA_MEM | ISA_DW, GEN_FP, v.reg, w->arr.slot + (int)i * 8, 0)) != 0)
            return -1;
        gen_free(c, &v);
    }
    w->arr.name = w->name.name = gen_walk_list;
    w->arr.nlen = w->name.nlen = sizeof(gen_walk_list) - 1;
    w->arr.type = MOTH_P_U8_ARRAY;
    w->arr.count = n;
    w->arr.elem = 8;
    w->arr.esign = w->x.type == MOTH_V_S64;
    w->name.kind = N_NAME;
    w->name.line = list->line;
    w->name.col = list->col;
    return 0;
}

/* A walk's range: from 0 to its array's count, its index the loop's name,
   which the VM repeats from 0 and so is never past the count, and the
   element read into x's slot, which every copy shares. */
__attribute__((__noinline__)) static int gen_walk_range(gen_comp *g, gen_code *c, const lang_node *n,
                                                    gen_range *rg, int rolls)
{
    const lang_node *a = n->a;
    gen_meaning m;
    gen_walk *w;
    uint32_t count;

    if ((count = gen_walk_count(g, c, a)) == 0) {
        if (a->kind == N_NAME && gen_name_of(g, c, a, &m) == GEN_NAME_OUTER && gen_array_width(m.l->type) != 0)
            return gen_fail(g, a, GEN_CAP_ARRAY);
        return gen_fail_start(g, a, "for x in walks an array: a let a: w[N], an array of the state, "
                                    "a field of the context that takes an index, or a list, [a, b]");
    }
    if ((w = gen_new(g, n, sizeof(*w))) == 0)
        return -1;
    rg->trips = count;
    rg->konst = 1;
    rg->cut = 0;                /* its count ends it, never its bound: an else is stepped over */
    rg->var.name = gen_walk_index;
    rg->var.nlen = sizeof(gen_walk_index) - 1;
    rg->var.type = MOTH_V_U64;
    rg->var.fixed = 1;
    w->idx.kind = N_NAME;
    w->idx.name = gen_walk_index;
    w->idx.nlen = rg->var.nlen;
    w->read.kind = a->kind == N_DOT ? N_CALL : N_INDEX;     /* c.f(i), or a[i] */
    w->read.a = a->kind == N_LIST ? &w->name : (lang_node *)a;
    w->read.b = &w->idx;
    w->idx.line = w->read.line = a->line;
    w->idx.col = w->read.col = a->col;
    w->x.name = n->name;
    w->x.nlen = n->nlen;
    w->x.fixed = 1;
    if (a->kind == N_LIST && gen_walk_values(g, c, a, w, rolls) != 0)
        return -1;
    /* x has a slot of its own, but in a copy of an unrolled list's walk */
    if ((a->kind != N_LIST || rolls) && (w->x.slot = gen_slot(g, c, n)) == 0)
        return -1;
    rg->walk = w;
    return 0;
}

/* A walk's element at the start of a pass, read into x's slot: the scope
   holds the index for this pass, `i`, and then x. In a copy of an unrolled
   list's walk, x is the copy's value: a constant it knows, or where its
   value was stored. */
static int gen_walk_elem(gen_comp *g, gen_code *c, gen_walk *w, const gen_local *i)
{
    gen_val v;

    if (w->k != 0 && i->konst) {
        w->x.konst = !w->ran[i->k];
        w->x.k = w->k[i->k];
        w->x.slot = w->ran[i->k] ? w->arr.slot + (int)i->k * 8 : 0;
        w->x.next = c->locals;
        c->locals = &w->x;
        return 0;
    }
    if (w->k != 0) {
        w->arr.next = c->locals;
        c->locals = &w->arr;
    }
    if (gen_expr(g, c, &w->read, &v) != 0 || gen_inreg(g, c, &v, &w->read) != 0 ||
        gen_emit(g, c, GEN_INSN(ISA_STX | ISA_MEM | ISA_DW, GEN_FP, v.reg, w->x.slot, 0)) != 0)
        return -1;
    gen_free(c, &v);
    w->x.type = v.type;
    w->x.next = c->locals;
    c->locals = &w->x;
    return 0;
}

/* A for's range into `rg`: its ends worked out, and kept in slots where
   they are values. A while's is its max and a test. */
static int gen_loop_range(gen_comp *g, gen_code *c, const lang_node *n, gen_range *rg, int rolls)
{
    const lang_node *from, *to;
    uint32_t max;
    gen_val a, b;

    __builtin_memset(rg, 0, sizeof(*rg));
    rg->rolls = (uint8_t)rolls;
    rg->start = c->n;
    rg->cut = 1;
    if (!gen_is_walk(n)) {
        if (gen_count_of(g, c, n, &max) != 0)
            return -1;
        rg->trips = max;
    }
    if (n->kind != N_FOR)
        return 0;
    if (gen_local_find(c, n->name, n->nlen) != 0)
        return gen_fail(g, n, "a let by this name is already in scope");
    if (gen_is_walk(n))
        return gen_walk_range(g, c, n, rg, rolls);
    from = n->a;
    to = n->a->next;
    if (gen_expr(g, c, from, &a) != 0 || gen_expr(g, c, to, &b) != 0)
        return -1;
    if (!gen_is_int(a.type) || !gen_is_int(b.type))
        return gen_fail_plain(g, n, "a range runs between two integers");
    rg->var.name = n->name;
    rg->var.nlen = n->nlen;
    rg->var.type = gen_arith_type(a.type, b.type);
    rg->var.fixed = 1;
    rg->konst = gen_konst(&a);
    rg->from = gen_konst(&a) ? a.k : 0;
    if (gen_konst(&a) && gen_konst(&b)) {
        int64_t span = b.k - a.k;

        if (span < 0)
            span = 0;
        rg->cut = (uint64_t)span > rg->trips;   /* the bound, not the range, ended it */
        if ((uint64_t)span < rg->trips)
            rg->trips = (uint64_t)span;
        gen_free(c, &a);
        gen_free(c, &b);
        return 0;
    }
    if ((rg->ilim = gen_slot(g, c, n)) == 0 || gen_inreg(g, c, &b, n) != 0 ||
        gen_emit(g, c, GEN_INSN(ISA_STX | ISA_MEM | ISA_DW, GEN_FP, b.reg, rg->ilim, 0)) != 0)
        return -1;
    gen_free(c, &b);
    if (rg->konst) {
        gen_free(c, &a);
        return 0;
    }
    if ((rg->ivar = gen_slot(g, c, n)) == 0 || gen_inreg(g, c, &a, n) != 0 ||
        gen_emit(g, c, GEN_INSN(ISA_STX | ISA_MEM | ISA_DW, GEN_FP, a.reg, rg->ivar, 0)) != 0)
        return -1;
    gen_free(c, &a);
    rg->var.slot = rg->ivar;
    return 0;
}

/* The start of a range into register `r`. */
static int gen_range_start(gen_comp *g, gen_code *c, const gen_range *rg, int r)
{
    if (rg->konst)
        return gen_mov_k(g, c, r, rg->from);
    return gen_emit(g, c, GEN_INSN(ISA_LDX | ISA_MEM | ISA_DW, r, GEN_FP, rg->ivar, 0));
}

/* The passes a loop the VM runs makes, into a register it answers, or -1: a
   range's span where an end is a value, kept in a slot `*kslot` too for its
   else, or else its max. The LOOP holds it to the max either way. */
__attribute__((__noinline__)) static int gen_rolled_count(gen_comp *g, gen_code *c, const lang_node *n,
                                                      const gen_range *rg, int *kslot)
{
    int rc, ra;

    if ((rc = gen_reg(g, c, n)) < 0)
        return -1;
    if (rg->ilim != 0) {
        if ((ra = gen_reg(g, c, n)) < 0 ||
            gen_emit(g, c, GEN_INSN(ISA_LDX | ISA_MEM | ISA_DW, rc, GEN_FP, rg->ilim, 0)) != 0 ||
            gen_range_start(g, c, rg, ra) != 0 ||
            gen_emit(g, c, GEN_INSN(ISA_JMP | ISA_X | (rg->var.type == MOTH_V_S64 ? ISA_JSGT : ISA_JGT),
                                    rc, ra, 1, 0)) != 0 ||
            gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_X | ISA_MOV, rc, ra, 0, 0)) != 0 ||
            gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_X | ISA_SUB, rc, ra, 0, 0)) != 0)
            return -1;
        gen_reg_free(c, ra);
        if (n->c != 0 && ((*kslot = gen_slot(g, c, n)) == 0 ||
                          gen_emit(g, c, GEN_INSN(ISA_STX | ISA_MEM | ISA_DW, GEN_FP, rc, *kslot, 0)) != 0))
            return -1;
    } else if (gen_mov_k(g, c, rc, (int64_t)rg->trips) != 0) {
        return -1;
    }
    return rc;
}

/* A for's name at the top of its loop's pass: its start plus the pass, which
   the LOOP or the NEXT left in `rc`, into the slot `islot`, where the body
   reads it. */
static int gen_rolled_name(gen_comp *g, gen_code *c, const lang_node *n, gen_range *rg, int rc,
                           int islot)
{
    int ra;

    if (rg->konst && gen_fits32(rg->from)) {
        if (rg->from != 0 &&
            gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_K | ISA_ADD, rc, 0, 0, (int32_t)rg->from)) != 0)
            return -1;
    } else if ((ra = gen_reg(g, c, n)) < 0 || gen_range_start(g, c, rg, ra) != 0 ||
               gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_X | ISA_ADD, rc, ra, 0, 0)) != 0) {
        return -1;
    } else {
        gen_reg_free(c, ra);
    }
    if (gen_emit(g, c, GEN_INSN(ISA_STX | ISA_MEM | ISA_DW, GEN_FP, rc, islot, 0)) != 0)
        return -1;
    rg->var.konst = 0;
    rg->var.slot = islot;
    /* from a start of 0 or more, each pass's name is less than the start
       plus the passes, the most the LOOP makes */
    if (rg->konst && rg->from >= 0 && (uint64_t)rg->from + rg->trips <= UINT16_MAX)
        rg->var.below = (uint16_t)(rg->from + (int64_t)rg->trips);
    return 0;
}

/* A loop the VM runs opens here, one level more. A program's body is
   entered with nothing open, so the loop past 8 is refused here; a function
   compiled for it keeps the first loop of each level, to be refused at once
   gen_lay knows how deep it is entered. */
static int gen_loop_open(gen_comp *g, gen_code *c, const lang_node *n)
{
    gen_ool *o = c->self;

    if (++c->loops <= c->loops_max)
        return 0;
    c->loops_max = c->loops;
    if (o == 0)
        return c->loops > MOTH_MAX_CALLS ? gen_fail(g, n, GEN_TOO_DEEP) : 0;
    if (o->deep == 0 && (o->deep = gen_new(g, n, MOTH_MAX_CALLS * sizeof(*o->deep))) == 0)
        return -1;
    if (c->loops <= MOTH_MAX_CALLS)
        o->deep[c->loops - 1] = n;
    return 0;
}

/* A loop the VM runs: its body once, where it stands, between a LOOP, which
   says how many passes it makes, and a NEXT, which goes back to the body's
   top while passes remain (DESIGN.md §4b). The body is compiled as a copy of
   an unrolled loop is, so it holds no register the code around holds:
   `continue` goes to the NEXT, `break` past it and the else, and `return` to
   the exit. The pass, from 0, is in the LOOP's register at the body's top,
   which the body takes for its own once it has the name. Falling past the
   NEXT is every pass run: the else, where the bound and not the range ended
   it. */
__attribute__((__noinline__)) static int gen_loop_rolled(gen_comp *g, gen_code *c, const lang_node *n,
                                                     gen_range *rg)
{
    gen_local *scope = c->locals;
    gen_label *out, *nxt, *brk = c->brk, *cont = c->cont;
    int rc, r, islot = 0, kslot = 0;
    uint32_t head;

    if ((out = gen_label_new(g)) == 0 || (nxt = gen_label_new(g)) == 0 ||
        (n->kind == N_FOR && (islot = gen_slot(g, c, n)) == 0) ||
        (rc = gen_rolled_count(g, c, n, rg, &kslot)) < 0 || gen_loop_open(g, c, n) != 0)
        return -1;
    head = c->n;
    if (gen_emit(g, c, GEN_INSN(ISA_JMP | ISA_K | ISA_MOTH_LOOP, rc, 0, 0, (int32_t)rg->trips)) != 0)
        return -1;
    if (n->kind == N_FOR) {
        if (gen_rolled_name(g, c, n, rg, rc, islot) != 0)
            return -1;
        rg->var.next = scope;
        c->locals = &rg->var;
    }
    gen_reg_free(c, rc);
    if (rg->walk != 0 && gen_walk_elem(g, c, rg->walk, &rg->var) != 0)
        return -1;
    if (n->kind != N_FOR && gen_branch(g, c, n->a, 0, out) != 0)       /* false: it ends */
        return -1;
    c->brk = out;
    c->cont = nxt;
    if (gen_block(g, c, n->b) != 0)
        return -1;
    c->locals = scope;
    c->brk = brk;
    c->cont = cont;
    gen_place(c, nxt);
    c->insns[head].off = (int16_t)(c->n - head - 1);
    if (gen_emit(g, c, GEN_INSN(ISA_JMP | ISA_K | ISA_MOTH_NEXT, rc, 0, 0, 0)) != 0)
        return -1;
    c->loops--;
    if (n->c != 0) {
        if (!rg->cut) {
            if (gen_jump(g, c, ISA_JMP | ISA_JA, -1, -1, 0, out) != 0)   /* the range ends first */
                return -1;
        } else if (kslot != 0) {       /* the span, which may be fewer than the max */
            if ((r = gen_reg(g, c, n)) < 0 ||
                gen_emit(g, c, GEN_INSN(ISA_LDX | ISA_MEM | ISA_DW, r, GEN_FP, kslot, 0)) != 0 ||
                gen_jump(g, c, ISA_JMP | ISA_K | ISA_JLT, r, -1, (int32_t)rg->trips, out) != 0)
                return -1;
            gen_reg_free(c, r);
        }
        if (gen_block(g, c, n->c) != 0)
            return -1;
    }
    gen_place(c, out);
    return 0;
}

/* The test before copy `i` of an unrolled loop, which leaves for `out`: a
   while's condition, or a range's end against the copy's name. */
static int gen_copy_test(gen_comp *g, gen_code *c, const lang_node *n, const gen_range *rg,
                         uint64_t i, gen_label *out)
{
    int r;

    if (n->kind == N_WHILE)
        return gen_branch(g, c, n->a, 0, out);         /* false: out of the loop */
    if (rg->ilim == 0)
        return 0;
    if (rg->konst) {
        /* this copy's name is a constant: the limit needs a register, and
           the name one too where an instruction's 32 bits do not hold it */
        int64_t at = (int64_t)((uint64_t)rg->from + i);
        uint8_t le = rg->var.type == MOTH_V_S64 ? ISA_JSLE : ISA_JLE;
        int rk = -1;

        if ((r = gen_reg(g, c, n)) < 0 ||
            gen_emit(g, c, GEN_INSN(ISA_LDX | ISA_MEM | ISA_DW, r, GEN_FP, rg->ilim, 0)) != 0)
            return -1;
        if (gen_fits32(at)) {
            if (gen_jump(g, c, ISA_JMP | ISA_K | le, r, -1, (int32_t)at, out) != 0)
                return -1;
        } else if ((rk = gen_reg(g, c, n)) < 0 || gen_mov_k(g, c, rk, at) != 0 ||
                   gen_jump(g, c, ISA_JMP | ISA_X | le, r, rk, 0, out) != 0) {
            return -1;
        }
        gen_reg_free(c, r);
        if (rk >= 0)
            gen_reg_free(c, rk);
        return 0;
    } else {
        int rl;

        if ((r = gen_reg(g, c, n)) < 0 || (rl = gen_reg(g, c, n)) < 0 ||
            gen_emit(g, c, GEN_INSN(ISA_LDX | ISA_MEM | ISA_DW, r, GEN_FP, rg->ivar, 0)) != 0 ||
            gen_emit(g, c, GEN_INSN(ISA_LDX | ISA_MEM | ISA_DW, rl, GEN_FP, rg->ilim, 0)) != 0 ||
            gen_jump(g, c, ISA_JMP | ISA_X |
                     (rg->var.type == MOTH_V_S64 ? ISA_JSGE : ISA_JGE), r, rl, 0, out) != 0)
            return -1;
        gen_reg_free(c, r);
        gen_reg_free(c, rl);
        return 0;
    }
}

/* A loop as copies of its body, one after another, each behind its test. */
static int gen_loop_unrolled(gen_comp *g, gen_code *c, const lang_node *n, gen_range *rg)
{
    const lang_node *body = n->b, *els = n->c;
    gen_local *scope = c->locals;
    gen_label *out, *nxt, *brk = c->brk, *cont = c->cont;
    uint64_t trips = rg->trips, i;
    uint32_t per;
    int r;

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
        if (gen_copy_test(g, c, n, rg, i, out) != 0)
            return -1;
        if (n->kind == N_FOR) {
            rg->var.konst = (uint8_t)rg->konst;
            rg->var.k = rg->konst ? (int64_t)((uint64_t)rg->from + i) : 0;
            rg->var.next = scope;
            c->locals = &rg->var;
            if (rg->walk != 0 && gen_walk_elem(g, c, rg->walk, &rg->var) != 0)
                return -1;
        }
        c->brk = out;
        c->cont = nxt;
        if (gen_block(g, c, body) != 0)
            return -1;
        c->locals = scope;
        gen_place(c, nxt);
        if (n->kind == N_FOR && !rg->konst) {
            if ((r = gen_reg(g, c, n)) < 0 ||
                gen_emit(g, c, GEN_INSN(ISA_LDX | ISA_MEM | ISA_DW, r, GEN_FP, rg->ivar, 0)) != 0 ||
                gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_K | ISA_ADD, r, 0, 0, 1)) != 0 ||
                gen_emit(g, c, GEN_INSN(ISA_STX | ISA_MEM | ISA_DW, GEN_FP, r, rg->ivar, 0)) != 0)
                return -1;
            gen_reg_free(c, r);
        }
        /* what one copy costs, and so what the rest of them would */
        if (i == 0) {
            per = c->n - rg->start;
            if (per != 0 && (uint64_t)rg->start + (uint64_t)per * trips > g->max_insns)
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
        if (!rg->cut && gen_jump(g, c, ISA_JMP | ISA_JA, -1, -1, 0, out) != 0)
            return -1;
        if (gen_block(g, c, els) != 0)
            return -1;
    }
    gen_place(c, out);
    return 0;
}

/* Whether the VM repeats loop `n`, weighed in the code it compiles in, with
   the names before it in scope: off the compiler's recursive path, so its
   frame holds the weighing's root only while it weighs. */
__attribute__((__noinline__)) static int gen_loop_repeats(gen_comp *g, gen_code *c, const lang_node *n)
{
    gen_weigh w;
    uint64_t weight;

    w.seen.first = w.seen.at = 0;
    w.seen.up = 0;
    w.g = g;
    w.c = c;
    w.loop = n;
    return gen_loop_rolls(n, gen_loop_body(n, &w.seen), &weight, &w.seen);
}

__attribute__((__noinline__)) int gen_loop(gen_comp *g, gen_code *c, const lang_node *n)
{
    uint32_t frame = c->frame;
    gen_range rg;
    int r;

    /* past a few copies, the VM repeats it, as the names before it say, so
       weighed before its range is worked out, which a list's walk needs; a
       range of no copies, which gen_trips may not know of, is its body once
       wherever it is */
    if (gen_loop_range(g, c, n, &rg, gen_loop_repeats(g, c, n)) != 0)
        return -1;
    if (rg.trips != 0 && rg.rolls)
        r = gen_loop_rolled(g, c, n, &rg);
    else
        r = gen_loop_unrolled(g, c, n, &rg);
    c->frame = frame;
    return r;
}
