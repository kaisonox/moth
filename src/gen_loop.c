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

/* Whether the VM repeats loop `n`, past `unroll` nodes as copies, rather
   than it unrolling; and into `*weight`, where that is not 0, what its body
   weighs as it compiles: once where it is repeated, once where a range has no
   copies, which is compiled where no run reaches, and else once for each copy.
   gen_count and gen_loop both ask here, so what the loops around one counted
   is what it is. */
static int gen_loop_rolls(const lang_node *n, uint32_t unroll, uint64_t *weight)
{
    uint64_t per = gen_loop_body(n, unroll), all = gen_trips(n) * per;
    int rolls = all > unroll;

    if (weight != 0)
        *weight = all == 0 || rolls ? per : all;
    return rolls;
}

/* The nodes of `n` and what follows it, to a cap, each as it compiles: a
   loop as gen_loop_rolls weighs it, so the loops around it weigh it as they
   will hold it. */
static uint64_t gen_count(const lang_node *n, uint32_t unroll)
{
    uint64_t k = 0, body;

    for (; n != 0 && k < GEN_COUNT_CAP; n = n->next) {
        if (n->kind == N_FOR || n->kind == N_WHILE) {
            gen_loop_rolls(n, unroll, &body);
            k += 1 + gen_count(n->a, unroll) + body + gen_count(n->c, unroll);
        } else {
            k += 1 + gen_count(n->a, unroll) + gen_count(n->b, unroll) + gen_count(n->c, unroll);
        }
    }
    return k < GEN_COUNT_CAP ? k : GEN_COUNT_CAP;
}

/* A loop's range, worked out before it is compiled either way. A while has
   no name and is tested before each copy; a for's name is a constant in
   each copy where its start is one, and otherwise lives in a slot. */
typedef struct gen_range {
    gen_local var;              /* a for's name */
    int64_t from;               /* its start, where that is a constant */
    uint64_t trips;             /* the copies at most: max, or a constant range's span if fewer */
    int konst;                  /* the start is a constant */
    int cut;                    /* the bound and not the range ends it, so its else may run */
    int ilim;                   /* the slot of the end, unless both ends are constants: a copy
                                   is then tested against it, as a while's is against its test */
    int ivar;                   /* the slot of the name, where its start is a value */
    uint32_t start;             /* where the loop's code begins, its range's included */
} gen_range;

/* A for's range into `rg`: its ends worked out, and kept in slots where
   they are values. A while's is its max and a test. */
static int gen_loop_range(gen_comp *g, gen_code *c, const lang_node *n, gen_range *rg)
{
    const lang_node *from, *to;
    gen_val a, b;

    __builtin_memset(rg, 0, sizeof(*rg));
    rg->start = c->n;
    rg->trips = n->ival;
    rg->cut = 1;
    if (n->kind != N_FOR)
        return 0;
    from = n->a;
    to = n->a->next;
    if (gen_local_find(c, n->name, n->nlen) != 0)
        return gen_fail(g, n, "a let by this name is already in scope");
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
__attribute__((noinline)) static int gen_rolled_count(gen_comp *g, gen_code *c, const lang_node *n,
                                                      const gen_range *rg, int *kslot)
{
    int rc, ra;

    if ((rc = gen_reg(g, c, n)) < 0)
        return -1;
    if (rg->ilim != 0) {
        if ((ra = gen_reg(g, c, n)) < 0 ||
            gen_emit(g, c, GEN_INSN(ISA_LDX | ISA_MEM | ISA_DW, rc, GEN_FP, rg->ilim, 0)) != 0 ||
            gen_range_start(g, c, rg, ra) != 0 ||
            gen_emit(g, c, GEN_INSN(ISA_JMP | ISA_X | (rg->var.type == MOTH_T_S64 ? ISA_JSGT : ISA_JGT),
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
__attribute__((noinline)) static int gen_loop_rolled(gen_comp *g, gen_code *c, const lang_node *n,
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
        uint8_t le = rg->var.type == MOTH_T_S64 ? ISA_JSLE : ISA_JLE;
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
                     (rg->var.type == MOTH_T_S64 ? ISA_JSGE : ISA_JGE), r, rl, 0, out) != 0)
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

__attribute__((noinline)) int gen_loop(gen_comp *g, gen_code *c, const lang_node *n)
{
    uint32_t frame = c->frame;
    gen_range rg;
    int r;

    if (gen_loop_range(g, c, n, &rg) != 0)
        return -1;
    /* past a few copies, the VM repeats it; a range of no copies, which
       gen_trips may not know of, is its body once wherever it is */
    if (rg.trips != 0 && gen_loop_rolls(n, g->unroll, 0))
        r = gen_loop_rolled(g, c, n, &rg);
    else
        r = gen_loop_unrolled(g, c, n, &rg);
    c->frame = frame;
    return r;
}
