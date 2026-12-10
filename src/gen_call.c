/* The code generator's calls: to the host, fallible ones, swap and cas, and to
   the chunk's own functions, inlined or compiled for a program. gen_int.h says
   how its files divide. */
#include "gen_int.h"

/* Calls a helper with the values in r1.., and leaves its r0 in a register.
   A value in r0 to r5 that is live across the call is kept on the stack for
   it; the frame the call used is given back after. With `to`, the call is
   to one of the chunk's own functions compiled for this program, which
   keeps the same registers a helper does. */
__attribute__((noinline)) int gen_call_helper(gen_comp *g, gen_code *c, int32_t id, gen_val *args, int nargs,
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
int gen_small(const lang_node *n, int budget)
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

int gen_call(gen_comp *g, gen_code *c, const lang_node *n, gen_val *v)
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

