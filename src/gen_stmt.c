/* SPDX-License-Identifier: GPL-2.0-only */
/* The code generator's statements: assignments, lets, declarations, return,
   blocks. gen_int.h says how its files divide. */
#include "gen_int.h"

/* Whether an expression reads `name`. */
static int gen_mentions(const lang_node *n, const lang_node *name)
{
    const lang_node *arg, *d;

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
    case N_INDEX:
        for (; (d = lang_link(n)) != 0; n = d)      /* a chain, from its last operator */
            if (gen_mentions(n->b, name))
                return 1;
        return gen_mentions(n->a, name) || gen_mentions(n->b, name);
    case N_LIST:
        for (arg = n->a; arg != 0; arg = arg->next)
            if (gen_mentions(arg, name))
                return 1;
        return 0;
    default:
        return 0;
    }
}

__attribute__((__noinline__)) static int gen_store_global(gen_comp *g, gen_code *c, const gen_sym *sym, gen_val *v, const lang_node *at)
{
    int r;

    if (gen_inreg(g, c, v, at) != 0 || (r = gen_reg(g, c, at)) < 0)
        return -1;
    if (gen_map_addr(g, c, r, sym->kind, sym->idx * 8) != 0 ||
        gen_emit(g, c, GEN_INSN(ISA_STX | ISA_MEM | ISA_DW, r, v->reg, 0, 0)) != 0)
        return -1;
    gen_reg_free(c, r);
    gen_free(c, v);
    return 0;
}

/* The operation of `x op= e`, as an ALU instruction has it. */
static uint8_t gen_compound_code(int op)
{
    return op == T_ADDEQ ? ISA_ADD : op == T_SUBEQ ? ISA_SUB :
           op == T_OREQ ? ISA_OR : op == T_ANDEQ ? ISA_AND : ISA_XOR;
}

/* Whether `op=` on a name of the state is one atomic instruction: inside a
   function, on a global, which every CPU writes, and on a percpu value, whose
   lane two runs may hold at once unless the host owns its lanes. Else it is
   a load, the operation and a store. */
static int gen_write_atomic(const gen_comp *g, const gen_code *c, const gen_sym *sym)
{
    return c->in_fn && (sym->kind == MOTH_K_GLOBAL || (g->s->flags & MOTH_LANES_OWNED) == 0);
}

/* The atomic of `op=` with the value in `vreg`: as no atomic subtracts, -=
   negates the value and adds it. */
static int gen_atomic_code(gen_comp *g, gen_code *c, int op, int vreg, uint8_t *aop)
{
    *aop = gen_compound_code(op);
    if (*aop != ISA_SUB)
        return 0;
    *aop = ISA_ADD;
    return gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_K | ISA_NEG, vreg, 0, 0, 0));
}

/* `x op= v` on a name of the state by one atomic, v worked out. */
__attribute__((__noinline__)) static int gen_atomic_store(gen_comp *g, gen_code *c, const lang_node *n,
                                                      const gen_sym *sym, gen_val *v)
{
    uint8_t aop;
    int r;

    if (gen_inreg(g, c, v, n) != 0 || gen_atomic_code(g, c, n->op, v->reg, &aop) != 0 ||
        (r = gen_reg(g, c, n)) < 0 || gen_map_addr(g, c, r, sym->kind, sym->idx * 8) != 0 ||
        gen_emit(g, c, GEN_INSN(ISA_STX | ISA_ATOMIC | ISA_DW, r, v->reg, 0, aop)) != 0)
        return -1;
    gen_reg_free(c, r);
    gen_free(c, v);
    return 0;
}

/* `x += e` on a percpu value: the copy of the run's lane, plainly where the
   lane is the run's alone, else by an atomic. */
__attribute__((__noinline__)) static int gen_assign_percpu(gen_comp *g, gen_code *c, const lang_node *n,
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
    if (gen_write_atomic(g, c, sym))
        return gen_atomic_store(g, c, n, sym, &v);
    if ((ra = gen_reg(g, c, n)) < 0 || (rv = gen_reg(g, c, n)) < 0)
        return -1;
    if (gen_map_addr(g, c, ra, sym->kind, sym->idx * 8) != 0 ||
        gen_emit(g, c, GEN_INSN(ISA_LDX | ISA_MEM | ISA_DW, rv, ra, 0, 0)) != 0)
        return -1;
    if (gen_konst(&v) && gen_fits32(v.k)) {
        if (gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_K | gen_compound_code(n->op),
                                    rv, 0, 0, v.k)) != 0)
            return -1;
    } else if (gen_inreg(g, c, &v, n) != 0 ||
               gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_X | gen_compound_code(n->op),
                                       rv, v.reg, 0, 0)) != 0) {
        return -1;
    }
    if (gen_emit(g, c, GEN_INSN(ISA_STX | ISA_MEM | ISA_DW, ra, rv, 0, 0)) != 0)
        return -1;
    gen_free(c, &v);
    gen_reg_free(c, ra);
    gen_reg_free(c, rv);
    return 0;
}

/* `a[i] = e` and `a[i] += e` and the rest on an array of the state, `sym`:
   the index first, then the value. A percpu element only adds, inside a
   function, as a percpu value does. A global's inside a function is
   written as a global is, by an atomic, or by = where the function does not
   read the array; at top level, plainly. */
__attribute__((__noinline__)) static int gen_assign_state(gen_comp *g, gen_code *c, const lang_node *n,
                                                      const gen_sym *sym)
{
    const lang_node *lv = n->a;
    int compound = n->op != T_ASSIGN, r, t;
    uint8_t aop = compound ? gen_compound_code(n->op) : 0;     /* ISA_ADD is 0 */
    gen_val iv, v;

    if (sym->kind == MOTH_K_PERCPU) {
        if (!c->in_fn)
            return gen_fail(g, lv->a, "a percpu value is added to inside a function the host runs");
        if (n->op != T_ADDEQ && n->op != T_SUBEQ)
            return gen_fail(g, lv->a, "a percpu value only adds: += or -=");
    } else if (c->in_fn && n->op == T_ASSIGN) {
        if (gen_mentions(n->b, lv->a))
            return gen_fail(g, lv->a, "another CPU can write it between the read and the write: "
                                      "use += -= |= &= ^=");
        if (gen_touch_global(g, c, sym, 1, lv->a) != 0)
            return -1;
    }
    if (gen_state_index(g, c, lv, sym, &iv) != 0 || gen_expr(g, c, n->b, &v) != 0)
        return -1;
    if (!gen_is_int(v.type))
        return gen_fail_plain(g, n, "an array holds integers");
    if (gen_inreg(g, c, &v, n) != 0 || gen_state_addr(g, c, lv, sym, &iv, &r) != 0)
        return -1;
    if (compound && gen_write_atomic(g, c, sym)) {
        if (gen_atomic_code(g, c, n->op, v.reg, &aop) != 0 ||
            gen_emit(g, c, GEN_INSN(ISA_STX | ISA_ATOMIC | ISA_DW, r, v.reg, 0, aop)) != 0)
            return -1;
    } else {
        if (compound) {
            if ((t = gen_reg(g, c, n)) < 0 ||
                gen_emit(g, c, GEN_INSN(ISA_LDX | ISA_MEM | ISA_DW, t, r, 0, 0)) != 0 ||
                gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_X | aop, t, v.reg, 0, 0)) != 0)
                return -1;
            gen_free(c, &v);
            v.reg = t;
        }
        if (gen_emit(g, c, GEN_INSN(ISA_STX | ISA_MEM | ISA_DW, r, v.reg, 0, 0)) != 0)
            return -1;
    }
    gen_reg_free(c, r);
    gen_free(c, &v);
    return 0;
}

/* `a[i] = e`, and `a[i] += e` and the rest: the element's address is worked
   out once, so what the index does happens once. */
__attribute__((__noinline__)) static int gen_assign_index(gen_comp *g, gen_code *c, const lang_node *n)
{
    const gen_local *l;
    const gen_sym *sym;
    gen_val v;
    int reg, off, base, t;

    if ((sym = gen_state_array(g, c, n->a)) != 0)
        return gen_assign_state(g, c, n, sym);
    if (g->e->what != 0 || gen_index_at(g, c, n->a, &l, &reg, &off) != 0)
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
        if (gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_X | gen_compound_code(n->op),
                                    t, v.reg, 0, 0)) != 0)
            return -1;
        gen_free(c, &v);
        v.known = GEN_AT_RUN;
        v.reg = t;
    }
    if (gen_inreg(g, c, &v, n) != 0 ||
        gen_emit(g, c, GEN_INSN(ISA_STX | ISA_MEM | gen_size_of(l->elem), base, v.reg, off, 0)) != 0)
        return -1;
    gen_free(c, &v);
    if (reg >= 0)
        gen_reg_free(c, reg);
    return 0;
}

/* `g = e` and `g += e` and the rest on a global inside a function the host
   runs: any CPU may run it at once, so only operations that are whole. */
__attribute__((__noinline__)) static int gen_assign_atomic(gen_comp *g, gen_code *c, const lang_node *n,
                                                       const gen_sym *sym, uint8_t type)
{
    const lang_node *lv = n->a;
    gen_val v;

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
    return gen_atomic_store(g, c, n, sym, &v);
}

/* The bytes of the array `l` a list left: element i the constant k[i]
   where i is below n and was not stored as the list ran, `ran[i]`, and zero
   past n, the bytes that round it up to 8 included. A word with no value
   stored is one store, or two of four bytes; one around a value stored is a
   store an element. */
static int gen_array_rest(gen_comp *g, gen_code *c, const gen_local *l, const int64_t *k,
                          const uint8_t *ran, uint32_t n)
{
    uint32_t size = (l->count * l->elem + 7u) & ~7u, per = 8u / l->elem, w, j, i;
    uint64_t mask = l->elem == 8 ? ~0ull : (1ull << (8 * l->elem)) - 1, word, e;
    int holes;

    for (w = 0; w < size; w += 8) {
        word = 0;
        holes = 0;
        for (j = 0; j < per; j++) {
            i = w / l->elem + j;
            if (i < n && ran[i])
                holes = 1;
            else if (i < n)
                word |= ((uint64_t)k[i] & mask) << (8 * l->elem * j);
        }
        if (!holes && gen_fits32((int64_t)word)) {
            if (gen_emit(g, c, GEN_INSN(ISA_ST | ISA_MEM | ISA_DW, GEN_FP, 0, l->slot + (int)w,
                                        (int32_t)word)) != 0)
                return -1;
            continue;
        }
        if (!holes) {
            for (j = 0; j < 2; j++)
                if (gen_emit(g, c, GEN_INSN(ISA_ST | ISA_MEM | ISA_W, GEN_FP, 0, l->slot + (int)w + (int)j * 4,
                                            (int32_t)(uint32_t)(word >> (32 * j)))) != 0)
                    return -1;
            continue;
        }
        /* a word with a value stored in it: its elements narrower than it */
        for (j = 0; j < per; j++) {
            i = w / l->elem + j;
            if (i < n && ran[i])
                continue;
            e = (i < n ? (uint64_t)k[i] : 0) & mask;
            if (gen_emit(g, c, GEN_INSN(ISA_ST | ISA_MEM | gen_size_of(l->elem), GEN_FP, 0,
                                        l->slot + (int)(i * l->elem), (int32_t)(uint32_t)e)) != 0)
                return -1;
        }
    }
    return 0;
}

/* An array filled from a list, `[a, b, …]`, where it is declared or
   assigned: each value evaluated in turn and kept to the array's width, one
   not constant stored as it is made, and then the constants and a zero for
   every element the list leaves, so the array holds the list and nothing of
   what it held before. Into *type, where that is not 0, an s64 when every
   value is one, else a u64. */
__attribute__((__noinline__)) static int gen_array_list(gen_comp *g, gen_code *c, const gen_local *l,
                                                    const lang_node *list, uint8_t *type)
{
    const lang_node *e;
    uint8_t *ran;
    int64_t *k;
    uint32_t i;
    gen_val v;

    if (list->ival > l->count)
        return gen_fail_plain(g, list, "a list longer than the array it fills");
    if ((k = gen_new(g, list, (uint32_t)list->ival * (sizeof(*k) + 1))) == 0)
        return -1;
    ran = (uint8_t *)(k + list->ival);
    if (type != 0)
        *type = MOTH_V_S64;
    for (i = 0, e = list->a; e != 0; i++, e = e->next) {
        if (gen_expr(g, c, e, &v) != 0)
            return -1;
        if (!gen_is_int(v.type))
            return gen_fail_start(g, e, "a list that fills an array holds integers");
        if (v.type == MOTH_V_U64 && type != 0)
            *type = MOTH_V_U64;
        k[i] = v.k;
        ran[i] = !gen_konst(&v);
        if (!ran[i])
            continue;
        if (gen_inreg(g, c, &v, e) != 0 ||
            gen_emit(g, c, GEN_INSN(ISA_STX | ISA_MEM | gen_size_of(l->elem), GEN_FP, v.reg,
                                    l->slot + (int)(i * l->elem), 0)) != 0)
            return -1;
        gen_free(c, &v);
    }
    return gen_array_rest(g, c, l, k, ran, i);
}

/* Whether expression `n` names `name` anywhere a read of it may be, a
   call's else and its block included, where gen_mentions looks only at the
   values that make it: not inside a function literal, which reads no array
   of the code around it. */
static int gen_names(const lang_node *n, const char *name, uint32_t nlen);

/* gen_names of a chain that ends at `n`, from its last operator. */
__attribute__((__noinline__)) static int gen_names_chain(const lang_node *n, const char *name, uint32_t nlen)
{
    const lang_node *d;

    for (; (d = lang_link(n)) != 0; n = d)
        if (gen_names(n->b, name, nlen))
            return 1;
    return gen_names(n->a, name, nlen) || gen_names(n->b, name, nlen);
}

static int gen_names(const lang_node *n, const char *name, uint32_t nlen)
{
    for (; n != 0; n = n->next) {
        if (n->kind == N_FN)
            continue;
        if (n->kind == N_NAME && n->nlen == nlen && lang_same(n->name, name, nlen))
            return 1;
        if (lang_link(n) != 0) {
            if (gen_names_chain(n, name, nlen))
                return 1;
        } else if (gen_names(n->a, name, nlen) || gen_names(n->b, name, nlen) || gen_names(n->c, name, nlen)) {
            return 1;
        }
    }
    return 0;
}

/* A `u8[N]` filled from a string, where it is declared or assigned: the
   string's bytes, and a zero for every byte of the array it leaves, four
   bytes a store and a word of zeros in one. So the array holds the string
   and nothing of what it held before, which is what `==` reads back. */
static int gen_array_fill(gen_comp *g, gen_code *c, const gen_local *l, const lang_node *str)
{
    uint32_t size = (l->count * l->elem + 7u) & ~7u, i, j;

    if (str->kind == N_LIST)
        return gen_array_list(g, c, l, str, 0);
    if (str->kind != N_STRING)
        return gen_fail_start(g, str, "a string or a list fills an array: b = \"…\", a = [1, 2]");
    if (l->elem != 1)
        return gen_fail_plain(g, str, "a string fills an array of u8");
    if (str->nlen > l->count)
        return gen_fail_plain(g, str, "a string longer than the array it fills");
    for (i = 0; i < size; i += 8) {
        uint32_t w[2] = { 0, 0 };

        for (j = 0; j < 8; j++)
            if (i + j < str->nlen)
                w[j / 4] |= (uint32_t)(uint8_t)str->name[i + j] << (8 * (j % 4));
        if (w[0] == 0 && w[1] == 0) {
            if (gen_emit(g, c, GEN_INSN(ISA_ST | ISA_MEM | ISA_DW, GEN_FP, 0,
                                        l->slot + (int)i, 0)) != 0)
                return -1;
            continue;
        }
        for (j = 0; j < 2; j++)
            if (gen_emit(g, c, GEN_INSN(ISA_ST | ISA_MEM | ISA_W, GEN_FP, 0,
                                        l->slot + (int)i + (int)j * 4, w[j])) != 0)
                return -1;
    }
    return 0;
}

/* What the name `lv` assigned to is: a let of this code into `*l`, or a name
   of the state into `*sym`, the other 0; anything else is refused. */
__attribute__((__noinline__)) static int gen_assign_target(gen_comp *g, gen_code *c, const lang_node *lv,
                                                       gen_local **l, gen_sym **sym)
{
    gen_meaning m;

    switch (gen_name_of(g, c, lv, &m)) {
    case GEN_NAME_CTX:
        return gen_fail(g, lv, "the context is read only");
    case GEN_NAME_LOCAL:
        if (m.l->fixed)
            return gen_fail(g, lv, "a loop's own name is read, not assigned");
        break;
    case GEN_NAME_OUTER:
        return gen_fail(g, lv, GEN_CAP_WRITE);
    case GEN_NAME_SYM:
        break;
    case GEN_NAME_CONST:
        return gen_fail(g, lv, "a constant is not assigned");
    case GEN_NAME_HIDDEN:
        return gen_fail(g, lv, GEN_NO_CTX);
    default:
        return gen_fail(g, lv, "no such name");
    }
    *l = m.l;
    *sym = m.sym;
    return 0;
}

__attribute__((__noinline__)) static int gen_assign(gen_comp *g, gen_code *c, const lang_node *n)
{
    const lang_node *lv = n->a;
    gen_local *l;
    gen_sym *sym;
    gen_val v, old;
    uint8_t type;

    if (lv->kind == N_DOT) {
        int what = gen_name_of(g, c, lv->a, 0);

        if (what == GEN_NAME_CTX)
            return gen_fail(g, lv, "the context is read only");
        if (what == GEN_NAME_HIDDEN)
            return gen_fail(g, lv->a, GEN_NO_CTX);
    }
    if (lv->kind == N_INDEX)
        return gen_assign_index(g, c, n);
    if (lv->kind != N_NAME)
        return gen_fail_plain(g, lv, "only a name is assigned to");
    if (gen_assign_target(g, c, lv, &l, &sym) != 0)
        return -1;
    if (sym != 0 && sym->count != 0)
        return gen_fail(g, lv, "an array of the state is written an element at a time: name[i] = e");
    if (sym != 0 && sym->kind == MOTH_K_PERCPU)
        return gen_assign_percpu(g, c, n, sym);
    type = l != 0 ? l->type : sym->type;
    if (n->op != T_ASSIGN && !gen_is_int(type))
        return gen_fail(g, lv, "+= and the rest take an integer");
    if (l != 0 && gen_array_width(type) != 0) {
        if (n->b->kind == N_LIST && gen_names(n->b, lv->name, lv->nlen))
            return gen_fail_start(g, n->b, "a list that fills an array reads it, which it changes: "
                                           "read what it needs into a let first");
        return gen_array_fill(g, c, l, n->b);
    }

    if (sym != 0 && gen_write_atomic(g, c, sym))      /* a global, here */
        return gen_assign_atomic(g, c, n, sym, type);

    if (gen_expr(g, c, n->b, &v) != 0)
        return -1;
    if (!gen_compatible(type, v.type))
        return gen_fail_plain(g, n, "a value of the wrong type");
    if (n->op != T_ASSIGN) {
        if (gen_expr(g, c, lv, &old) != 0 || gen_inreg(g, c, &v, n) != 0)
            return -1;
        if (gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_X | gen_compound_code(n->op),
                                    old.reg, v.reg, 0, 0)) != 0)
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
   zeroed: a slot given back by a call may hold what was spilled there. A
   string after `=` is what it holds instead. */
/* A `let` of an array: `let a: w[N]`, zeros, or filled from a string or a
   list; or `let a = [a, b, …]`, of u64 or s64 as its values are, and as
   many as the list has. */
__attribute__((__noinline__)) static int gen_let_array(gen_comp *g, gen_code *c, const lang_node *n)
{
    const lang_node *list = n->type == MOTH_V_VOID ? n->a : 0;
    uint32_t count, elem = list != 0 ? 8u : n->elem, size;
    uint8_t type;
    gen_local *l;
    int slot;

    if (list != 0)
        count = (uint32_t)list->ival;
    else if (gen_count_of(g, c, n, &count) != 0)
        return -1;
    size = (count * elem + 7u) & ~7u;
    if (size > LANG_MAX_BYTES)
        return gen_fail_plain(g, list, "a list of more than 32 values is past what an array of u64 "
                                       "holds: name a narrower one, let a: u8[N] = [...]");
    if ((slot = gen_held(c, size)) == 0)
        return gen_fail(g, n, "a program's values past its 512-byte stack");
    if ((l = gen_new(g, n, sizeof(*l))) == 0)
        return -1;
    l->name = n->name;
    l->nlen = n->nlen;
    l->type = MOTH_P_U8_ARRAY;
    l->count = count;
    l->elem = (uint8_t)elem;
    l->esign = n->esign;
    l->slot = slot;
    if (list != 0) {
        if (gen_array_list(g, c, l, list, &type) != 0)
            return -1;
        l->esign = type == MOTH_V_S64;
    } else if (n->a != 0) {
        if (gen_array_fill(g, c, l, n->a) != 0)
            return -1;
    } else if (gen_array_rest(g, c, l, 0, 0, 0) != 0) {
        return -1;
    }
    l->next = c->locals;
    c->locals = l;
    return 0;
}

__attribute__((__noinline__)) static int gen_let(gen_comp *g, gen_code *c, const lang_node *n)
{
    gen_local *l;
    gen_val v;

    if (gen_local_find(c, n->name, n->nlen) != 0)
        return gen_fail(g, n, "a let by this name is already in scope");
    if (gen_array_width(n->type) != 0 || (n->type == MOTH_V_VOID && n->a != 0 && n->a->kind == N_LIST))
        return gen_let_array(g, c, n);
    if (gen_expr(g, c, n->a, &v) != 0)
        return -1;
    if (v.type == MOTH_V_VOID)
        return gen_fail(g, n, "a let needs a value");
    if (n->type != MOTH_V_VOID && !gen_compatible(n->type, v.type))
        return gen_fail(g, n, "a value of another type than the let says");
    if ((l = gen_new(g, n, sizeof(*l))) == 0)
        return -1;
    l->name = n->name;
    l->nlen = n->nlen;
    l->type = n->type != MOTH_V_VOID ? n->type : v.type;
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

    if (gen_const_find(g, n->name, n->nlen, 0))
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

/* A slot of a kind's table: the next the table never gave, or once it has
   given them all, one whose count is 0, which no name and no chunk holds and
   the commit clears; else a refusal naming the name that does not fit. A
   slot found free stays free while this chunk compiles: only a compile, and
   a forget, which the host keeps apart from it, add to a count. */
static int gen_state_slot(gen_comp *g, const lang_node *n, uint8_t kind, uint32_t want, uint32_t *idx)
{
    moth_state *s = g->s;
    uint32_t fresh = s->used[kind] + g->nfresh[kind], at, i;

    if (want <= s->cap[kind] - fresh && fresh <= s->cap[kind]) {
        g->nfresh[kind] += want;
        *idx = fresh;
        return 0;
    }
    /* `want` slots one after another that nothing holds, past those this
       chunk has taken or passed over */
    for (at = g->reuse[kind]; want <= s->used[kind] - at && at <= s->used[kind]; at = i + 1) {
        for (i = at; i < at + want; i++)
            if (__atomic_load_n(&s->refs[gen_ref(s, kind, i)], __ATOMIC_ACQUIRE) != 0)
                break;
        if (i == at + want) {
            *idx = at;
            g->reuse[kind] = at + want;
            return 0;
        }
    }
    return gen_fail(g, n, kind == MOTH_K_GLOBAL ? "the state holds no more globals"
                                                : "the state holds no more percpu values");
}

/* A name of the state the chunk declares first, of `kind` and `type`: a
   slot of its map, and counted among what the chunk adds. 0 if refused, or
   if looking the name up already was. */
static gen_sym *gen_sym_new(gen_comp *g, const lang_node *n, uint8_t kind, uint8_t type, uint32_t count)
{
    gen_sym *sym;

    if (g->e->what != 0 || (sym = gen_new(g, n, sizeof(*sym))) == 0 ||
        gen_state_slot(g, n, kind, count != 0 ? count : 1, &sym->idx) != 0)
        return 0;
    sym->name = n->name;
    sym->nlen = n->nlen;
    sym->kind = kind;
    sym->type = type;
    sym->count = (uint16_t)count;
    sym->added = 1;
    sym->seq = (uint16_t)g->ndecl[kind]++;
    sym->next = g->syms;
    g->syms = sym;
    return sym;
}

/* An array the state is to hold: its count, and its element's type. */
static int gen_array_shape(gen_comp *g, gen_code *c, const lang_node *n, uint32_t *count, uint8_t *type)
{
    if (n->type != MOTH_P_U8_ARRAY)
        return 0;
    *type = n->esign ? MOTH_V_S64 : MOTH_V_U64;
    return gen_count_of(g, c, n, count);
}

__attribute__((__noinline__)) static int gen_global_decl(gen_comp *g, gen_code *c, const lang_node *n)
{
    gen_sym *sym;
    gen_val v;
    uint32_t count = 0;
    uint8_t type = n->type;

    if (gen_name_check(g, n, MOTH_K_GLOBAL) != 0 || gen_array_shape(g, c, n, &count, &type) != 0)
        return -1;
    /* its own initializer reads what the state holds, or cannot name it */
    if (n->a != 0) {
        if (gen_expr(g, c, n->a, &v) != 0)
            return -1;
        if (v.type == MOTH_V_VOID)
            return gen_fail(g, n, "a global needs a value");
        if (type != MOTH_V_VOID && !gen_compatible(type, v.type))
            return gen_fail(g, n, "a value of another type than the global says");
        if (type == MOTH_V_VOID)
            type = v.type;
    }
    if ((sym = gen_sym_of(g, n->name, n->nlen, MOTH_K_GLOBAL)) != 0) {
        if (sym->count != count ||
            (sym->type != type && !(n->type == MOTH_V_VOID && gen_compatible(sym->type, type))))
            return gen_fail(g, n, "the state has this global with another type");
    } else if ((sym = gen_sym_new(g, n, MOTH_K_GLOBAL, type, count)) == 0) {
        return -1;
    }
    sym->declared = 1;
    return n->a != 0 ? gen_store_global(g, c, sym, &v, n) : 0;
}

/* `const name = e` at top level: the chunk's own, as a function with a name
   is, and in one namespace with the same. Its value is worked out here, so
   the name is no more than the value written again, and nothing runs. */
__attribute__((__noinline__)) static int gen_const_decl(gen_comp *g, gen_code *c, const lang_node *n)
{
    gen_const *k;
    gen_val v;

    if (gen_const_find(g, n->name, n->nlen, 0) != 0)
        return gen_fail(g, n, "a declaration by the name of a constant");
    if (gen_fn_find(g, n->name, n->nlen) != 0)
        return gen_fail(g, n, "a function by this name is already in the chunk");
    if (gen_sym_find(g, n->name, n->nlen) != 0)
        return gen_fail(g, n, "a declaration by the name of a value in the state");
    if (g->e->what != 0 || gen_const_value(g, c, n->a, &v) != 0)
        return -1;
    if (v.known != GEN_AT_COMPILE)
        return gen_fail(g, n, "a constant is worked out as the chunk compiles: an integer, true or false, "
                              "or an expression of integers and constants");
    if (n->type != MOTH_V_VOID && !gen_compatible(n->type, v.type))
        return gen_fail(g, n, "a value of another type than the constant says");
    if ((k = gen_new(g, n, sizeof(*k))) == 0)
        return -1;
    k->name = n->name;
    k->nlen = n->nlen;
    k->type = n->type != MOTH_V_VOID ? n->type : v.type;
    k->k = v.k;
    k->next = g->consts;
    g->consts = k;
    return 0;
}

/* `fn name(p: T, …) -> T …` at top level: the chunk's own, which its code
   from here on may call. One namespace with the state's names, the
   provider's functions and its constants. It is not in the state, so a
   later chunk does not see it. */
__attribute__((__noinline__)) static int gen_fn_decl(gen_comp *g, const lang_node *n)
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
    if (gen_builtin(n->name, n->nlen, 0, 0) != GEN_BUILTIN_NONE)
        return gen_fail(g, n, "a declaration by the name of one of the language's own functions, "
                              "which a call by the name reaches first");
    if (gen_const_find(g, n->name, n->nlen, 0))
        return gen_fail(g, n, "a declaration by the name of a constant");
    if (gen_hostfn_find(g, &as_name) != 0)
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
    if ((f = gen_new(g, n, sizeof(*f))) == 0)
        return -1;
    f->name = n->name;
    f->nlen = n->nlen;
    f->node = n;
    f->inline_ok = gen_small(n->b, GEN_INLINE_NODES) >= 0;
    f->next = g->fns;
    g->fns = f;
    return 0;
}

__attribute__((__noinline__)) static int gen_percpu_decl(gen_comp *g, gen_code *c, const lang_node *n)
{
    gen_sym *sym;
    uint32_t count = 0;
    uint8_t type = n->type;

    if (gen_name_check(g, n, MOTH_K_PERCPU) != 0 || gen_array_shape(g, c, n, &count, &type) != 0)
        return -1;
    if ((sym = gen_sym_of(g, n->name, n->nlen, MOTH_K_PERCPU)) != 0) {
        if (sym->type != type || sym->count != count)
            return gen_fail(g, n, "the state has this percpu value with another type");
    } else if ((sym = gen_sym_new(g, n, MOTH_K_PERCPU, type, count)) == 0) {
        return -1;
    }
    sym->declared = 1;
    return 0;
}

/* `return e`, or `return` with `e` 0: refused at `at`. */
int gen_return(gen_comp *g, gen_code *c, const lang_node *at, const lang_node *e)
{
    gen_val v;

    if (e == 0) {
        if (c->answer != MOTH_V_VOID)
            return gen_fail_plain(g, at, "a return with no value where another returns one");
        c->returns_void = 1;
        if (gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_K | ISA_MOV, 0, 0, 0, 0)) != 0)
            return -1;
        return gen_jump(g, c, ISA_JMP | ISA_JA, -1, -1, 0, c->exit);
    }
    if (gen_expr(g, c, e, &v) != 0)
        return -1;
    if (v.type == MOTH_V_VOID || c->returns_void ||
        (c->answer != MOTH_V_VOID && !gen_compatible(c->answer, v.type)))
        return gen_fail_plain(g, at, "a return of another type than this function's other returns");
    if (c->answer == MOTH_V_VOID)
        c->answer = v.type;
    if (gen_konst(&v)) {
        if (gen_mov_k(g, c, 0, v.k) != 0)
            return -1;
    } else if (v.reg != 0 && gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_X | ISA_MOV, 0, v.reg, 0, 0)) != 0) {
        return -1;
    }
    gen_free(c, &v);
    return gen_jump(g, c, ISA_JMP | ISA_JA, -1, -1, 0, c->exit);
}

int gen_stmt(gen_comp *g, gen_code *c, const lang_node *n)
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
        return gen_percpu_decl(g, c, n);
    case N_CONST:
        if (c->in_fn)
            return gen_fail(g, n, "a constant is declared at top level");
        return gen_const_decl(g, c, n);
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
        return gen_return(g, c, n, n->a);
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

int gen_block(gen_comp *g, gen_code *c, const lang_node *b)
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

