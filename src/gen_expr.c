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
int gen_cap_name(gen_comp *g, gen_code *c, const lang_node *n, const gen_local *l,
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
        v->k = m.k;
        v->type = m.type;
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

/* The field of the context `n`, a dot, names; or 0, refused. A field is
   read only where it lies inside its record, every element of it, and
   where a load's offset reaches its last element. Every read of a field
   resolves here, so it is named here among what the program reads: bit i
   for field i, and bit 63 for it and every one after. */
const moth_field *gen_ctx_field(gen_comp *g, gen_code *c, const lang_node *n)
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
    if ((w = lang_field_width(f->type, &sg)) == 0) {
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
    i = (uint32_t)(f - c->ctx->fields);
    *g->reading |= 1ull << (i < 63 ? i : 63);
    return f;
}

/* A field into `dst`, from `base` plus `off`: its width, turned from
   big-endian when it is stored so, and widened as its sign says. */
__attribute__((__noinline__)) static int gen_field_load(gen_comp *g, gen_code *c, const moth_field *f,
                                                    int dst, int base, int off, gen_val *v)
{
    int sg;
    uint32_t w = lang_field_width(f->type, &sg);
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
    w = lang_field_width(f->type, &sg);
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

/* The piece of the first `m` bytes of `str` (a 0 past its end) that starts
   at byte *i of `b`, and *i past it; 0 when there is none left. An array on
   the stack is read eight bytes at a time, its slots whole. A field is read
   only inside it: a word that ends past it is the word that ends where it
   does, and one of fewer than eight bytes is read four, two and one. */
int gen_string_piece(const gen_bytes *b, const lang_node *str, uint32_t m, uint32_t *i,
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
int gen_string_len(gen_comp *g, const gen_bytes *b, const lang_node *str, int whole,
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
int gen_bytes_of(gen_comp *g, gen_code *c, const lang_node *n, const char *what, gen_bytes *b)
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

/* How `a op b` compares: 1 as signed, 0 as unsigned or as what only == and !=
   tell apart, or -1, refused at `at`. */
static int gen_compare_sign(gen_comp *g, const lang_node *at, int op, const gen_val *a, const gen_val *b)
{
    if (gen_is_int(a->type) && gen_is_int(b->type))
        return gen_arith_type(a->type, b->type) == MOTH_V_S64;
    if (a->type == b->type && (op == T_EQ || op == T_NE) && a->type != MOTH_V_VOID)
        return 0;
    return gen_fail_plain(g, at, "a comparison of two things that do not compare");
}

/* Whether `x op y`, of two constants. */
static int gen_holds(int op, int sg, int64_t x, int64_t y)
{
    switch (op) {
    case T_EQ: return x == y;
    case T_NE: return x != y;
    case T_LT: return sg ? x < y : (uint64_t)x < (uint64_t)y;
    case T_LE: return sg ? x <= y : (uint64_t)x <= (uint64_t)y;
    case T_GT: return sg ? x > y : (uint64_t)x > (uint64_t)y;
    default: return sg ? x >= y : (uint64_t)x >= (uint64_t)y;
    }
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
    if ((sg = gen_compare_sign(g, n, op, &a, &b)) < 0)
        return -1;
    if (!when) {
        for (i = 0; cmp[i].op != op; i++)
            ;
        op = cmp[i].inv;
    }
    if (gen_konst(&a) && gen_konst(&b))
        return gen_holds(op, sg, a.k, b.k) ? gen_jump(g, c, ISA_JMP | ISA_JA, -1, -1, 0, l) : 0;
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

/* An operand of `!`, `&&` or `||` in a constant's value. */
static int gen_const_bool(gen_comp *g, gen_code *c, const lang_node *n, gen_val *v)
{
    if (gen_const_value(g, c, n, v) != 0)
        return -1;
    return v->type == MOTH_V_BOOL ? 0 : gen_fail_start(g, n, "a condition is a bool: write x != 0");
}

/* The value of `n`, a constant's: as gen_expr's, but a condition is decided
   here, as gen_branch would decide it, and not made code. Each part of one is
   worked out though another decides it, so what a branch refuses is refused.
   Where a part is no constant, neither is `v`, and the rest is left. */
int gen_const_value(gen_comp *g, gen_code *c, const lang_node *n, gen_val *v)
{
    const lang_node *m = n, *e;
    int in, sg, r = 0;
    gen_val b;

    v->k = 0;
    if (lang_too_deep(g->floor))
        return gen_fail_plain(g, n, "a condition " LANG_TOO_DEEP);
    if (n->kind == N_UNARY && n->op == T_BANG) {
        if (gen_const_bool(g, c, n->a, v) != 0)
            return -1;
        v->k = v->k == 0;
        return 0;
    }
    if (n->kind != N_BINARY || !(n->op == T_ANDAND || n->op == T_OROR || n->op == T_IN || gen_is_compare(n->op)))
        return gen_expr(g, c, n, v);
    if (n->op == T_ANDAND || n->op == T_OROR) {
        while ((e = lang_link(m)) != 0)
            m = e;
        if (gen_const_bool(g, c, m->a, v) != 0)
            return -1;
        for (; v->known == GEN_AT_COMPILE; m = m->up) {
            if (gen_const_bool(g, c, m->b, &b) != 0)
                return -1;
            v->known = b.known;
            v->k = n->op == T_ANDAND ? v->k != 0 && b.k != 0 : v->k != 0 || b.k != 0;
            if (m == n)
                break;
        }
        return 0;
    }
    /* `x in [a, b]` is x == a || x == b */
    in = n->op == T_IN;
    if (gen_const_value(g, c, n->a, v) != 0)
        return -1;
    for (e = in ? n->b->a : n->b; e != 0 && v->known == GEN_AT_COMPILE; e = in ? e->next : 0) {
        if (gen_const_value(g, c, e, &b) != 0 ||
            (sg = gen_compare_sign(g, in ? e : n, in ? T_EQ : n->op, v, &b)) < 0)
            return -1;
        r |= gen_holds(in ? T_EQ : n->op, sg, v->k, b.k);
        v->known = b.known;
    }
    v->k = r;
    v->type = MOTH_V_BOOL;
    return 0;
}
