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
    rg->konst = a.is_const;
    rg->from = a.is_const ? a.k : 0;
    if (a.is_const && b.is_const) {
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

/* What the code around a loop's body keeps while the body is compiled into
   code of its own. */
typedef struct gen_around {
    moth_insn *insns;
    uint32_t n, cap;
    gen_ool *self;
    uint16_t busy;
    gen_label *exit, *brk, *cont;
} gen_around;

static void gen_around_restore(gen_code *c, const gen_around *s)
{
    c->insns = s->insns;
    c->n = s->n;
    c->cap = s->cap;
    c->self = s->self;
    c->busy = s->busy;
    c->exit = s->exit;
    c->brk = s->brk;
    c->cont = s->cont;
}

/* The start of a range into register `r`. */
static int gen_range_start(gen_comp *g, gen_code *c, const gen_range *rg, int r)
{
    if (rg->konst)
        return gen_mov_k(g, c, r, rg->from);
    return gen_emit(g, c, GEN_INSN(ISA_LDX | ISA_MEM | ISA_DW, r, GEN_FP, rg->ivar, 0));
}

/* The count a repeated loop's body runs for, into r1: a range's span where an
   end is a value, kept in a slot `*kslot` too for its else, or else its max. */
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
        c->busy &= (uint16_t)~(1u << ra);
        if (n->c != 0 && ((*kslot = gen_slot(g, c, n)) == 0 ||
                          gen_emit(g, c, GEN_INSN(ISA_STX | ISA_MEM | ISA_DW, GEN_FP, rc, *kslot, 0)) != 0))
            return -1;
    } else if (gen_mov_k(g, c, rc, (int64_t)rg->trips) != 0) {
        return -1;
    }
    /* r0 to r5 are the VM's across it. A loop is a statement, and a statement
       inside an expression is in an else that leaves, so what the code around
       holds there is not read after it: nothing waits */
    if (rc != 1 && gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_X | ISA_MOV, 1, rc, 0, 0)) != 0)
        return -1;
    c->busy &= (uint16_t)~(1u << rc);
    return 0;
}

/* A for's name at the top of its repeated body: its start and the count in r1,
   into the slot `islot`, where the body reads it. */
static int gen_rolled_name(gen_comp *g, gen_code *c, const lang_node *n, gen_range *rg, int islot)
{
    int r, ra;

    if ((r = gen_reg(g, c, n)) < 0 ||
        (r != 1 && gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_X | ISA_MOV, r, 1, 0, 0)) != 0))
        return -1;
    if (rg->konst && gen_fits32(rg->from)) {
        if (rg->from != 0 &&
            gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_K | ISA_ADD, r, 0, 0, (int32_t)rg->from)) != 0)
            return -1;
    } else if ((ra = gen_reg(g, c, n)) < 0 || gen_range_start(g, c, rg, ra) != 0 ||
               gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_X | ISA_ADD, r, ra, 0, 0)) != 0) {
        return -1;
    } else {
        c->busy &= (uint16_t)~(1u << ra);
    }
    if (gen_emit(g, c, GEN_INSN(ISA_STX | ISA_MEM | ISA_DW, GEN_FP, r, islot, 0)) != 0)
        return -1;
    c->busy &= (uint16_t)~(1u << r);
    rg->var.konst = 0;
    rg->var.slot = islot;
    return 0;
}

/* A repeated loop's body into `o`'s code of its own, which answers how it
   ended; `*returned` says whether a return in it did. r6 to r9 are the
   caller's at each call. */
static int gen_rolled_body(gen_comp *g, gen_code *c, const lang_node *n, gen_range *rg, gen_ool *o,
                           int islot, int rslot, int *returned)
{
    gen_local *scope = c->locals;
    gen_around around = { c->insns, c->n, c->cap, c->self, c->busy, c->exit, c->brk, c->cont };
    gen_label *nxt, *bl, *rl;

    if ((nxt = gen_label_new(g)) == 0 || (bl = gen_label_new(g)) == 0 || (rl = gen_label_new(g)) == 0)
        return -1;
    c->insns = 0;               /* the code around waits in `around` until the body is done */
    c->n = 0;
    c->cap = 0;
    c->self = o;
    c->busy = around.busy & 0x3c0u;
    c->exit = rl;
    c->brk = bl;
    c->cont = nxt;
    if (n->kind == N_FOR) {
        if (gen_rolled_name(g, c, n, rg, islot) != 0)
            goto fail;
        rg->var.next = scope;
        c->locals = &rg->var;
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
    *returned = rl->head >= 0;
    if (*returned) {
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
    gen_around_restore(c, &around);
    return 0;

fail:
    /* the body's code is the arena's to keep, and the chunk's to free */
    o->code.insns = c->insns;
    gen_around_restore(c, &around);
    c->locals = scope;
    return -1;
}

/* After a repeated loop: r0 says how it ended, and so whether a return in it
   leaves, and whether its else, which follows, is stepped over for `out`. */
__attribute__((noinline)) static int gen_rolled_after(gen_comp *g, gen_code *c, const lang_node *n,
                                                      const gen_range *rg, int kslot,
                                                      int rslot, int returned, gen_label *out)
{
    if (returned &&
        (gen_emit(g, c, GEN_INSN(ISA_JMP | ISA_K | ISA_JNE, 0, 0, 2, 2)) != 0 ||
         gen_emit(g, c, GEN_INSN(ISA_LDX | ISA_MEM | ISA_DW, 0, GEN_FP, rslot, 0)) != 0 ||
         gen_jump(g, c, ISA_JMP | ISA_JA, -1, -1, 0, c->exit) != 0))
        return -1;
    if (n->c != 0) {
        if (!rg->cut) {
            if (gen_jump(g, c, ISA_JMP | ISA_JA, -1, -1, 0, out) != 0)   /* the range ends first */
                return -1;
        } else if (gen_jump(g, c, ISA_JMP | ISA_K | ISA_JNE, 0, -1, 0, out) != 0) {
            return -1;
        } else if (kslot != 0) {       /* the span, which may be fewer than the max */
            if (gen_emit(g, c, GEN_INSN(ISA_LDX | ISA_MEM | ISA_DW, 0, GEN_FP, kslot, 0)) != 0 ||
                gen_jump(g, c, ISA_JMP | ISA_K | ISA_JLT, 0, -1, (int32_t)rg->trips, out) != 0)
                return -1;
        }
    }
    return 0;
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
                                                     gen_range *rg)
{
    gen_label *out;
    gen_ool *o;
    int islot = 0, rslot, kslot = 0, returned = 0;

    if ((rslot = gen_slot(g, c, n)) == 0 || (n->kind == N_FOR && (islot = gen_slot(g, c, n)) == 0))
        return -1;
    if (gen_rolled_count(g, c, n, rg, &kslot) != 0)
        return -1;
    if ((o = gen_new(g, n, sizeof(*o))) == 0)
        return -1;
    o->at = n;
    o->share = c;
    o->all = g->ools;
    g->ools = o;
    if (gen_call_site(g, c, o, n,
                      GEN_INSN(ISA_JMP | ISA_CALL, 0, ISA_MOTH_REPEAT, (int32_t)rg->trips, 0)) != 0 ||
        (out = gen_label_new(g)) == 0 || gen_rolled_body(g, c, n, rg, o, islot, rslot, &returned) != 0 ||
        gen_rolled_after(g, c, n, rg, kslot, rslot, returned, out) != 0)
        return -1;
    if (n->c != 0 && gen_block(g, c, n->c) != 0)
        return -1;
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
        c->busy &= (uint16_t)~(1u << r);
        if (rk >= 0)
            c->busy &= (uint16_t)~(1u << rk);
        return 0;
    } else {
        int rl;

        if ((r = gen_reg(g, c, n)) < 0 || (rl = gen_reg(g, c, n)) < 0 ||
            gen_emit(g, c, GEN_INSN(ISA_LDX | ISA_MEM | ISA_DW, r, GEN_FP, rg->ivar, 0)) != 0 ||
            gen_emit(g, c, GEN_INSN(ISA_LDX | ISA_MEM | ISA_DW, rl, GEN_FP, rg->ilim, 0)) != 0 ||
            gen_jump(g, c, ISA_JMP | ISA_X |
                     (rg->var.type == MOTH_T_S64 ? ISA_JSGE : ISA_JGE), r, rl, 0, out) != 0)
            return -1;
        c->busy &= (uint16_t)~((1u << r) | (1u << rl));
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
            c->busy &= (uint16_t)~(1u << r);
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
