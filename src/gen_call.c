/* SPDX-License-Identifier: GPL-2.0-only */
/* The code generator's calls: to the host, fallible ones, swap and cas, and to
   the chunk's own functions, inlined or compiled for a program. gen_int.h says
   how its files divide. */
#include "gen_int.h"

/* Calls a helper with the values in r1.., and leaves its r0 in a register.
   A value in r0 to r5 that is live across the call is kept on the stack for
   it; the frame the call used is given back after. With `to`, the call is
   to one of the chunk's own functions compiled for this program, which
   keeps the same registers a helper does. */
__attribute__((__noinline__)) int gen_call_helper(gen_comp *g, gen_code *c, int32_t id, gen_val *args, int nargs,
                                              uint8_t result, gen_val *out, const lang_node *at, gen_ool *to)
{
    int slot[5], spill[6], spilled = 0, i, r, s = 0, t;
    uint32_t frame = c->frame;

    for (i = 0; i < nargs; i++) {
        if (gen_konst(&args[i]))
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
        if (gen_konst(&args[i])) {
            if (gen_mov_k(g, c, i + 1, args[i].k) != 0)
                return -1;
        } else if (gen_emit(g, c, GEN_INSN(ISA_LDX | ISA_MEM | ISA_DW, i + 1, GEN_FP, slot[i], 0)) != 0) {
            return -1;
        }
    }
    if (to != 0) {
        if (gen_call_site(g, c, to, at, GEN_INSN(ISA_JMP | ISA_CALL, 0, ISA_PSEUDO_CALL, 0, 0)) != 0)
            return -1;
    } else if (gen_emit(g, c, GEN_INSN(ISA_JMP | ISA_CALL, 0, 0, 0, id)) != 0) {
        return -1;
    }
    out->known = GEN_AT_RUN;
    out->type = result;
    out->reg = GEN_NOREG;
    /* the answer in r0 waits in a slot while what was spilled comes back */
    if (spilled && result != MOTH_V_VOID &&
        ((s = gen_slot(g, c, at)) == 0 ||
         gen_emit(g, c, GEN_INSN(ISA_STX | ISA_MEM | ISA_DW, GEN_FP, 0, s, 0)) != 0))
        return -1;
    for (r = 0; r <= 5; r++)
        if (spill[r] != 0 && gen_emit(g, c, GEN_INSN(ISA_LDX | ISA_MEM | ISA_DW, r, GEN_FP, spill[r], 0)) != 0)
            return -1;
    if (result != MOTH_V_VOID) {
        if ((t = gen_reg(g, c, at)) < 0 ||
            (spilled ? gen_emit(g, c, GEN_INSN(ISA_LDX | ISA_MEM | ISA_DW, t, GEN_FP, s, 0))
                     : t != 0 && gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_X | ISA_MOV, t, 0, 0, 0))) != 0)
            return -1;
        out->reg = t;
    }
    c->frame = frame;
    return 0;
}

/* The global `swap` and `cas` act on: their first argument, by name. */
static const gen_sym *gen_atomic_target(gen_comp *g, gen_code *c, const lang_node *callee,
                                        const lang_node *arg)
{
    const gen_sym *sym;
    gen_meaning m;

    if (arg == 0 || arg->kind != N_NAME)
        return gen_fail_start(g, arg != 0 ? arg : callee, "the first argument is a global, by name"), (const gen_sym *)0;
    switch (gen_name_of(g, c, arg, &m)) {
    case GEN_NAME_SYM:
        break;
    case GEN_NAME_OUTER:
        return gen_fail(g, arg, GEN_CAP_WRITE), (const gen_sym *)0;
    case GEN_NAME_HIDDEN:
        return gen_fail(g, arg, GEN_NO_CTX), (const gen_sym *)0;
    default:
        return gen_fail(g, arg, "the first argument is a global, by name"), (const gen_sym *)0;
    }
    if (m.sym->count != 0) {
        gen_fail(g, arg, "swap and cas take a global that is one value, not an array");
        return 0;
    }
    if ((sym = m.sym)->kind != MOTH_K_GLOBAL) {
        gen_fail(g, arg, sym->kind == MOTH_K_PERCPU ? "a percpu value only adds: += or -="
                                                    : "the first argument is a global, by name");
        return 0;
    }
    if (!gen_is_int(sym->type) && sym->type != MOTH_V_BOOL && sym->type != MOTH_V_HANDLE) {
        gen_fail(g, arg, "this global's type is not one word");
        return 0;
    }
    return sym;
}

/* swap(g, v): stores v and answers what g held, in one XCHG. */
__attribute__((__noinline__)) static int gen_swap(gen_comp *g, gen_code *c, const lang_node *n, gen_val *v)
{
    const lang_node *callee = n->a;
    const gen_sym *sym;
    int ra;

    if (n->b == 0 || n->b->next == 0 || n->b->next->next != 0)
        return gen_fail_start(g, callee, "swap takes a global and a value: swap(g, v)");
    if ((sym = gen_atomic_target(g, c, callee, n->b)) == 0)
        return -1;
    if (gen_expr(g, c, n->b->next, v) != 0)
        return -1;
    if (!gen_compatible(sym->type, v->type))
        return gen_fail_start(g, n->b->next, "a value of another type than the global");
    if (gen_inreg(g, c, v, n) != 0 || (ra = gen_reg(g, c, n)) < 0 ||
        gen_map_addr(g, c, ra, sym->kind, sym->idx * 8) != 0 ||
        gen_emit(g, c, GEN_INSN(ISA_STX | ISA_ATOMIC | ISA_DW, ra, v->reg, 0, ISA_XCHG)) != 0)
        return -1;
    gen_reg_free(c, ra);
    v->type = sym->type;
    return 0;
}

/* cas(g, old, new): stores new if g holds old, and answers whether it did, in
   one CMPXCHG. The instruction compares against r0 and leaves g's value
   there, so whatever r0 held is kept on the stack meanwhile. */
__attribute__((__noinline__)) static int gen_cas(gen_comp *g, gen_code *c, const lang_node *n, gen_val *v)
{
    const lang_node *callee = n->a;
    const gen_sym *sym;
    gen_val o, nw;
    int ra, t, s0 = 0;
    uint32_t frame = c->frame;

    if (n->b == 0 || n->b->next == 0 || n->b->next->next == 0 || n->b->next->next->next != 0)
        return gen_fail_start(g, callee, "cas takes a global, the value it holds, and a new one: cas(g, old, new)");
    if ((sym = gen_atomic_target(g, c, callee, n->b)) == 0)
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
    gen_reg_free(c, ra);
    gen_reg_free(c, o.reg);
    gen_reg_free(c, 0);
    if (s0 != 0) {
        if (gen_emit(g, c, GEN_INSN(ISA_LDX | ISA_MEM | ISA_DW, 0, GEN_FP, s0, 0)) != 0)
            return -1;
        c->busy |= 1u;
    }
    c->frame = frame;
    v->known = GEN_AT_RUN;
    v->reg = nw.reg;
    v->type = MOTH_V_BOOL;
    return 0;
}

/* The registers a host function's parameters take: an array, and a
   function with the block of what it captured, take two. */
int gen_fn_regs(const moth_hostfn *fn)
{
    uint32_t p, n = lang_hostfn_params(fn);
    int r = 0;

    for (p = 0; p < n; p++)
        r += gen_array_width(fn->params[p]) != 0 || fn->params[p] == MOTH_P_FN ? 2 : 1;
    return r;
}

/* The helper a host function is: the state numbers them from 1, in the
   provider's order. */
static int32_t gen_hostfn_id(const gen_comp *g, const moth_hostfn *fn)
{
    return LANG_HOSTFN_ID((uint32_t)(fn - g->pv->fns));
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
__attribute__((__noinline__)) static int gen_fallible(gen_comp *g, gen_code *c, const lang_node *n,
                                                  const moth_hostfn *fn, gen_val *args, int nargs, gen_val *v)
{
    const lang_node *alt = n->c;
    gen_label *ok;
    gen_val e;
    int slot, r;

    if (gen_fn_regs(fn) > 4)
        return gen_fail_start(g, n->a, "a host function that fails takes at most 4 registers of parameters");
    if (alt->kind != N_RETURN && alt->kind != N_BLOCK && fn->result == MOTH_V_VOID)
        return gen_fail_start(g, alt, "a call that answers nothing takes else return or else { … }");
    if (alt->kind == N_BLOCK && !gen_leaves(alt))
        return gen_fail_plain(g, alt, "this else must leave: its every path ends in return");
    if ((slot = gen_held(c, 8)) == 0)
        return gen_fail_plain(g, n, "a program's values past its 512-byte stack");
    if (gen_emit(g, c, GEN_INSN(ISA_ST | ISA_MEM | ISA_DW, GEN_FP, 0, slot, 0)) != 0 ||
        (r = gen_reg(g, c, n)) < 0 ||
        gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_X | ISA_MOV, r, GEN_FP, 0, 0)) != 0 ||
        gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_K | ISA_ADD, r, 0, 0, slot)) != 0)
        return -1;
    args[nargs].known = GEN_AT_RUN;
    args[nargs].reg = r;
    args[nargs].type = MOTH_V_U64;
    nargs++;
    if (gen_call_helper(g, c, gen_hostfn_id(g, fn), args, nargs, fn->result, v, n, 0) != 0)
        return -1;
    if ((ok = gen_label_new(g)) == 0 || (r = gen_reg(g, c, n)) < 0 ||
        gen_emit(g, c, GEN_INSN(ISA_LDX | ISA_MEM | ISA_DW, r, GEN_FP, slot, 0)) != 0 ||
        gen_jump(g, c, ISA_JMP | ISA_K | ISA_JEQ, r, -1, 0, ok) != 0)
        return -1;
    gen_reg_free(c, r);
    if (alt->kind == N_RETURN || alt->kind == N_BREAK || alt->kind == N_CONTINUE) {
        if (gen_stmt(g, c, alt) != 0)
            return -1;
    } else if (alt->kind == N_BLOCK) {
        gen_local *scope = c->locals, *err = gen_new(g, alt, sizeof(*err));

        if (err == 0)
            return -1;
        err->name = "err";
        err->nlen = 3;
        err->type = MOTH_V_S64;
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
        if (gen_konst(&e)) {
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
    if (gen_block(g, c, lit->b) != 0)
        return -1;
    if (!gen_leaves(lit->b) &&
        gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_K | ISA_MOV, 0, 0, 0, 0)) != 0)
        return -1;
    gen_place(c, c->exit);
    return 0;
}

/* A call to one of the chunk's own functions, however it is compiled: not
   into itself, no deeper than a chunk holds, and with one argument for each
   parameter. */
static int gen_own_check(gen_comp *g, const lang_node *n, const gen_fn *f)
{
    const lang_node *p, *arg;

    if (f->inlining)
        return gen_fail_start(g, n->a, "a call to a function the call is inside: a cycle");
    if (g->inlining == GEN_MAX_INLINE)
        return gen_fail_start(g, n->a, "calls inside calls past what a chunk holds");
    for (p = f->node->a, arg = n->b; p != 0 && arg != 0; p = p->next, arg = arg->next)
        ;
    if (p != 0 || arg != 0)
        return gen_fail_start(g, n->a, "the wrong number of arguments");
    return 0;
}

/* What code compiled in place of a call sees of the code around it: its
   lets and those of the code around that, its context, where return, break
   and continue go, and what its returns answer. */
typedef struct gen_scope {
    gen_local *locals;
    gen_code *outer;
    const char *cname, *hidden;
    uint32_t cnlen, hiddenlen;
    gen_label *exit, *brk, *cont;
    uint8_t answer, returns_void;
} gen_scope;

/* `s` into `c`, and what `c` had into `s`: a body's scope in, and the
   caller's back, with the body's as it ended left in `s`. */
static void gen_scope_swap(gen_code *c, gen_scope *s)
{
    gen_scope t = { c->locals, c->outer, c->cname, c->hidden, c->cnlen, c->hiddenlen,
                    c->exit, c->brk, c->cont, c->answer, c->returns_void };

    c->locals = s->locals;
    c->outer = s->outer;
    c->cname = s->cname;
    c->hidden = s->hidden;
    c->cnlen = s->cnlen;
    c->hiddenlen = s->hiddenlen;
    c->exit = s->exit;
    c->brk = s->brk;
    c->cont = s->cont;
    c->answer = s->answer;
    c->returns_void = s->returns_void;
    *s = t;
}

/* The arguments of a call `n` to `lit`, read where the call is, each into a
   slot of its own, and `lit`'s parameters as lets in those slots. */
static int gen_inline_args(gen_comp *g, gen_code *c, const lang_node *n, const lang_node *lit,
                           gen_local **params)
{
    const lang_node *p, *arg;
    gen_local *l;
    gen_val av;
    int slot[GEN_MAX_PARAMS], i;

    for (arg = n->b, p = lit->a, i = 0; arg != 0; arg = arg->next, p = p->next, i++) {
        if (gen_expr(g, c, arg, &av) != 0)
            return -1;
        if (av.type == MOTH_V_VOID || !gen_compatible(p->type, av.type))
            return gen_fail_start(g, arg, "an argument of another type than the parameter");
        if ((slot[i] = gen_slot(g, c, arg)) == 0 || gen_inreg(g, c, &av, arg) != 0 ||
            gen_emit(g, c, GEN_INSN(ISA_STX | ISA_MEM | ISA_DW, GEN_FP, av.reg, slot[i], 0)) != 0)
            return -1;
        gen_free(c, &av);
    }
    *params = 0;
    for (p = lit->a, i = 0; p != 0; p = p->next, i++) {
        if ((l = gen_new(g, n, sizeof(*l))) == 0)
            return -1;
        l->name = p->name;
        l->nlen = p->nlen;
        l->type = p->type;
        l->slot = slot[i];
        l->next = *params;
        *params = l;
    }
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
__attribute__((__noinline__)) static int gen_inline(gen_comp *g, gen_code *c, const lang_node *n,
                                                gen_fn *f, gen_val *v)
{
    const lang_node *lit = f->node;
    gen_local *params;
    gen_label *done;
    gen_scope in;
    uint32_t frame = c->frame;
    int s0 = 0, t, rc;

    if (gen_inline_args(g, c, n, lit, &params) != 0)
        return -1;
    /* r0 is where the body leaves its answer: what the caller holds there waits */
    if ((c->busy & 1u) &&
        ((s0 = gen_slot(g, c, n)) == 0 ||
         gen_emit(g, c, GEN_INSN(ISA_STX | ISA_MEM | ISA_DW, GEN_FP, 0, s0, 0)) != 0))
        return -1;
    if ((done = gen_label_new(g)) == 0)
        return -1;

    in.locals = params;
    in.outer = 0;                       /* no let around the call, however deep */
    in.cname = 0;                       /* nor the context of a function around it */
    in.cnlen = 0;
    in.hidden = c->cname;
    in.hiddenlen = c->cnlen;
    in.exit = done;
    in.brk = 0;                         /* a loop around the call is not its own */
    in.cont = 0;
    in.answer = lit->type;
    in.returns_void = 0;
    gen_scope_swap(c, &in);
    f->inlining = 1;
    g->inlining++;
    rc = gen_body_inline(g, c, lit);
    g->inlining--;
    f->inlining = 0;
    gen_scope_swap(c, &in);
    if (rc != 0)
        return -1;

    v->known = GEN_AT_RUN;
    v->type = in.answer;                /* declared, or what its returns answered */
    v->reg = GEN_NOREG;
    if (v->type != MOTH_V_VOID) {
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
int gen_small(const lang_node *n, int budget)
{
    const lang_node *e, *d;

    for (; n != 0; n = n->next) {
        if (n->kind == N_FOR || n->kind == N_WHILE || --budget < 0)
            return -1;
        for (e = n; (d = lang_link(e)) != 0; e = d)     /* a chain, from its last operator */
            if ((budget = gen_small(e->b, budget)) < 0 || --budget < 0)
                return -1;
        if ((budget = gen_small(e->a, budget)) < 0 || (budget = gen_small(e->b, budget)) < 0 ||
            (budget = gen_small(e->c, budget)) < 0)
            return -1;
    }
    return budget;
}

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
    if ((o = gen_new(g, at, sizeof(*o))) == 0)
        return 0;
    o->f = f;
    o->at = f->node;
    o->all = g->ools;
    g->ools = o;
    k = &o->code;
    k->in_fn = prog->in_fn;
    k->prog = prog;
    k->self = o;
    k->hidden = prog->cname;    /* the context of the program is not the function's */
    k->hiddenlen = prog->cnlen;
    k->answer = lit->type;
    if ((k->exit = gen_label_new(g)) == 0)
        return 0;
    for (p = lit->a, i = 1; p != 0; p = p->next, i++) {
        if ((s = gen_slot(g, k, p)) == 0 ||
            gen_emit(g, k, GEN_INSN(ISA_STX | ISA_MEM | ISA_DW, GEN_FP, i, s, 0)) != 0)
            return 0;
        if ((l = gen_new(g, p, sizeof(*l))) == 0)
            return 0;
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
    rc = gen_body(g, k, lit->b);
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
__attribute__((__noinline__)) static int gen_call_own(gen_comp *g, gen_code *c, const lang_node *n,
                                                  gen_fn *f, gen_val *v)
{
    const lang_node *lit = f->node, *p, *arg;
    gen_val args[GEN_MAX_PARAMS];
    gen_ool *o;
    int i;

    for (arg = n->b, p = lit->a, i = 0; arg != 0; arg = arg->next, p = p->next, i++) {
        if (gen_expr(g, c, arg, &args[i]) != 0)
            return -1;
        if (args[i].type == MOTH_V_VOID || !gen_compatible(p->type, args[i].type))
            return gen_fail_start(g, arg, "an argument of another type than the parameter");
    }
    if ((o = gen_ool_get(g, c, f, n)) == 0)
        return -1;
    return gen_call_helper(g, c, 0, args, i, o->result, v, n, o);
}

/* Which of the language's own functions the name is, one of GEN_BUILTIN_*;
   for a conversion, its width into `*bits` and whether it extends the sign
   into `*sg`, where those are not 0. */
__attribute__((__noinline__)) int gen_builtin(const char *name, uint32_t len, int *bits, int *sg)
{
    static const struct { const char *s; uint8_t what, w, sg; } own[] = {
        { "starts", GEN_BUILTIN_STARTS, 0, 0 }, { "swap", GEN_BUILTIN_SWAP, 0, 0 },
        { "cas", GEN_BUILTIN_CAS, 0, 0 },
        { "u8", GEN_BUILTIN_CONV, 8, 0 }, { "u16", GEN_BUILTIN_CONV, 16, 0 },
        { "u32", GEN_BUILTIN_CONV, 32, 0 }, { "u64", GEN_BUILTIN_CONV, 64, 0 },
        { "s8", GEN_BUILTIN_CONV, 8, 1 }, { "s16", GEN_BUILTIN_CONV, 16, 1 },
        { "s32", GEN_BUILTIN_CONV, 32, 1 }, { "s64", GEN_BUILTIN_CONV, 64, 1 },
        { "log2", GEN_BUILTIN_LOG2, 0, 0 }, { "lane", GEN_BUILTIN_LANE, 0, 0 },
    };
    uint32_t i;

    for (i = 0; i < sizeof(own) / sizeof(own[0]); i++)
        if (lang_eq(name, len, own[i].s)) {
            if (bits != 0)
                *bits = own[i].w;
            if (sg != 0)
                *sg = own[i].sg;
            return own[i].what;
        }
    return GEN_BUILTIN_NONE;
}


/* `u8(x)` to `s64(x)`: the value cut to `bits` and extended as `sg` says. */
static int gen_conversion(gen_comp *g, gen_code *c, const lang_node *n, int bits, int sg, gen_val *v)
{
    const lang_node *callee = n->a;

    if (n->b == 0 || n->b->next != 0)
        return gen_fail(g, callee, "a conversion takes one value");
    if (gen_expr(g, c, n->b, v) != 0)
        return -1;
    if (!gen_is_int(v->type))
        return gen_fail(g, callee, "a conversion takes an integer");
    v->type = sg ? MOTH_V_S64 : MOTH_V_U64;
    if (gen_konst(v)) {
        uint64_t k = (uint64_t)v->k;

        if (bits < 64) {
            k &= (1ULL << bits) - 1;
            if (sg && (k >> (bits - 1)) & 1)
                k |= ~((1ULL << bits) - 1);
        }
        v->k = (int64_t)k;
        return 0;
    }
    v->known = GEN_AT_RUN;
    if (bits == 64)
        return 0;
    if (sg)
        return gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_X | ISA_MOV, v->reg, v->reg, bits, 0));
    if (bits == 32)
        return gen_emit(g, c, GEN_INSN(ISA_ALU | ISA_X | ISA_MOV, v->reg, v->reg, 0, 0));
    return gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_K | ISA_AND, v->reg, 0, 0, (1 << bits) - 1));
}

/* `log2(x)`: the place of the highest bit of x that is 1, read as unsigned,
   and 0 for 0 as for 1. A constant folds. Any other is a binary search, the
   value in its register shifted down as the answer grows: 32 bits, then 16,
   8, 4, 2 and 1, twenty instructions, and a register for the answer. */
__attribute__((__noinline__)) static int gen_log2(gen_comp *g, gen_code *c, const lang_node *n, gen_val *v)
{
    const lang_node *callee = n->a;
    uint64_t x;
    int64_t k;
    int r, b;

    if (n->b == 0 || n->b->next != 0)
        return gen_fail(g, callee, "log2 takes one value");
    if (gen_expr(g, c, n->b, v) != 0)
        return -1;
    if (!gen_is_int(v->type))
        return gen_fail(g, callee, "log2 takes an integer");
    v->type = MOTH_V_U64;
    if (gen_konst(v)) {
        for (x = (uint64_t)v->k, k = 0; x > 1; x >>= 1)
            k++;
        v->k = k;
        return 0;
    }
    if (gen_inreg(g, c, v, n) != 0 || (r = gen_reg(g, c, n)) < 0)
        return -1;
    /* the high half, which no immediate reaches: r is it, and 0 if it is 0 */
    if (gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_X | ISA_MOV, r, v->reg, 0, 0)) != 0 ||
        gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_K | ISA_RSH, r, 0, 0, 32)) != 0 ||
        gen_emit(g, c, GEN_INSN(ISA_JMP | ISA_K | ISA_JEQ, r, 0, 2, 0)) != 0 ||
        gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_X | ISA_MOV, v->reg, r, 0, 0)) != 0 ||
        gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_K | ISA_MOV, r, 0, 0, 32)) != 0)
        return -1;
    for (b = 16; b >= 1; b >>= 1)
        if (gen_emit(g, c, GEN_INSN(ISA_JMP | ISA_K | ISA_JLT, v->reg, 0, 2, 1 << b)) != 0 ||
            gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_K | ISA_RSH, v->reg, 0, 0, b)) != 0 ||
            gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_K | ISA_ADD, r, 0, 0, b)) != 0)
            return -1;
    gen_free(c, v);
    v->known = GEN_AT_RUN;
    v->reg = r;
    return 0;
}

/* `lane(x)` and `lane(h[i])`: inside a function the host runs, this lane's
   copy of a percpu value, one load: what the runs on this lane have added,
   where `x` at top level is the sum of every lane's. Another run on the lane
   may add as it is read, and the load sees the copy before or after. */
__attribute__((__noinline__)) static int gen_lane(gen_comp *g, gen_code *c, const lang_node *n, gen_val *v)
{
    const lang_node *callee = n->a, *a = n->b, *name;
    gen_meaning m;
    gen_val iv;
    int r;

    if (a == 0 || a->next != 0)
        return gen_fail(g, callee, "lane takes one percpu value: lane(x) or lane(h[i])");
    if (!c->in_fn)
        return gen_fail(g, callee, "lane(x) reads this lane's copy inside a function the host runs; "
                                   "at top level, x is the sum of every lane's");
    name = a->kind == N_INDEX ? a->a : a;
    if (name->kind != N_NAME || gen_name_of(g, c, name, &m) != GEN_NAME_SYM || m.sym->kind != MOTH_K_PERCPU)
        return gen_fail(g, a, "lane takes a percpu value: lane(x) or lane(h[i])");
    if (a->kind == N_INDEX && m.sym->count == 0)
        return gen_fail(g, a, "this percpu value is not an array: lane(x)");
    if (a->kind != N_INDEX && m.sym->count != 0)
        return gen_fail(g, a, "an array of the state is read an element at a time: lane(h[i])");
    if (a->kind == N_INDEX) {
        if (gen_state_index(g, c, a, m.sym, &iv) != 0 || gen_state_addr(g, c, a, m.sym, &iv, &r) != 0)
            return -1;
    } else if ((r = gen_reg(g, c, n)) < 0 || gen_map_addr(g, c, r, MOTH_K_PERCPU, m.sym->idx * 8) != 0) {
        return -1;
    }
    v->known = GEN_AT_RUN;
    v->reg = r;
    v->type = m.sym->type;
    return gen_emit(g, c, GEN_INSN(ISA_LDX | ISA_MEM | ISA_DW, r, r, 0, 0));
}

/* The block of what `f`, a literal's code, captured, written into slots of
   `c`, the code that passes it, as the host function is called: into *a its
   address in a register, or 0 when it captured nothing. */
__attribute__((__noinline__)) static int gen_cap_block(gen_comp *g, gen_code *c, const gen_code *f,
                                                   const lang_node *at, gen_val *a)
{
    int base, r, b = 0;
    uint32_t i;

    a->type = MOTH_V_U64;
    a->reg = GEN_NOREG;
    if (f->nblock == 0) {
        a->known = GEN_AT_COMPILE;
        a->k = 0;
        return 0;
    }
    if ((base = gen_held(c, 8u * f->nblock)) == 0)
        return gen_fail_plain(g, at, "a program's values past its 512-byte stack");
    if ((r = gen_reg(g, c, at)) < 0)
        return -1;
    for (i = 0; i < f->ncap; i++) {
        if (f->caps[i].l->konst)
            continue;
        if (gen_emit(g, c, GEN_INSN(ISA_LDX | ISA_MEM | ISA_DW, r, GEN_FP, f->caps[i].l->slot, 0)) != 0 ||
            gen_emit(g, c, GEN_INSN(ISA_STX | ISA_MEM | ISA_DW, GEN_FP, r, base + 8 * b++, 0)) != 0)
            return -1;
    }
    if (gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_X | ISA_MOV, r, GEN_FP, 0, 0)) != 0 ||
        gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_K | ISA_ADD, r, 0, 0, base)) != 0)
        return -1;
    a->known = GEN_AT_RUN;
    a->reg = r;
    return 0;
}

/* One argument to a host function, onto `args` at `*nargs`: an array as its
   address and its length, a function literal as the program it compiles to
   and its block, and any other as its value. An array's element has the width
   the host function takes, and either sign, as a value has. */
static int gen_host_arg(gen_comp *g, gen_code *c, const moth_hostfn *fn, uint8_t want,
                        const lang_node *arg, gen_val *args, int *nargs)
{
    gen_val *a = &args[*nargs];

    if (gen_array_width(want) != 0) {
        int bytes = want == MOTH_P_U8_ARRAY, r;
        const gen_local *bl = gen_array_arg(g, c, arg, bytes ? "a u8 array by name goes here: a let b: u8[N]"
                                            : "an s64 or u64 array by name goes here: a let a: s64[N]");

        if (bl == 0 || (r = gen_reg(g, c, arg)) < 0 ||
            gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_X | ISA_MOV, r, GEN_FP, 0, 0)) != 0 ||
            gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_K | ISA_ADD, r, 0, 0, bl->slot)) != 0)
            return -1;
        a[0].known = GEN_AT_RUN;
        a[0].reg = r;
        a[0].type = MOTH_V_U64;
        (*nargs)++;
        a[1].known = GEN_AT_COMPILE;
        if (bl->elem != gen_array_width(want))
            return gen_fail_start(g, arg, bytes ? "this host function takes an array of u8"
                                                : "this host function takes an array of s64 or u64");
        a[1].k = bl->count;
        a[1].type = MOTH_V_U64;
        a[1].reg = GEN_NOREG;
        (*nargs)++;
        return 0;
    }
    if (want == MOTH_P_FN) {
        uint32_t idx;

        if (arg->kind != N_FN)
            return gen_fail_start(g, arg, "a function literal goes here: fn(e) { … }");
        if (gen_compile_fn(g, c, fn->ctx, arg, &idx) != 0)
            return -1;
        c->prog->hands |= 1u << idx;
        a->known = GEN_AT_COMPILE;
        a->k = idx;
        a->type = MOTH_V_U64;
        a->reg = GEN_NOREG;
        (*nargs)++;
        if (gen_cap_block(g, c, &g->progs[idx], arg, &a[1]) != 0)
            return -1;
        (*nargs)++;
        return 0;
    }
    if (arg->kind == N_FN)
        return gen_fail_start(g, arg, "a function where a value goes");
    if (gen_expr(g, c, arg, a) != 0)
        return -1;
    if (!gen_compatible(want, a->type))
        return gen_fail_start(g, arg, "an argument of the wrong type");
    (*nargs)++;
    return 0;
}

/* A call to a function of the host's: checked against where it may be
   called and what it takes, its arguments into registers, and the helper
   called, through its else where it can fail. */
static int gen_call_host(gen_comp *g, gen_code *c, const lang_node *n,
                         const moth_hostfn *fn, gen_val *v)
{
    const lang_node *callee = n->a, *arg;
    gen_val args[5];
    int nargs = 0, p, argc = 0, nparams = (int)lang_hostfn_params(fn);

    if (!(fn->flags & (c->in_fn ? MOTH_AT_FN : MOTH_AT_TOP)))
        return gen_fail_start(g, callee, c->in_fn ? "this host function is called at top level only"
                                                  : "this host function is called only inside a function it runs");
    for (arg = n->b; arg != 0; arg = arg->next)
        argc++;
    if (argc > nparams || argc < nparams - fn->nopt)
        return gen_fail_start(g, callee, "the wrong number of arguments");

    if (gen_fn_regs(fn) > 5)
        return gen_fail_start(g, callee, "this host function takes more than five registers");
    arg = n->b;
    for (p = 0; p < nparams && arg != 0; p++, arg = arg->next)
        if (gen_host_arg(g, c, fn, fn->params[p], arg, args, &nargs) != 0)
            return -1;
    /* one left out is 0, in each register it takes */
    for (; nargs < gen_fn_regs(fn); nargs++) {
        args[nargs].known = GEN_AT_COMPILE;
        args[nargs].k = 0;
        args[nargs].type = MOTH_V_U64;
        args[nargs].reg = GEN_NOREG;
    }
    if ((fn->flags & MOTH_FAILS) && n->c == 0)
        return gen_fail_start(g, callee, "this call can fail: say what then with else");
    if (fn->flags & MOTH_FAILS)
        return gen_fallible(g, c, n, fn, args, nargs, v);
    return gen_call_helper(g, c, gen_hostfn_id(g, fn), args, nargs, fn->result, v, n, 0);
}

/* A call: which kind it is, by its name. The language's own first, then the
   chunk's functions, then the host's. */
int gen_call(gen_comp *g, gen_code *c, const lang_node *n, gen_val *v)
{
    const lang_node *callee = n->a;
    const moth_hostfn *fn;
    int bits, sg;

    if (n->c != 0 && ((fn = gen_hostfn_find(g, callee)) == 0 || !(fn->flags & MOTH_FAILS)))
        return gen_fail_start(g, n->c, "else follows only a call that can fail");
    if (callee->kind == N_DOT) {
        int what = gen_name_of(g, c, callee->a, 0);

        if (what == GEN_NAME_CTX)
            return gen_ctx_index(g, c, n, v);
        if (what == GEN_NAME_HIDDEN)
            return gen_fail(g, callee->a, GEN_NO_CTX);
    }
    if (callee->kind == N_NAME) {
        switch (gen_builtin(callee->name, callee->nlen, &bits, &sg)) {
        case GEN_BUILTIN_STARTS:
            return gen_bool_value(g, c, n, v);
        case GEN_BUILTIN_SWAP:
            return gen_swap(g, c, n, v);
        case GEN_BUILTIN_CAS:
            return gen_cas(g, c, n, v);
        case GEN_BUILTIN_CONV:
            return gen_conversion(g, c, n, bits, sg, v);
        case GEN_BUILTIN_LOG2:
            return gen_log2(g, c, n, v);
        case GEN_BUILTIN_LANE:
            return gen_lane(g, c, n, v);
        default:
            break;
        }
    }
    if (callee->kind == N_NAME) {
        gen_fn *own = gen_fn_find(g, callee->name, callee->nlen);

        if (own != 0 && gen_own_check(g, n, own) != 0)
            return -1;
        if (own != 0)
            return own->inline_ok ? gen_inline(g, c, n, own, v) : gen_call_own(g, c, n, own, v);
    }
    if ((fn = gen_hostfn_find(g, callee)) == 0)
        return gen_fail_start(g, callee, "no such function");
    return gen_call_host(g, c, n, fn, v);
}
