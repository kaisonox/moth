/* SPDX-License-Identifier: GPL-2.0-only */
/* The code generator's expressions, and conditions as jumps. gen_int.h says
   how its files divide. */
#include "gen_int.h"

/* Ends the run here with `code`, whatever the registers hold, and keeps the
   place of `at` for moth_chunk_where. The load does not know the helper never
   returns, so what follows is code it walks and counts, and no run reaches. */
static int gen_fault_now(gen_comp *g, gen_code *c, int32_t code, const lang_node *at)
{
    if (gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_K | ISA_MOV, 1, 0, 0, code)) != 0 ||
        gen_fault_at(g, c, at) != 0)
        return -1;
    return gen_emit(g, c, GEN_INSN(ISA_JMP | ISA_CALL, 0, 0, 0, LANG_H_FAULT));
}

/* Ends the run with MOTH_LANG_RANGE, placed at `at`, unless `reg` is below
   `count`, read as unsigned, so a negative index is past it too. */
static int gen_range_check(gen_comp *g, gen_code *c, int reg, uint32_t count, const lang_node *at)
{
    if (gen_emit(g, c, GEN_INSN(ISA_JMP | ISA_K | ISA_JLT, reg, 0, 2, (int32_t)count)) != 0)
        return -1;
    return gen_fault_now(g, c, MOTH_LANG_RANGE, at);
}

/* Inside a function, a global read and also set with `=` is a read and a
   write another CPU can come between. */
int gen_touch_global(gen_comp *g, gen_code *c, const gen_sym *sym, int set, const lang_node *at)
{
    gen_touch *t;

    if (!c->in_fn)
        return 0;
    c = c->prog;                /* a function compiled for a program touches what it does */
    for (t = c->touched; t != 0 && t->sym != sym; t = t->next)
        ;
    if (t == 0) {
        if ((t = gen_new(g, at, sizeof(*t))) == 0)
            return -1;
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

/* `l`, a let of the code around the literal `c` is, as a name it captures,
   of which it may have GEN_MAX_CAPS however its loops compile: its place in
   `caps` into *i, and, if not a constant, its value's in the block into *b. */
static int gen_cap_name(gen_comp *g, gen_code *c, const lang_node *n, const gen_local *l,
                        uint32_t *i, uint32_t *b)
{
    if (gen_array_width(l->type) != 0)
        return gen_fail(g, n, GEN_CAP_ARRAY);
    for (*i = *b = 0; *i < c->ncap && c->caps[*i].l != l; ++*i)
        *b += !c->caps[*i].l->konst;
    if (*i == c->ncap) {
        if (*i == GEN_MAX_CAPS)
            return gen_fail(g, n, "a function captures at most 8 names: a global holds more");
        if (c->caps == 0 && (c->caps = gen_new(g, n, GEN_MAX_CAPS * sizeof(*c->caps))) == 0)
            return -1;
        c->caps[*i].l = l;
        c->caps[*i].reads = 0;
        c->ncap++;
        c->nblock += !l->konst;
    }
    return 0;
}

/* `l`, a let of the code around the literal `c` is, read in it: a constant
   where that code knows one, the name of a loop in a copy of it that is
   unrolled; else a value of the literal's block, from the slot it is copied
   to as the literal starts, which gen_cap_entry gives the read. */
__attribute__((__noinline__)) static int gen_capture(gen_comp *g, gen_code *c, const lang_node *n,
                                                 const gen_local *l, gen_val *v)
{
    gen_capread *rd;
    uint32_t i, b;

    if (gen_cap_name(g, c, n, l, &i, &b) != 0)
        return -1;
    v->type = l->type;
    if (l->konst) {
        v->known = GEN_AT_COPY;
        v->k = l->k;
        v->reg = GEN_NOREG;
        return 0;
    }
    if ((rd = gen_new(g, n, sizeof(*rd))) == 0 || (v->reg = gen_reg(g, c, n)) < 0)
        return -1;
    rd->pc = c->n;
    rd->next = c->caps[i].reads;
    c->caps[i].reads = rd;
    v->known = GEN_AT_TAKE;
    v->k = 8 * (int64_t)b;
    return gen_emit(g, c, GEN_INSN(ISA_LDX | ISA_MEM | ISA_DW, v->reg, GEN_FP, 0, 0));
}

__attribute__((__noinline__)) static int gen_name(gen_comp *g, gen_code *c, const lang_node *n, gen_val *v)
{
    gen_meaning m;
    gen_sym *sym;

    switch (gen_name_of(g, c, n, &m)) {
    case GEN_NAME_CTX:
        return gen_fail(g, n, "the context is not a value: read one of its fields");
    case GEN_NAME_LOCAL:
        if (gen_array_width(m.l->type) != 0)
            return gen_fail(g, n, "an array is indexed, compared with a string, or passed to a host function");
        if (m.l->konst) {
            v->known = GEN_AT_COPY;
            v->k = m.l->k;
            v->type = m.l->type;
            v->reg = GEN_NOREG;
            return 0;
        }
        if ((v->reg = gen_reg(g, c, n)) < 0)
            return -1;
        v->known = GEN_AT_RUN;
        v->type = m.l->type;
        return gen_emit(g, c, GEN_INSN(ISA_LDX | ISA_MEM | ISA_DW, v->reg, GEN_FP, m.l->slot, 0));
    case GEN_NAME_OUTER:
        return gen_capture(g, c, n, m.l, v);
    case GEN_NAME_SYM:
        sym = m.sym;
        if (sym->count != 0)
            return gen_fail(g, n, "an array of the state is read an element at a time: name[i]");
        if (sym->kind == MOTH_K_PERCPU) {
            gen_val slot;

            if (c->in_fn)
                return gen_fail(g, n, "a percpu value is read summed at top level; "
                                      "inside a function, lane(x) reads this lane's copy");
            slot.known = GEN_AT_COMPILE;
            slot.k = sym->idx;
            slot.type = MOTH_V_U64;
            return gen_call_helper(g, c, LANG_H_SUM, &slot, 1, sym->type, v, n, 0);
        }
        if (gen_touch_global(g, c, sym, 0, n) != 0)
            return -1;
        if ((v->reg = gen_reg(g, c, n)) < 0 || gen_map_addr(g, c, v->reg, sym->kind, sym->idx * 8) != 0)
            return -1;
        v->known = GEN_AT_RUN;
        v->type = sym->type;
        return gen_emit(g, c, GEN_INSN(ISA_LDX | ISA_MEM | ISA_DW, v->reg, v->reg, 0, 0));
    case GEN_NAME_CONST:
        v->known = GEN_AT_COMPILE;
        v->k = m.k->value;
        v->type = MOTH_V_S64;
        v->reg = GEN_NOREG;
        return 0;
    case GEN_NAME_HIDDEN:
        return gen_fail(g, n, GEN_NO_CTX);
    default:
        return gen_fail(g, n, "no such name");
    }
}

/* Folds two constants the way the instructions would compute them; 1 when
   it did. A divisor of 0 never comes here: gen_arith decides what it does. */
__attribute__((__noinline__)) static int gen_fold(const lang_node *n, gen_val *a, const gen_val *b)
{
    uint64_t x = (uint64_t)a->k, y = (uint64_t)b->k, r;
    int sg = a->type == MOTH_V_S64;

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

uint8_t gen_size_of(uint8_t elem)
{
    return elem == 8 ? ISA_DW : elem == 4 ? ISA_W : elem == 2 ? ISA_H : ISA_B;
}

/* The load an element needs: a narrow signed one extends its sign. */
uint8_t gen_elem_load(const gen_local *l)
{
    return (uint8_t)(ISA_LDX | (l->esign && l->elem < 8 ? ISA_MEMSX : ISA_MEM) | gen_size_of(l->elem));
}

/* *iv, the value of `idx`, as an index of `count` elements that lie `in`
   (GEN_IN_*): a constant inside them, which an address takes as an offset;
   or a value in a register, which the run tests against the count, read as
   unsigned, so a negative one is past it too. A constant past them is
   refused at `at`, unless only a copy of an unrolled loop knows it: that
   copy ends the run there, as the loop the VM repeats would, and *iv is 0,
   the element no run reaches. A name that is never as large as the count,
   a loop's own the VM repeats, is not tested. Every array is indexed
   through it. */
int gen_index_check(gen_comp *g, gen_code *c, uint8_t in, uint32_t count, const lang_node *at,
                    const lang_node *idx, gen_val *iv)
{
    gen_meaning m;

    if (!gen_is_int(iv->type))
        return gen_fail_plain(g, idx, "an index is an integer");
    if (gen_konst(iv)) {
        if ((uint64_t)iv->k < count)
            return 0;
        if (iv->known == GEN_AT_COMPILE)
            return in == GEN_IN_CTX ? gen_fail(g, at, "an index outside the field's count")
                                    : gen_fail_plain(g, at, "an index outside the array");
        iv->k = 0;
        return gen_fault_now(g, c, MOTH_LANG_RANGE, at);
    }
    /* a name every value of which lies inside, as a loop's own can: no test */
    if (idx->kind == N_NAME && gen_name_of(g, c, idx, &m) == GEN_NAME_LOCAL &&
        m.l->below != 0 && m.l->below <= count)
        return 0;
    return gen_inreg(g, c, iv, at) != 0 ? -1 : gen_range_check(g, c, iv->reg, count, at);
}

/* Why `n`, a[i], indexes no array of a let: one a literal would capture is
   not one it may. */
__attribute__((__noinline__)) static int gen_index_refused(gen_comp *g, gen_code *c, const lang_node *n)
{
    gen_meaning m;

    if (gen_name_of(g, c, n->a, &m) == GEN_NAME_OUTER && gen_array_width(m.l->type) != 0)
        return gen_fail(g, n->a, GEN_CAP_ARRAY);
    return gen_fail_plain(g, n, "an array of a let is indexed, by name: a let a: w[N]");
}

/* Where `a[i]` is: `*reg` a register holding its address, or -1 and `*off`
   an offset off the frame when the index is a constant, read as
   gen_index_check says. */
__attribute__((__noinline__)) int gen_index_at(gen_comp *g, gen_code *c, const lang_node *n,
                                           const gen_local **out, int *reg, int *off)
{
    const lang_node *an = n->a;
    const gen_local *l;
    gen_val iv;
    int r;

    if (an->kind != N_NAME || (l = gen_local_find(c, an->name, an->nlen)) == 0 ||
        gen_array_width(l->type) == 0)
        return gen_index_refused(g, c, n);
    *out = l;
    if (gen_expr(g, c, n->b, &iv) != 0 ||
        gen_index_check(g, c, GEN_IN_STACK, l->count, n, n->b, &iv) != 0)
        return -1;
    if (gen_konst(&iv)) {
        *reg = -1;
        *off = l->slot + (int)(iv.k * (int64_t)l->elem);
        return 0;
    }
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
/* The array of the state `n`, a[i], indexes, when it is one: 0 if not. */
__attribute__((__noinline__)) gen_sym *gen_state_array(gen_comp *g, gen_code *c, const lang_node *n)
{
    gen_meaning m;

    if (n->a->kind != N_NAME || gen_name_of(g, c, n->a, &m) != GEN_NAME_SYM || m.sym->count == 0)
        return 0;
    return m.sym;
}

/* The index of `n`, an element of the array of the state `sym`, into *iv,
   as gen_index_check reads it: a constant a load proves, or a value. */
int gen_state_index(gen_comp *g, gen_code *c, const lang_node *n, const gen_sym *sym, gen_val *iv)
{
    if (gen_expr(g, c, n->b, iv) != 0)
        return -1;
    return gen_index_check(g, c, GEN_IN_STATE, sym->count, n, n->b, iv);
}

/* The address of element *iv of `sym`, this CPU's for a percpu one, into a
   register of its own, *r; the index's register is given back. */
int gen_state_addr(gen_comp *g, gen_code *c, const lang_node *n, const gen_sym *sym, gen_val *iv, int *r)
{
    if ((*r = gen_reg(g, c, n)) < 0)
        return -1;
    if (gen_konst(iv))
        return gen_map_addr(g, c, *r, sym->kind, (sym->idx + (uint32_t)iv->k) * 8);
    if (gen_map_addr(g, c, *r, sym->kind, sym->idx * 8) != 0 ||
        gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_K | ISA_LSH, iv->reg, 0, 0, 3)) != 0 ||
        gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_X | ISA_ADD, *r, iv->reg, 0, 0)) != 0)
        return -1;
    gen_free(c, iv);
    return 0;
}

/* `a[i]` of an array of the state: a global's element, or at top level a
   percpu one's, summed over every CPU. */
__attribute__((__noinline__)) static int gen_state_read(gen_comp *g, gen_code *c, const lang_node *n,
                                                    const gen_sym *sym, gen_val *v)
{
    gen_val iv;
    int r;

    if (sym->kind == MOTH_K_PERCPU && c->in_fn)
        return gen_fail(g, n->a, "a percpu value is read summed at top level; "
                                 "inside a function, lane(h[i]) reads this lane's copy");
    if (sym->kind == MOTH_K_GLOBAL && gen_touch_global(g, c, sym, 0, n->a) != 0)
        return -1;
    if (gen_state_index(g, c, n, sym, &iv) != 0)
        return -1;
    if (sym->kind == MOTH_K_PERCPU) {   /* the slot, for the sum */
        if (gen_konst(&iv))
            iv.k += sym->idx;
        else if (gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_K | ISA_ADD, iv.reg, 0, 0, (int32_t)sym->idx)) != 0)
            return -1;
        iv.type = MOTH_V_U64;
        return gen_call_helper(g, c, LANG_H_SUM, &iv, 1, sym->type, v, n, 0);
    }
    if (gen_state_addr(g, c, n, sym, &iv, &r) != 0 ||
        gen_emit(g, c, GEN_INSN(ISA_LDX | ISA_MEM | ISA_DW, r, r, 0, 0)) != 0)
        return -1;
    v->known = GEN_AT_RUN;
    v->reg = r;
    v->type = sym->type;
    return 0;
}

__attribute__((__noinline__)) static int gen_index(gen_comp *g, gen_code *c, const lang_node *n, gen_val *v)
{
    const gen_local *l;
    const gen_sym *sym;
    int reg, off, dst;

    if ((sym = gen_state_array(g, c, n)) != 0)
        return gen_state_read(g, c, n, sym, v);
    if (g->e->what != 0 || gen_index_at(g, c, n, &l, &reg, &off) != 0)
        return -1;
    if (reg >= 0) {
        dst = reg;                      /* the address is done with: its register holds the value */
    } else if ((dst = gen_reg(g, c, n)) < 0) {
        return -1;
    }
    if (gen_emit(g, c, GEN_INSN(gen_elem_load(l), dst, reg < 0 ? GEN_FP : reg, off, 0)) != 0)
        return -1;
    v->known = GEN_AT_RUN;
    v->reg = dst;
    v->type = l->esign ? MOTH_V_S64 : MOTH_V_U64;
    return 0;
}

/* A divisor that is 0 ends the run with MOTH_LANG_DIV0, placed at `at`. */
static int gen_div_check(gen_comp *g, gen_code *c, int reg, const lang_node *at)
{
    if (gen_emit(g, c, GEN_INSN(ISA_JMP | ISA_K | ISA_JNE, reg, 0, 2, 0)) != 0)
        return -1;
    return gen_fault_now(g, c, MOTH_LANG_DIV0, at);
}

/* `*v`, the value of `n`'s first operand, made `n`'s with `b`, its second's.
   It recurses into nothing, so the frame of a chain's walk stays small. */
__attribute__((__noinline__)) static int gen_arith_op(gen_comp *g, gen_code *c, const lang_node *n,
                                                  gen_val *v, gen_val *b)
{
    uint8_t code;
    int sg;

    if (!gen_is_int(v->type) || !gen_is_int(b->type))
        return gen_fail_plain(g, n, "arithmetic on something not an integer");
    v->type = (n->op == T_SHL || n->op == T_SHR) ? v->type : gen_arith_type(v->type, b->type);
    sg = v->type == MOTH_V_S64;
    /* a divisor of 0 that only this copy of an unrolled loop knows ends the
       run where it runs, as the loop the VM repeats would; any other is refused */
    if ((n->op == T_SLASH || n->op == T_PERCENT) && gen_konst(b) && b->k == 0) {
        if (b->known == GEN_AT_COMPILE)
            return gen_fail_plain(g, n, "a division by a constant 0");
        gen_free(c, v);
        v->known = GEN_AT_COPY;
        v->k = 0;                       /* what no run reaches */
        return gen_fault_now(g, c, MOTH_LANG_DIV0, n);
    }
    if (gen_konst(v) && gen_konst(b) && gen_fold(n, v, b)) {
        if (b->known > v->known)
            v->known = b->known;
        return 0;
    }
    code = gen_alu_code(n->op);
    if (n->op == T_SHR && sg)
        code = ISA_ARSH;
    if (gen_inreg(g, c, v, n) != 0)
        return -1;
    v->known = GEN_AT_RUN;
    if (gen_konst(b) && gen_fits32(b->k) &&
        !((n->op == T_SHL || n->op == T_SHR) && (b->k < 0 || b->k > 63))) {
        return gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_K | code, v->reg, 0,
                                       (sg && (n->op == T_SLASH || n->op == T_PERCENT)) ? 1 : 0, b->k));
    }
    if (gen_inreg(g, c, b, n) != 0)
        return -1;
    if ((n->op == T_SLASH || n->op == T_PERCENT) && gen_div_check(g, c, b->reg, n) != 0)
        return -1;
    if (gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_X | code, v->reg, b->reg,
                                (sg && (n->op == T_SLASH || n->op == T_PERCENT)) ? 1 : 0, 0)) != 0)
        return -1;
    gen_free(c, b);
    return 0;
}

/* An operator, the last of its chain: the chain's first operand, then each
   operator in turn, from the first to `n`. */
static int gen_arith(gen_comp *g, gen_code *c, const lang_node *n, gen_val *v)
{
    const lang_node *m = n, *d;
    gen_val b;

    while ((d = lang_link(m)) != 0)
        m = d;
    if (gen_expr(g, c, m->a, v) != 0)
        return -1;
    for (;; m = m->up) {
        if (gen_expr(g, c, m->b, &b) != 0 || gen_arith_op(g, c, m, v, &b) != 0)
            return -1;
        if (m == n)
            return 0;
    }
}

/* A condition's value as 0 or 1. */
int gen_bool_value(gen_comp *g, gen_code *c, const lang_node *n, gen_val *v)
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
    v->known = GEN_AT_RUN;
    v->type = MOTH_V_BOOL;
    return 0;
}

uint32_t gen_field_width(uint8_t type, int *sg)
{
    uint8_t t = (uint8_t)(type & ~MOTH_BE);

    *sg = t == MOTH_W_S8 || t == MOTH_W_S16 || t == MOTH_W_S32 || t == MOTH_V_S64;
    if (t == MOTH_W_U8 || t == MOTH_W_S8)
        return 1;
    if (t == MOTH_W_U16 || t == MOTH_W_S16)
        return 2;
    if (t == MOTH_W_U32 || t == MOTH_W_S32)
        return 4;
    return t == MOTH_V_U64 || t == MOTH_V_S64 ? 8 : 0;
}

/* The field of the context `n`, a dot, names; or 0, refused. A field is
   read only where it lies inside its record, every element of it, and
   where a load's offset reaches its last element. */
static const moth_field *gen_ctx_field(gen_comp *g, gen_code *c, const lang_node *n)
{
    const moth_field *f = 0;
    uint32_t i, w, end;
    int sg;

    for (i = 0; i < c->ctx->nfields; i++)
        if (lang_eq(n->name, n->nlen, c->ctx->fields[i].name))
            f = &c->ctx->fields[i];
    if (f == 0) {
        gen_fail(g, n, "the context has no such field");
        return 0;
    }
    if ((w = gen_field_width(f->type, &sg)) == 0) {
        gen_fail(g, n, "the host declared this field with a type no field has");
        return 0;
    }
    end = f->off + w * (f->count != 0 ? f->count : 1);
    if (end > c->ctx->size) {
        gen_fail(g, n, "the host declared this field past its context's size");
        return 0;
    }
    if (end > 32768) {
        gen_fail(g, n, "the host declared this field past the 32 KiB a load of the context reaches");
        return 0;
    }
    return f;
}

/* A field into `dst`, from `base` plus `off`: its width, turned from
   big-endian when it is stored so, and widened as its sign says. */
__attribute__((__noinline__)) static int gen_field_load(gen_comp *g, gen_code *c, const moth_field *f,
                                                    int dst, int base, int off, gen_val *v)
{
    int sg;
    uint32_t w = gen_field_width(f->type, &sg);
    int swap = (f->type & MOTH_BE) && w > 1, sx = sg && w < 8;

    v->type = sg ? MOTH_V_S64 : MOTH_V_U64;
    v->reg = dst;
    if (gen_emit(g, c, GEN_INSN(ISA_LDX | (sx && !swap ? ISA_MEMSX : ISA_MEM) | gen_size_of((uint8_t)w),
                                dst, base, off, 0)) != 0)
        return -1;
    if (swap && gen_emit(g, c, GEN_INSN(ISA_ALU | ISA_X | ISA_END, dst, 0, 0, 8 * w)) != 0)
        return -1;
    if (swap && sx && gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_X | ISA_MOV, dst, dst, 8 * w, 0)) != 0)
        return -1;
    return 0;
}

/* `e.field(i)`: a field of the context that takes an index. */
__attribute__((__noinline__)) int gen_ctx_index(gen_comp *g, gen_code *c, const lang_node *n, gen_val *v)
{
    const lang_node *callee = n->a;
    const moth_field *f;
    gen_val iv;
    uint32_t w;
    int sg, r;

    if ((f = gen_ctx_field(g, c, callee)) == 0)
        return -1;
    if (f->count == 0)
        return gen_fail(g, callee, "this field takes no index");
    if (n->b == 0 || n->b->next != 0)
        return gen_fail(g, callee, "an indexed field takes one index");
    if (gen_expr(g, c, n->b, &iv) != 0 ||
        gen_index_check(g, c, GEN_IN_CTX, f->count, callee, n->b, &iv) != 0)
        return -1;
    w = gen_field_width(f->type, &sg);
    v->known = GEN_AT_RUN;
    /* a constant one is an offset, and the load proves the read */
    if (gen_konst(&iv)) {
        if ((r = gen_reg(g, c, n)) < 0)
            return -1;
        return gen_field_load(g, c, f, r, GEN_CTX, f->off + (int)w * (int)iv.k, v);
    }
    /* one that is a value is scaled by the width, and the read is checked
       where it lands as it runs */
    if ((w > 1 && gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_K | ISA_LSH, iv.reg, 0, 0,
                                          w == 8 ? 3 : w == 4 ? 2 : 1)) != 0) ||
        gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_X | ISA_ADD, iv.reg, GEN_CTX, 0, 0)) != 0)
        return -1;
    return gen_field_load(g, c, f, iv.reg, iv.reg, f->off, v);    /* in the index's register */
}

/* Bytes a string is compared with: a `let b: u8[N]` on the stack, or a u8
   field of the context that takes an index, read whole. */
typedef struct gen_bytes {
    int base;                   /* GEN_FP or GEN_CTX */
    int off;                    /* of the first byte, from base */
    uint32_t count;
    uint8_t elem;               /* the width of each, in bytes */
    uint8_t ctx;                /* a field: no read lands past its last byte */
} gen_bytes;

/* One piece of a comparison with a string: `k` of its bytes, at `p` within
   a load of `w` bytes at `off`, and what they hold, little-endian. */
typedef struct gen_piece {
    int off;
    uint8_t w, p, k;
    uint64_t lit;
} gen_piece;

/* The piece of the first `m` bytes of `str` (a 0 past its end) that starts
   at byte *i of `b`, and *i past it; 0 when there is none left. An array on
   the stack is read eight bytes at a time, its slots whole. A field is read
   only inside it: a word that ends past it is the word that ends where it
   does, and one of fewer than eight bytes is read four, two and one. */
static int gen_string_piece(const gen_bytes *b, const lang_node *str, uint32_t m, uint32_t *i,
                            gen_piece *pc)
{
    const uint8_t *lit = (const uint8_t *)str->name;
    uint32_t j, at = *i;

    if (at >= m)
        return 0;
    pc->k = (uint8_t)(m - at < 8 ? m - at : 8);
    pc->w = 8;
    pc->p = 0;
    pc->off = b->off + (int)at;
    if (b->ctx && at + 8 > b->count) {
        if (b->count >= 8) {
            pc->off = b->off + (int)b->count - 8;
            pc->p = (uint8_t)(at - (b->count - 8));
        } else {
            pc->w = pc->k >= 4 ? 4 : pc->k >= 2 ? 2 : 1;
            pc->k = pc->w;
        }
    }
    for (pc->lit = 0, j = 0; j < pc->k; j++)
        pc->lit |= (uint64_t)(at + j < str->nlen ? lit[at + j] : 0) << (8 * j);
    *i = at + pc->k;
    return 1;
}

/* How many bytes of `str` a comparison reads: `whole`, the string and then
   a 0 unless it fills the bytes; otherwise only its own, as a prefix. 0 and
   e set if it does not fit. */
static int gen_string_len(gen_comp *g, const gen_bytes *b, const lang_node *str, int whole,
                          uint32_t *m)
{
    if (b->elem != 1)
        return gen_fail_plain(g, str, "a string is compared with an array of u8");
    if (str->nlen > b->count)
        return gen_fail_plain(g, str, "a string longer than the array it is compared with");
    *m = str->nlen + (whole && str->nlen < b->count);
    return 0;
}

/* `n` as bytes a string is compared with: a `let b: u8[N]` by name, or
   `c.f`, a field of the context of u8 that takes an index. */
static int gen_bytes_of(gen_comp *g, gen_code *c, const lang_node *n, const char *what, gen_bytes *b)
{
    const gen_local *bl;
    const moth_field *f;

    if (n->kind == N_DOT && n->a->kind == N_NAME && gen_name_of(g, c, n->a, 0) == GEN_NAME_CTX) {
        if ((f = gen_ctx_field(g, c, n)) == 0)
            return -1;
        if ((f->type & ~MOTH_BE) != MOTH_W_U8 || f->count == 0)
            return gen_fail(g, n, "a string is compared with a field of u8 that takes an index");
        b->base = GEN_CTX;
        b->off = f->off;
        b->count = f->count;
        b->elem = 1;
        b->ctx = 1;
        return 0;
    }
    if ((bl = gen_array_arg(g, c, n, what)) == 0)
        return -1;
    b->base = GEN_FP;
    b->off = bl->slot;
    b->count = bl->count;
    b->elem = bl->elem;
    b->ctx = 0;
    return 0;
}

/* ---- a literal's when ----------------------------------------------------- */

/* What one side of a test reads: a field of the context, through at most one
   conversion and then a mask. */
typedef struct gen_wside {
    const moth_field *f;
    uint32_t off;               /* the field's, or its element's */
    uint8_t conv;               /* 0, or MOTH_W_U8 … MOTH_V_S64 */
    uint8_t type;               /* what a body makes of it: MOTH_V_S64 or MOTH_V_U64 */
    uint64_t mask;
} gen_wside;

#define GEN_WHEN_TEST "a test of a when compares a field of the context with a constant or a captured name: c.f == K"

/* 1 when `n` is a name the literal `c` captures. */
static int gen_when_captured(gen_comp *g, gen_code *c, const lang_node *n, gen_meaning *m)
{
    return n != 0 && n->kind == N_NAME && gen_name_of(g, c, n, m) == GEN_NAME_OUTER;
}

/* A constant of a when: an integer the compiler knows. */
static int gen_when_const(gen_comp *g, gen_code *c, const lang_node *n, gen_val *v)
{
    gen_meaning m;

    if (gen_expr(g, c, n, v) != 0)
        return -1;
    if (gen_konst(v) && gen_is_int(v->type))
        return 0;
    if ((n->kind == N_BINARY || n->kind == N_UNARY) &&
        (gen_when_captured(g, c, n->a, &m) || (n->kind == N_BINARY && gen_when_captured(g, c, n->b, &m))))
        return gen_fail_start(g, n, "a when compares a field with a captured name as it is, "
                                    "not an expression of one: a let around the function can hold it");
    return gen_fail_start(g, n, "a when compares a field with a constant or a captured name: "
                                "not a call, a global or another field, which the body reads");
}

/* What a test of a when compares a field with: a constant, or a name the
   literal captured that its block holds, whose place there is *v's k, and
   GEN_AT_TAKE, read by the host as the host function takes the function. */
__attribute__((__noinline__)) static int gen_when_k(gen_comp *g, gen_code *c, const lang_node *n, gen_val *v)
{
    gen_meaning m;
    uint32_t i, b;

    if (!gen_when_captured(g, c, n, &m) || m.l->konst)
        return gen_when_const(g, c, n, v);
    if (gen_cap_name(g, c, n, m.l, &i, &b) != 0)
        return -1;
    if (!gen_is_int(m.l->type))
        return gen_fail_start(g, n, "a when compares a field with an integer: not a bool or a handle");
    v->known = GEN_AT_TAKE;
    v->k = 8 * (int64_t)b;
    v->type = m.l->type;
    v->reg = GEN_NOREG;
    return 0;
}

/* The conversion u8(x) … s64(x) as a field's type. */
static uint8_t gen_conv_type(int bits, int sg)
{
    if (bits == 8)
        return sg ? MOTH_W_S8 : MOTH_W_U8;
    if (bits == 16)
        return sg ? MOTH_W_S16 : MOTH_W_U16;
    if (bits == 32)
        return sg ? MOTH_W_S32 : MOTH_W_U32;
    return sg ? MOTH_V_S64 : MOTH_V_U64;
}

/* `n` as a field of the context, `c.f` or `c.f(K)`, read through at most one
   conversion: 1 and *w, 0 when it is not one, -1 refused. */
static int gen_when_read(gen_comp *g, gen_code *c, const lang_node *n, gen_wside *w)
{
    const lang_node *dot;
    const moth_field *f;
    gen_val k;
    int bits = 0, sg = 0, fsg;
    uint32_t wd;

    w->conv = 0;
    if (n->kind == N_CALL && n->a->kind == N_NAME &&
        gen_builtin(n->a->name, n->a->nlen, &bits, &sg) == GEN_BUILTIN_CONV) {
        if (n->b == 0 || n->b->next != 0)
            return 0;
        w->conv = gen_conv_type(bits, sg);
        n = n->b;
    }
    dot = n->kind == N_DOT ? n : n->kind == N_CALL && n->a->kind == N_DOT ? n->a : 0;
    if (dot == 0 || dot->a->kind != N_NAME || gen_name_of(g, c, dot->a, 0) != GEN_NAME_CTX)
        return 0;
    if ((f = gen_ctx_field(g, c, dot)) == 0)
        return -1;
    wd = gen_field_width(f->type, &fsg);
    if (n->kind == N_CALL) {
        if (f->count == 0)
            return gen_fail(g, dot, "this field takes no index");
        if (n->b == 0 || n->b->next != 0)
            return gen_fail(g, dot, "an indexed field takes one index");
        if (gen_expr(g, c, n->b, &k) != 0)
            return -1;
        if (!gen_konst(&k) || !gen_is_int(k.type))
            return gen_fail_start(g, n->b, "a when reads a field's element by a constant index");
        if ((uint64_t)k.k >= f->count)
            return gen_fail(g, dot, "an index outside the field's count");
        w->off = f->off + wd * (uint32_t)k.k;
    } else {
        if (f->count != 0)
            return gen_fail(g, dot, "this field takes an index: name(i)");
        w->off = f->off;
    }
    w->f = f;
    w->type = (w->conv != 0 ? sg : fsg) ? MOTH_V_S64 : MOTH_V_U64;
    return 1;
}

/* `n` as one side of a test: a read, or a read and a constant joined by &. */
static int gen_when_side(gen_comp *g, gen_code *c, const lang_node *n, gen_wside *w)
{
    gen_val m;
    int r;

    w->mask = ~0ULL;
    if (!(n->kind == N_BINARY && n->op == T_AMP))
        return gen_when_read(g, c, n, w);
    if ((r = gen_when_read(g, c, n->a, w)) == 0 && (r = gen_when_read(g, c, n->b, w)) == 1)
        n = n->a;                       /* K & c.f: the mask is the left */
    else
        n = n->b;
    if (r != 1 || gen_when_const(g, c, n, &m) != 0)
        return r != 1 ? r : -1;
    w->mask = (uint64_t)m.k;
    w->type = gen_arith_type(w->type, m.type);
    return 1;
}

/* One test, `n`, into *t: a side that reads a field compared with a constant
   or a captured name, signed as the same comparison in a body is. */
__attribute__((__noinline__)) static int gen_when_test(gen_comp *g, gen_code *c, const lang_node *n, moth_test *t)
{
    static const struct { int op; uint8_t cmp, flip; } ops[] = {
        { T_EQ, MOTH_EQ, MOTH_EQ }, { T_NE, MOTH_NE, MOTH_NE }, { T_LT, MOTH_LT, MOTH_GT },
        { T_LE, MOTH_LE, MOTH_GE }, { T_GT, MOTH_GT, MOTH_LT }, { T_GE, MOTH_GE, MOTH_LE },
    };
    const lang_node *kn;
    gen_wside w;
    gen_val k;
    int i, r, flip = 0;

    for (i = 0; i < 6 && !(n->kind == N_BINARY && n->op == ops[i].op); i++)
        ;
    if (i == 6)
        return gen_fail_start(g, n, GEN_WHEN_TEST);
    if ((r = gen_when_side(g, c, n->a, &w)) == 0) {
        if ((r = gen_when_side(g, c, n->b, &w)) == 0)
            return gen_fail_start(g, n, GEN_WHEN_TEST);
        flip = 1;
    }
    if (r < 0)
        return -1;
    kn = flip ? n->a : n->b;
    if (gen_when_k(g, c, kn, &k) != 0)
        return -1;
    t->off = (uint16_t)w.off;
    t->type = w.f->type;
    t->conv = w.conv;
    t->cmp = flip ? ops[i].flip : ops[i].cmp;
    if (gen_arith_type(w.type, k.type) == MOTH_V_S64)
        t->cmp |= MOTH_SIGNED;
    if (k.known == GEN_AT_TAKE)
        t->cmp |= MOTH_CAP;
    t->mask = w.mask;
    t->k = (uint64_t)k.k;
    return 0;
}

/* A when as clauses joined by &&, each tests joined by ||: a clause is a set
   of the tests it was written with, bit i test i as written and bit 16 + i
   its opposite. No clause holds both, which would always hold. */
#define GEN_WHEN_CLAUSES 64
#define GEN_WHEN_NOT(cl) ((cl) >> 16)
typedef struct gen_cnf {
    uint32_t n, cap;
    uint32_t c[];               /* `cap` of them, from the arena */
} gen_cnf;

/* The opposite comparison: == and !=, < and >=, <= and >. */
static uint8_t gen_when_flip(uint8_t cmp)
{
    static const uint8_t opp[] = { MOTH_NE, MOTH_EQ, MOTH_GE, MOTH_GT, MOTH_LE, MOTH_LT };

    return (uint8_t)((cmp & ~0x0f) | opp[cmp & 0x0f]);
}

/* 1 when `a` reads what `b` does and compares it by `cmp` with what `b` does. */
static int gen_when_same(const moth_test *a, const moth_test *b, uint8_t cmp)
{
    return a->off == b->off && a->type == b->type && a->conv == b->conv &&
           a->mask == b->mask && a->k == b->k && a->cmp == cmp;
}

/* Clause `cl` onto `f`, unless it always holds or `f` is full: either way
   `f` is still implied by what it is the clauses of, so a host may test it. */
static void gen_cnf_add(gen_cnf *f, uint32_t cl)
{
    if ((cl & GEN_WHEN_NOT(cl) & 0xffff) == 0 && f->n < f->cap)
        f->c[f->n++] = cl;
}

/* The test just made, t[*nt], as a clause's bit: a test made before, or its
   opposite, is that one, so a clause that holds a test and its opposite
   always holds, and one implies another; else the next. */
static uint32_t gen_when_atom(moth_test *t, uint32_t *nt, int neg)
{
    uint32_t i;

    for (i = 0; i < *nt; i++) {
        if (gen_when_same(&t[*nt], &t[i], t[i].cmp))
            break;
        if (gen_when_same(&t[*nt], &t[i], gen_when_flip(t[i].cmp))) {
            neg = !neg;
            break;
        }
    }
    if (i == *nt)
        ++*nt;
    return 1u << (i + (neg ? 16 : 0));
}

/* `c.f == "…"`, `c.f != "…"` or `starts(c.f, "…")`. */
static int gen_when_is_string(const lang_node *n)
{
    if (n->kind == N_BINARY && (n->op == T_EQ || n->op == T_NE))
        return n->a->kind == N_STRING || n->b->kind == N_STRING;
    return n->kind == N_CALL && n->a->kind == N_NAME &&
           gen_builtin(n->a->name, n->a->nlen, 0, 0) == GEN_BUILTIN_STARTS;
}

/* A string test of a field of the context, or its opposite when `neg`, as
   clauses: each piece a body compares, a test of a word's bytes under a
   mask, or of a narrower field. That the field holds the string is every
   piece holding, one clause each; that it does not, one clause of them all
   turned to !=. */
__attribute__((__noinline__)) static gen_cnf *gen_when_string(gen_comp *g, gen_code *c, const lang_node *n,
                                                          int neg, moth_test *t, uint32_t *nt)
{
    static const uint8_t type[] = { 0, MOTH_W_U8, MOTH_W_U16, 0, MOTH_W_U32, 0, 0, 0, MOTH_V_U64 };
    const lang_node *b, *str;
    gen_bytes by;
    gen_piece pc;
    gen_cnf *f;
    uint32_t m, i = 0, bit;
    int whole = n->kind == N_BINARY, holds;

    if (whole) {
        b = n->a->kind == N_STRING ? n->b : n->a;
        str = n->a->kind == N_STRING ? n->a : n->b;
        holds = (n->op == T_EQ) != neg;
    } else {
        b = n->b;
        str = b != 0 ? b->next : 0;
        if (b == 0 || str == 0 || str->next != 0 || str->kind != N_STRING) {
            gen_fail_start(g, n, "starts takes a u8 array and a string: starts(b, \"…\")");
            return 0;
        }
        holds = !neg;
    }
    if (!(b->kind == N_DOT && b->a->kind == N_NAME && gen_name_of(g, c, b->a, 0) == GEN_NAME_CTX)) {
        gen_fail_start(g, b, "a when compares a string with a field of the context: c.f == \"…\"");
        return 0;
    }
    if (gen_bytes_of(g, c, b, 0, &by) != 0 || gen_string_len(g, &by, str, whole, &m) != 0)
        return 0;
    if ((f = gen_new(g, n, sizeof(*f) + GEN_WHEN_TESTS * sizeof(f->c[0]))) == 0)
        return 0;
    f->cap = GEN_WHEN_TESTS;
    for (bit = 0; gen_string_piece(&by, str, m, &i, &pc); ) {
        moth_test *x = &t[*nt];

        if (*nt == GEN_WHEN_TESTS) {
            gen_fail_start(g, n, "a when has at most 16 tests");
            return 0;
        }
        x->off = (uint16_t)pc.off;
        x->type = type[pc.w];
        x->conv = 0;
        x->cmp = holds ? MOTH_EQ : MOTH_NE;
        x->mask = pc.k < pc.w ? ((1ULL << (8 * pc.k)) - 1) << (8 * pc.p) : ~0ULL;
        x->k = pc.lit << (8 * pc.p);
        if (holds)
            gen_cnf_add(f, gen_when_atom(t, nt, 0));
        else
            bit |= gen_when_atom(t, nt, 0);
    }
    if (!holds && bit != 0)
        gen_cnf_add(f, bit);
    return f;
}

/* The clauses of `a` and `b` joined: of both where `both`, as && of two
   is, and else each clause of one or'd with each of the other's, which
   holds when either does, as || is. */
static gen_cnf *gen_cnf_join(gen_comp *g, const lang_node *n, const gen_cnf *a, const gen_cnf *b, int both)
{
    gen_cnf *f;
    uint32_t i, j, cap;

    cap = both ? a->n + b->n : a->n * b->n;
    cap = cap < GEN_WHEN_CLAUSES ? cap : GEN_WHEN_CLAUSES;
    if ((f = gen_new(g, n, sizeof(*f) + cap * sizeof(f->c[0]))) == 0)
        return 0;
    f->cap = cap;
    if (both) {
        for (i = 0; i < a->n; i++)
            gen_cnf_add(f, a->c[i]);
        for (i = 0; i < b->n; i++)
            gen_cnf_add(f, b->c[i]);
    } else {
        for (i = 0; i < a->n; i++)
            for (j = 0; j < b->n; j++)
                gen_cnf_add(f, a->c[i] | b->c[j]);
    }
    return f;
}

static gen_cnf *gen_when_cnf(gen_comp *g, gen_code *c, const lang_node *n, int neg,
                             moth_test *t, uint32_t *nt);

/* `e in [a, b, c]` in a when, as `e == a || e == b || e == c` is: each ==
   one node, made again for each value. */
__attribute__((__noinline__)) static gen_cnf *gen_when_in(gen_comp *g, gen_code *c, const lang_node *n, int neg,
                                                      moth_test *t, uint32_t *nt)
{
    const lang_node *e;
    gen_cnf *f = 0, *x;
    lang_node eq;

    __builtin_memset(&eq, 0, sizeof(eq));
    eq.kind = N_BINARY;
    eq.op = T_EQ;
    eq.a = n->a;
    for (e = n->b->a; e != 0; e = e->next) {
        eq.b = (lang_node *)e;
        eq.line = e->line;
        eq.col = e->col;
        if ((x = gen_when_cnf(g, c, &eq, neg, t, nt)) == 0)
            return 0;
        if ((f = f == 0 ? x : gen_cnf_join(g, n, f, x, neg)) == 0)    /* not (a || b) is not a and not b */
            return 0;
    }
    return f;
}

/* `n`, or its opposite when `neg`, as clauses, each a test of t[] or its
   opposite: a test is made the next of t[], from *nt. && of two is the
   clauses of both; || is each clause of one or'd with each of the other's,
   which holds when either does. 0 with e set if refused. */
/* A chain of && or || that ends at `n`: each test from the first, joined to
   those before it. */
__attribute__((__noinline__)) static gen_cnf *gen_when_chain(gen_comp *g, gen_code *c, const lang_node *n,
                                                         int neg, moth_test *t, uint32_t *nt)
{
    int both = (n->op == T_ANDAND) != neg;      /* not (a || b) is not a and not b */
    const lang_node *m = n, *d;
    gen_cnf *a, *b;

    while ((d = lang_link(m)) != 0)
        m = d;
    if ((a = gen_when_cnf(g, c, m->a, neg, t, nt)) == 0)
        return 0;
    for (;; m = m->up) {
        if ((b = gen_when_cnf(g, c, m->b, neg, t, nt)) == 0 || (a = gen_cnf_join(g, m, a, b, both)) == 0)
            return 0;
        if (m == n)
            return a;
    }
}

static gen_cnf *gen_when_cnf(gen_comp *g, gen_code *c, const lang_node *n, int neg,
                             moth_test *t, uint32_t *nt)
{
    gen_cnf *f, *a, *b;
    int both;

    if (lang_too_deep(g->floor)) {
        gen_fail_plain(g, n, "a when " LANG_TOO_DEEP);
        return 0;
    }
    if (n->kind == N_UNARY && n->op == T_BANG)
        return gen_when_cnf(g, c, n->a, !neg, t, nt);
    if (n->kind == N_BINARY && n->op == T_IN)
        return gen_when_in(g, c, n, neg, t, nt);
    if (n->kind == N_BINARY && (n->op == T_ANDAND || n->op == T_OROR)) {
        if (lang_link(n) != 0)
            return gen_when_chain(g, c, n, neg, t, nt);
        if ((a = gen_when_cnf(g, c, n->a, neg, t, nt)) == 0 ||
            (b = gen_when_cnf(g, c, n->b, neg, t, nt)) == 0)
            return 0;
        both = (n->op == T_ANDAND) != neg;      /* not (a || b) is not a and not b */
        return gen_cnf_join(g, n, a, b, both);
    }
    if (gen_when_is_string(n))
        return gen_when_string(g, c, n, neg, t, nt);
    if (*nt == GEN_WHEN_TESTS) {
        gen_fail_start(g, n, "a when has at most 16 tests");
        return 0;
    }
    if (gen_when_test(g, c, n, &t[*nt]) != 0)
        return 0;
    if ((f = gen_new(g, n, sizeof(*f) + sizeof(f->c[0]))) == 0)
        return 0;
    f->n = f->cap = 1;
    f->c[0] = gen_when_atom(t, nt, neg);
    return f;
}

static uint32_t gen_popcount(uint32_t v)
{
    uint32_t n = 0;

    for (; v != 0; v &= v - 1)
        n++;
    return n;
}

/* The clauses of `f` the host gets, onto `out`, in the order they were made:
   none that another of them implies, and as many of the fewest tests as fit
   in 16. Every clause the when implies, a host testing some of them skips
   only a run the program would answer 0 for (L14); all of them, it skips
   every one. How many tests. */
static uint32_t gen_when_pick(const gen_cnf *f, const moth_test *t, moth_test *out)
{
    uint8_t keep[GEN_WHEN_CLAUSES];
    uint32_t i, j, k, size, left = GEN_WHEN_TESTS, n = 0, cl;

    for (i = 0; i < f->n; i++) {
        keep[i] = 1;
        for (j = 0; j < f->n && keep[i]; j++)   /* a clause another's tests are some of */
            if (j != i && (f->c[j] & f->c[i]) == f->c[j] && (f->c[j] != f->c[i] || j < i))
                keep[i] = 0;
    }
    for (size = 1; size <= GEN_WHEN_TESTS; size++)
        for (i = 0; i < f->n; i++)
            if (keep[i] == 1 && gen_popcount(f->c[i]) == size)
                keep[i] = size <= left ? (left -= size, 2) : 0;
    for (i = 0; i < f->n; i++) {
        if (keep[i] != 2)
            continue;
        for (k = 0, cl = f->c[i]; k < GEN_WHEN_TESTS; k++) {
            if (cl & (1u << k)) {
                out[n] = t[k];
                out[n++].cmp |= MOTH_OR;
            }
            if (GEN_WHEN_NOT(cl) & (1u << k)) {
                out[n] = t[k];
                out[n].cmp = gen_when_flip(out[n].cmp);
                out[n++].cmp |= MOTH_OR;
            }
        }
        out[n - 1].cmp &= (uint8_t)~MOTH_OR;
    }
    return n;
}

/* A literal's when, `n`: tests of the context joined by && || and !, in any
   nesting. The program's first code tests it whole, as an `if` would,
   answering 0 when the context fails it; and the host is given those of its
   clauses that fit, which the context passes whenever it passes `n`. */
__attribute__((__noinline__)) int gen_when(gen_comp *g, gen_code *c, const lang_node *n)
{
    gen_label *pass;
    gen_cnf *f;
    moth_test *t, *out;
    uint32_t nt = 0;

    if (c->ctx == 0)
        return gen_fail_start(g, n, "this host function's function has no context: a when has nothing to test");
    if ((t = gen_new(g, n, GEN_WHEN_TESTS * sizeof(*t))) == 0 ||
        (out = gen_new(g, n, GEN_WHEN_TESTS * sizeof(*out))) == 0 ||
        (f = gen_when_cnf(g, c, n, 0, t, &nt)) == 0)
        return -1;
    c->when = out;
    c->nwhen = (uint8_t)gen_when_pick(f, t, out);
    if ((pass = gen_label_new(g)) == 0 || gen_branch(g, c, n, 1, pass) != 0 ||
        gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_K | ISA_MOV, 0, 0, 0, 0)) != 0 ||
        gen_jump(g, c, ISA_JMP | ISA_JA, -1, -1, 0, c->exit) != 0)
        return -1;
    gen_place(c, pass);
    return 0;
}

int gen_expr(gen_comp *g, gen_code *c, const lang_node *n, gen_val *v)
{
    if (lang_too_deep(g->floor))
        return gen_fail_plain(g, n, "an expression " LANG_TOO_DEEP);
    g->line = n->line;
    v->reg = GEN_NOREG;
    v->known = GEN_AT_RUN;
    switch (n->kind) {
    case N_INT:
        v->known = GEN_AT_COMPILE;
        v->k = (int64_t)n->ival;
        v->type = n->ival >> 63 ? MOTH_V_U64 : MOTH_V_S64;
        return 0;
    case N_BOOL:
        v->known = GEN_AT_COMPILE;
        v->k = (int64_t)n->ival;
        v->type = MOTH_V_BOOL;
        return 0;
    case N_NAME:
        return gen_name(g, c, n, v);
    case N_STRING:
        return gen_fail_plain(g, n, "a string is compared with a u8 array, b == \"…\", or passed to starts");
    case N_LIST:
        return gen_fail_plain(g, n, "a list fills an array, let a: u64[N] = [...], is walked, for x in [...], "
                                    "or follows in, x in [...]");
    case N_INDEX:
        return gen_index(g, c, n, v);
    case N_DOT: {
        const moth_field *f;
        int what = gen_name_of(g, c, n->a, 0);

        if (what == GEN_NAME_HIDDEN)
            return gen_fail(g, n->a, GEN_NO_CTX);
        if (what != GEN_NAME_CTX)
            return gen_fail_plain(g, n, "a name with a dot is a library function, and this one is not called");
        if ((f = gen_ctx_field(g, c, n)) == 0)
            return -1;
        if (f->count != 0)
            return gen_fail(g, n, "this field takes an index: name(i)");
        if ((v->reg = gen_reg(g, c, n)) < 0)
            return -1;
        return gen_field_load(g, c, f, v->reg, GEN_CTX, f->off, v);
    }
    case N_CALL:
        if (gen_call(g, c, n, v) != 0)
            return -1;
        if (v->type == MOTH_V_VOID)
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
        if (gen_konst(v)) {
            v->k = n->op == T_MINUS ? (int64_t)(0 - (uint64_t)v->k) : ~v->k;
            return 0;
        }
        v->known = GEN_AT_RUN;
        if (n->op == T_MINUS)
            return gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_K | ISA_NEG, v->reg, 0, 0, 0));
        return gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_K | ISA_XOR, v->reg, 0, 0, -1));
    case N_BINARY:
        if (n->op == T_ANDAND || n->op == T_OROR || n->op == T_IN || gen_is_compare(n->op))
            return gen_bool_value(g, c, n, v);
        return gen_arith(g, c, n, v);
    default:
        return gen_fail_plain(g, n, "not an expression");
    }
}

/* A `let b: u8[N]` of this code, named where an array goes. */
const gen_local *gen_array_arg(gen_comp *g, gen_code *c, const lang_node *n, const char *what)
{
    gen_meaning m;

    if (n->kind != N_NAME)
        return gen_fail_start(g, n, what), (const gen_local *)0;
    switch (gen_name_of(g, c, n, &m)) {
    case GEN_NAME_LOCAL:
        if (m.l->type != MOTH_P_U8_ARRAY)
            break;
        return m.l;
    case GEN_NAME_OUTER:
        return gen_fail(g, n, GEN_CAP_ARRAY), (const gen_local *)0;
    case GEN_NAME_HIDDEN:
        return gen_fail(g, n, GEN_NO_CTX), (const gen_local *)0;
    default:
        break;
    }
    return gen_fail(g, n, what), (const gen_local *)0;
}

/* Jumps to `l` when the bytes `b` match the string as `when` says, `whole`
   or as a prefix: a piece at a time, each loaded, shifted down to its bytes
   and up to the top when they are fewer than the load, and compared. */
__attribute__((__noinline__)) static int gen_string_test(gen_comp *g, gen_code *c, const lang_node *at,
                                                    const gen_bytes *b, const lang_node *str,
                                                    int whole, int when, gen_label *l)
{
    gen_label *miss = l;
    gen_piece pc;
    uint32_t m, i = 0;
    int rv, rk;

    if (gen_string_len(g, b, str, whole, &m) != 0)
        return -1;
    if (m == 0)
        return when ? gen_jump(g, c, ISA_JMP | ISA_JA, -1, -1, 0, l) : 0;
    if (when && (miss = gen_label_new(g)) == 0)
        return -1;
    if ((rv = gen_reg(g, c, at)) < 0 || (rk = gen_reg(g, c, at)) < 0)
        return -1;
    while (gen_string_piece(b, str, m, &i, &pc)) {
        uint64_t w = pc.lit;

        if (gen_emit(g, c, GEN_INSN(ISA_LDX | ISA_MEM | gen_size_of(pc.w), rv, b->base, pc.off, 0)) != 0)
            return -1;
        if (pc.p != 0 && gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_K | ISA_RSH, rv, 0, 0, 8 * pc.p)) != 0)
            return -1;
        if (pc.k < pc.w) {
            if (gen_emit(g, c, GEN_INSN(ISA_ALU64 | ISA_K | ISA_LSH, rv, 0, 0, 64 - 8 * (int)pc.k)) != 0)
                return -1;
            w <<= 64 - 8 * pc.k;
        }
        if (gen_mov_k(g, c, rk, (int64_t)w) != 0 ||
            gen_jump(g, c, ISA_JMP | ISA_X | ISA_JNE, rv, rk, 0, miss) != 0)
            return -1;
    }
    gen_reg_free(c, rv);
    gen_reg_free(c, rk);
    if (!when)
        return 0;
    if (gen_jump(g, c, ISA_JMP | ISA_JA, -1, -1, 0, l) != 0)
        return -1;
    gen_place(c, miss);
    return 0;
}

/* A comparison as a jump to `l` when it is `when`: a jump of the VM, or none
   or one always where both sides are constants. */
__attribute__((__noinline__)) static int gen_compare(gen_comp *g, gen_code *c, const lang_node *n,
                                                 int when, gen_label *l)
{
    static const struct { int op; uint8_t u, s, inv; } cmp[] = {
        { T_EQ, ISA_JEQ, ISA_JEQ, T_NE }, { T_NE, ISA_JNE, ISA_JNE, T_EQ },
        { T_LT, ISA_JLT, ISA_JSLT, T_GE }, { T_LE, ISA_JLE, ISA_JSLE, T_GT },
        { T_GT, ISA_JGT, ISA_JSGT, T_LE }, { T_GE, ISA_JGE, ISA_JSGE, T_LT },
    };
    int op = n->op, i, sg;
    gen_val a, b;

    if (gen_expr(g, c, n->a, &a) != 0 || gen_expr(g, c, n->b, &b) != 0)
        return -1;
    if (gen_is_int(a.type) && gen_is_int(b.type)) {
        sg = gen_arith_type(a.type, b.type) == MOTH_V_S64;
    } else if (a.type == b.type && (op == T_EQ || op == T_NE) && a.type != MOTH_V_VOID) {
        sg = 0;
    } else {
        return gen_fail_plain(g, n, "a comparison of two things that do not compare");
    }
    if (!when) {
        for (i = 0; cmp[i].op != op; i++)
            ;
        op = cmp[i].inv;
    }
    if (gen_konst(&a) && gen_konst(&b)) {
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
    if (gen_konst(&a)) {   /* k < x is x > k */
        gen_val t = a;

        a = b;
        b = t;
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
    if (gen_konst(&b) && gen_fits32(b.k)) {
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

/* Whether `e` reads the same each time the code reads it, so `e in [..]`
   may read it for each value: a constant, a name of this code or the code
   around, or a field of the context; not the state, which another CPU
   writes between. */
static int gen_in_same(gen_comp *g, gen_code *c, const lang_node *e)
{
    switch (e->kind) {
    case N_INT:
    case N_BOOL:
    case N_STRING:
        return 1;
    case N_NAME:
        return gen_name_of(g, c, e, 0) != GEN_NAME_SYM;
    case N_DOT:
        return e->a->kind == N_NAME && gen_name_of(g, c, e->a, 0) == GEN_NAME_CTX;
    default:
        return 0;
    }
}

/* The name of the value `e in [..]` tests, where e is worked out once: none
   a chunk can write. */
static const char gen_in_name[] = "in [";

/* `e in [a, b, c]` as a branch, as `e == a || e == b || e == c` is: e
   worked out once, into a let no name reaches where it does not read the
   same each time, then each value tested in turn until one is e, each ==
   one node, made again for each value. Where it jumps when none is e, a
   value that is skips the rest, and the last that is not jumps. */
__attribute__((__noinline__)) static int gen_in_branch(gen_comp *g, gen_code *c, const lang_node *n, int when,
                                                   gen_label *l)
{
    gen_local *scope = c->locals, *t;
    uint32_t frame = c->frame;
    gen_label *skip = 0;
    const lang_node *e;
    lang_node eq;
    gen_val v;
    int r = 0;

    __builtin_memset(&eq, 0, sizeof(eq));
    eq.kind = N_BINARY;
    eq.op = T_EQ;
    eq.a = n->a;
    if (!gen_in_same(g, c, n->a)) {
        if (gen_expr(g, c, n->a, &v) != 0 ||
            (t = gen_new(g, n, sizeof(*t) + sizeof(*eq.a))) == 0)
            return -1;
        eq.a = (lang_node *)(t + 1);
        eq.a->kind = N_NAME;
        eq.a->name = t->name = gen_in_name;
        eq.a->nlen = t->nlen = sizeof(gen_in_name) - 1;
        eq.a->line = n->a->line;
        eq.a->col = n->a->col;
        t->type = v.type;
        t->fixed = 1;
        t->konst = gen_konst(&v);
        t->k = v.k;
        if (!t->konst && ((t->slot = gen_slot(g, c, n)) == 0 || gen_inreg(g, c, &v, n->a) != 0 ||
                          gen_emit(g, c, GEN_INSN(ISA_STX | ISA_MEM | ISA_DW, GEN_FP, v.reg, t->slot, 0)) != 0))
            return -1;
        gen_free(c, &v);
        t->next = c->locals;
        c->locals = t;
    }
    if (!when && (skip = gen_label_new(g)) == 0)
        r = -1;
    for (e = n->b->a; e != 0 && r == 0; e = e->next) {
        eq.b = (lang_node *)e;
        eq.line = e->line;
        eq.col = e->col;
        r = when || e->next != 0 ? gen_branch(g, c, &eq, 1, when ? l : skip) : gen_branch(g, c, &eq, 0, l);
    }
    if (r == 0 && skip != 0)
        gen_place(c, skip);
    c->locals = scope;
    c->frame = frame;
    return r;
}

/* Jumps to `l` when the condition is `when`, and falls through otherwise. */
/* Every test of the chain of && or || that ends at `n` but its last, `n`'s
   second operand, from the first: each to `l` when it is `when`. */
__attribute__((__noinline__)) static int gen_branch_chain(gen_comp *g, gen_code *c, const lang_node *n,
                                                      int when, gen_label *l)
{
    const lang_node *m = n, *d;

    while ((d = lang_link(m)) != 0)
        m = d;
    if (gen_branch(g, c, m->a, when, l) != 0)
        return -1;
    for (; m != n; m = m->up)
        if (gen_branch(g, c, m->b, when, l) != 0)
            return -1;
    return 0;
}

int gen_branch(gen_comp *g, gen_code *c, const lang_node *n, int when, gen_label *l)
{
    gen_val a;

    if (lang_too_deep(g->floor))
        return gen_fail_plain(g, n, "a condition " LANG_TOO_DEEP);
    g->line = n->line;
    if (n->kind == N_UNARY && n->op == T_BANG)
        return gen_branch(g, c, n->a, !when, l);
    if (n->kind == N_BINARY && n->op == T_IN)
        return gen_in_branch(g, c, n, when, l);
    if (n->kind == N_BINARY && (n->op == T_ANDAND || n->op == T_OROR)) {
        gen_label *skip = 0;

        /* && jumping on false, || jumping on true: each test of the chain
           decides. Else every test but the last decides only the other way,
           and skips the rest */
        if (when == (n->op == T_ANDAND) && (skip = gen_label_new(g)) == 0)
            return -1;
        if ((lang_link(n) != 0 ? gen_branch_chain(g, c, n, skip != 0 ? !when : when, skip != 0 ? skip : l)
                               : gen_branch(g, c, n->a, skip != 0 ? !when : when, skip != 0 ? skip : l)) != 0 ||
            gen_branch(g, c, n->b, when, l) != 0)
            return -1;
        if (skip != 0)
            gen_place(c, skip);
        return 0;
    }
    if (n->kind == N_BINARY && (n->op == T_EQ || n->op == T_NE) &&
        (n->a->kind == N_STRING || n->b->kind == N_STRING)) {
        const lang_node *b = n->a->kind == N_STRING ? n->b : n->a, *s = n->a->kind == N_STRING ? n->a : n->b;
        gen_bytes by;

        if (gen_bytes_of(g, c, b, "a string is compared with a u8 array by name: b == \"…\"", &by) != 0)
            return -1;
        return gen_string_test(g, c, n, &by, s, 1, n->op == T_EQ ? when : !when, l);
    }
    if (n->kind == N_CALL && n->a->kind == N_NAME &&
        gen_builtin(n->a->name, n->a->nlen, 0, 0) == GEN_BUILTIN_STARTS) {
        const lang_node *b = n->b, *s = b != 0 ? b->next : 0;
        gen_bytes by;

        if (b == 0 || s == 0 || s->next != 0 || s->kind != N_STRING)
            return gen_fail_start(g, n, "starts takes a u8 array and a string: starts(b, \"…\")");
        if (gen_bytes_of(g, c, b, "starts takes a u8 array by name: starts(b, \"…\")", &by) != 0)
            return -1;
        return gen_string_test(g, c, n, &by, s, 0, when, l);
    }
    if (n->kind == N_BINARY && gen_is_compare(n->op))
        return gen_compare(g, c, n, when, l);
    if (gen_expr(g, c, n, &a) != 0)
        return -1;
    if (a.type != MOTH_V_BOOL)
        return gen_fail_start(g, n, "a condition is a bool: write x != 0");
    if (gen_konst(&a))
        return (a.k != 0) == when ? gen_jump(g, c, ISA_JMP | ISA_JA, -1, -1, 0, l) : 0;
    if (gen_jump(g, c, ISA_JMP | ISA_K | (when ? ISA_JNE : ISA_JEQ), a.reg, -1, 0, l) != 0)
        return -1;
    gen_free(c, &a);
    return 0;
}

