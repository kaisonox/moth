/* SPDX-License-Identifier: GPL-2.0-only */
/* The code generator's when of a literal: its tests of the context, as
   clauses the host is given, and the test its program starts with. gen_int.h
   says how its files divide. */
#include "gen_int.h"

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
    wd = lang_field_width(f->type, &fsg);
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
