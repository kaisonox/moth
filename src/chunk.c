/* SPDX-License-Identifier: GPL-2.0-only */
/* The state chunks compile against: its names and the tables that hold their
   values. A compiled chunk: its programs, and the envs they are loaded against. */
#include "lang.h"
#include "gen.h"

/* ---- arena ---------------------------------------------------------------- */

void *lang_new(lang_arena *ar, uint32_t n)
{
    struct lang_block *b = ar->head;
    uint8_t *p;

    n = (n + 7u) & ~7u;
    if (b == 0 || b->size - b->used < n) {
        uint32_t size = n > LANG_ARENA_BLOCK ? n : LANG_ARENA_BLOCK;

        if (ar->total + size > ar->cap)
            return 0;
        if ((b = ar->a->alloc(ar->a->ud, sizeof(*b) + size)) == 0)
            return 0;
        b->next = ar->head;
        b->used = 0;
        b->size = size;
        ar->head = b;
        ar->total += size;
    }
    p = (uint8_t *)(b + 1) + b->used;
    b->used += n;
    __builtin_memset(p, 0, n);
    return p;
}

void lang_arena_free(lang_arena *ar)
{
    while (ar->head != 0) {
        struct lang_block *b = ar->head;

        ar->head = b->next;
        ar->a->free(ar->a->ud, b);
    }
}

/* ---- the chunk ------------------------------------------------------------ */

struct moth_chunk {
    moth_env env[GEN_MAX_CAPS + 1];    /* one for each size of block: a program is loaded
                                          against the one of the values it captured */
    moth_prog progs[GEN_MAX_PROGS];
    uint32_t nprogs;
    uint8_t result[GEN_MAX_PROGS];
    moth_test *tests;           /* every program's when, one after another */
    uint32_t when_at[GEN_MAX_PROGS], nwhen[GEN_MAX_PROGS];
    gen_fault *faults;          /* every program's, each laid out: `prog` and `pc` */
    uint32_t nfaults;
    uint32_t *refs;             /* the state's counts, which outlive the chunk */
    uint32_t *slots;            /* where in them the count of each slot its programs name is */
    uint32_t nslots;            /* each holding one of those counts */
};

static uint64_t chunk_fault(moth_exec *x, uint64_t code, uint64_t a2, uint64_t a3,
                            uint64_t a4, uint64_t a5)
{
    (void)a2; (void)a3; (void)a4; (void)a5;
    x->fault = MOTH_FAULT_HELPER;
    x->fault_addr = (LANG_FAULT_TAG << 32) | (uint32_t)code;
    return 0;
}

/* Every lane's copy of a percpu slot, each read whole, while functions may
   still be adding to them. */
static uint64_t chunk_sum(moth_exec *x, uint64_t slot, uint64_t a2, uint64_t a3,
                          uint64_t a4, uint64_t a5)
{
    const moth_env *env = x->prog->env;
    const moth_map *m;
    uint64_t v = 0;
    uint32_t lane;

    (void)a2; (void)a3; (void)a4; (void)a5;
    if (env->nmaps <= MOTH_K_PERCPU || slot >= env->maps[MOTH_K_PERCPU]->value_size / 8) {
        x->fault = MOTH_FAULT_HELPER;
        return 0;
    }
    m = env->maps[MOTH_K_PERCPU];
    for (lane = 0; lane < m->nlanes; lane++)
        v += __atomic_load_n((const uint64_t *)moth_map_value(m, lane, 0) + slot, __ATOMIC_RELAXED);
    return v;
}

uint32_t lang_hostfn_params(const moth_hostfn *f)
{
    uint32_t n = 0;

    while (n < 5 && f->params[n] != MOTH_V_VOID)
        n++;
    return n;
}

/* A host function the state can number and a compile can call: named, with
   its C function, flags it knows, a value or a parameter's kind for each of
   its parameters, a value for its result, and no more parameters left out
   than it has. */
static int chunk_hostfn_ok(const moth_hostfn *f)
{
    uint32_t p, n = lang_hostfn_params(f);

    if (f->name == 0 || f->fn == 0 || (f->flags & ~(MOTH_AT_TOP | MOTH_AT_FN | MOTH_FAILS)) != 0 ||
        f->nopt > n || f->result > MOTH_V_HANDLE)
        return 0;
    for (p = 0; p < n; p++)
        if (f->params[p] > MOTH_P_U8_ARRAY)
            return 0;
    for (; p < 5; p++)
        if (f->params[p] != MOTH_V_VOID)
            return 0;
    return 1;
}

static const moth_helper chunk_lang_helpers[] = {
    { LANG_H_FAULT, 1, chunk_fault, "fault" },
    { LANG_H_SUM, 1, chunk_sum, "sum" },        /* its cost is the state's lanes */
};
#define CHUNK_NLANG (sizeof(chunk_lang_helpers) / sizeof(chunk_lang_helpers[0]))

/* ---- a literal's when, as the host tests it ------------------------------- */

const moth_test *moth_chunk_when(const moth_chunk *c, uint32_t idx, uint32_t *n)
{
    *n = 0;
    if (idx >= c->nprogs || c->nwhen[idx] == 0)
        return 0;
    *n = c->nwhen[idx];
    return c->tests + c->when_at[idx];
}

/* What a test compares: the field as the body loads it, little-endian or
   big as it is stored, its sign extended; the conversion's low bits, extended
   as it says; and the mask. */
uint64_t chunk_when_value(const moth_test *t, const uint8_t *ctx)
{
    int sg;
    uint32_t w = gen_field_width(t->type, &sg), i;
    uint64_t v = 0;

    for (i = 0; i < w; i++)
        v |= (uint64_t)ctx[t->off + i] << (8 * ((t->type & MOTH_BE) ? w - 1 - i : i));
    if (sg && w < 8 && ((v >> (8 * w - 1)) & 1))
        v |= ~0ULL << (8 * w);
    if (t->conv != 0 && (w = gen_field_width(t->conv, &sg)) < 8) {
        v &= (1ULL << (8 * w)) - 1;
        if (sg && ((v >> (8 * w - 1)) & 1))
            v |= ~0ULL << (8 * w);
    }
    return v & t->mask;
}

/* A test of MOTH_CAP not bound has no value to compare with: it holds. */
static int chunk_when_holds(const moth_test *t, const uint8_t *ctx)
{
    uint64_t v = chunk_when_value(t, ctx), k = t->k;
    int sg = (t->cmp & MOTH_SIGNED) != 0;

    switch (t->cmp & (0x0f | MOTH_CAP)) {
    case MOTH_EQ: return v == k;
    case MOTH_NE: return v != k;
    case MOTH_LT: return sg ? (int64_t)v < (int64_t)k : v < k;
    case MOTH_LE: return sg ? (int64_t)v <= (int64_t)k : v <= k;
    case MOTH_GT: return sg ? (int64_t)v > (int64_t)k : v > k;
    case MOTH_GE: return sg ? (int64_t)v >= (int64_t)k : v >= k;
    default: return 1;
    }
}

void moth_when_bind(const moth_test *t, uint32_t n, const void *cap, moth_test *out)
{
    uint32_t i;

    for (i = 0; i < n; i++) {
        out[i] = t[i];
        if (cap != 0 && (out[i].cmp & MOTH_CAP)) {
            __builtin_memcpy(&out[i].k, (const uint8_t *)cap + t[i].k, sizeof(out[i].k));
            out[i].cmp &= (uint8_t)~MOTH_CAP;
        }
    }
}

int moth_when_pass(const moth_test *t, uint32_t n, const void *ctx)
{
    uint32_t i;
    int clause = 0;

    for (i = 0; i < n; i++) {
        clause |= chunk_when_holds(&t[i], ctx);
        if (!(t[i].cmp & MOTH_OR)) {
            if (!clause)
                return 0;
            clause = 0;
        }
    }
    return 1;
}

moth_lang_fault moth_lang_fault_of(const moth_exec *x)
{
    if (x->fault != MOTH_FAULT_HELPER || (x->fault_addr >> 32) != LANG_FAULT_TAG)
        return MOTH_LANG_NONE;
    return (moth_lang_fault)(uint32_t)x->fault_addr;
}

int moth_chunk_where(const moth_chunk *c, const moth_exec *x, uint32_t *line, uint32_t *col)
{
    uint32_t idx, i;

    if (moth_lang_fault_of(x) == MOTH_LANG_NONE)
        return 0;
    for (idx = 0; idx < c->nprogs && x->prog != &c->progs[idx]; idx++)
        ;
    for (i = 0; i < c->nfaults; i++)
        if (c->faults[i].prog == idx && c->faults[i].pc == x->fault_pc) {
            *line = c->faults[i].line;
            *col = c->faults[i].col;
            return 1;
        }
    return 0;
}

void moth_chunk_free(moth_chunk *c, const moth_alloc *a)
{
    uint32_t i;

    if (c == 0)
        return;
    for (i = 0; i < c->nprogs; i++)
        moth_unload(&c->progs[i], a);
    if (c->tests != 0)
        a->free(a->ud, c->tests);
    if (c->faults != 0)
        a->free(a->ud, c->faults);
    /* the slots its programs named: once no name and no chunk holds one, a
       compile may clear it and give it another name. The host frees a chunk
       once no run is inside it, so what its runs stored comes before this */
    for (i = 0; i < c->nslots; i++)
        __atomic_fetch_sub(&c->refs[c->slots[i]], 1, __ATOMIC_RELEASE);
    if (c->slots != 0)
        a->free(a->ud, c->slots);
    a->free(a->ud, c);
}

/* ---- the state ------------------------------------------------------------ */

int moth_state_new(moth_state **out, const moth_state_config *cfg, const moth_alloc *a)
{
    static const moth_provider none = { 0, 0, 0, 0 };
    const moth_provider *pv = cfg->provider != 0 ? cfg->provider : &none;
    uint32_t nglobals = cfg->globals, npercpu = cfg->percpu, nlanes = cfg->lanes, flags = cfg->flags;
    moth_state *s;
    uint32_t i;

    *out = 0;
    if (nglobals > LANG_MAX_SLOTS || npercpu > LANG_MAX_SLOTS || (npercpu != 0 && nlanes == 0) ||
        (flags & ~MOTH_LANES_OWNED) != 0)
        return -1;
    for (i = 0; i < pv->nfns; i++)
        if (!chunk_hostfn_ok(&pv->fns[i]))
            return -1;
    if ((s = a->alloc(a->ud, sizeof(*s))) == 0)
        return -1;
    __builtin_memset(s, 0, sizeof(*s));
    s->pv = pv;
    s->flags = flags;
    s->cap[MOTH_K_GLOBAL] = nglobals;
    s->cap[MOTH_K_PERCPU] = npercpu;
    s->nhelpers = (uint32_t)CHUNK_NLANG + pv->nfns;
    if ((s->helpers = a->alloc(a->ud, s->nhelpers * sizeof(*s->helpers))) == 0)
        goto fail;
    for (i = 0; i < CHUNK_NLANG; i++) {
        s->helpers[i] = chunk_lang_helpers[i];
        if (s->helpers[i].id == LANG_H_SUM && nlanes > 1)
            s->helpers[i].cost = nlanes;
    }
    for (i = 0; i < pv->nfns; i++) {
        s->helpers[CHUNK_NLANG + i].id = LANG_HOSTFN_ID(i);
        s->helpers[CHUNK_NLANG + i].cost = pv->fns[i].cost;
        s->helpers[CHUNK_NLANG + i].fn = pv->fns[i].fn;
        s->helpers[CHUNK_NLANG + i].name = pv->fns[i].name;
    }
    if (nglobals + npercpu != 0) {
        if ((s->names = a->alloc(a->ud, (nglobals + npercpu) * sizeof(*s->names))) == 0 ||
            (s->refs = a->alloc(a->ud, (nglobals + npercpu) * sizeof(*s->refs))) == 0)
            goto fail;
        __builtin_memset(s->refs, 0, (nglobals + npercpu) * sizeof(*s->refs));
    }
    /* a table of no slots is one a program never names; the VM wants a map */
    if (moth_map_init(&s->maps[MOTH_K_GLOBAL], MOTH_MAP_ARRAY, 8 * (nglobals ? nglobals : 1), 1, 1, a) != 0)
        goto fail;
    s->nmaps = 1;
    if (npercpu != 0) {
        if (moth_map_init(&s->maps[MOTH_K_PERCPU], MOTH_MAP_PERCPU_ARRAY, 8 * npercpu, 1, nlanes, a) != 0)
            goto fail;
        s->nmaps = GEN_NKINDS;
    }
    for (i = 0; i < s->nmaps; i++)
        s->mapp[i] = &s->maps[i];
    *out = s;
    return 0;
fail:
    moth_state_free(s, a);
    return -1;
}

void moth_state_free(moth_state *s, const moth_alloc *a)
{
    uint32_t i;

    if (s == 0)
        return;
    for (i = 0; i < s->nnames; i++)
        a->free(a->ud, s->names[i].name);
    for (i = 0; i < MOTH_MAX_MAPS; i++)
        moth_map_fini(&s->maps[i], a);
    if (s->names != 0)
        a->free(a->ud, s->names);
    if (s->refs != 0)
        a->free(a->ud, s->refs);
    if (s->helpers != 0)
        a->free(a->ud, s->helpers);
    a->free(a->ud, s);
}

/* Slot `idx` of `kind` as a new name finds it: 0, on every lane's copy. */
static void chunk_clear(moth_state *s, uint8_t kind, uint32_t idx)
{
    const moth_map *m = &s->maps[kind];
    uint32_t lane;

    for (lane = 0; lane < m->nlanes; lane++)
        __builtin_memset(m->data + (uint64_t)lane * m->stride + 8u * idx, 0, 8);
}

/* The names a chunk declared that the state did not have, in the order of
   the text, the globals before the percpu values, each holding its slot. A
   slot given before, which no name and no chunk held, starts at 0 again.
   All of them, or none. */
static int chunk_commit(moth_state *s, const gen_comp *g, const moth_alloc *a)
{
    /* where a kind's new names start */
    uint32_t at[GEN_NKINDS], base = s->nnames, n = 0, i;
    const gen_sym *sym;
    chunk_name *cn;

    for (i = 0; i < GEN_NKINDS; i++) {
        at[i] = base + n;
        n += g->ndecl[i];
    }
    if (n != 0)
        __builtin_memset(&s->names[base], 0, n * sizeof(*s->names));
    for (sym = g->syms; sym != 0; sym = sym->next) {
        if (!sym->added)
            continue;                   /* a name the state already had */
        cn = &s->names[at[sym->kind] + sym->seq];
        cn->nlen = sym->nlen;
        cn->space = g->space;
        cn->kind = sym->kind;
        cn->type = sym->type;
        cn->slot = sym->idx;
        cn->count = sym->count;
        if ((cn->name = a->alloc(a->ud, sym->nlen)) == 0)
            goto fail;
        __builtin_memcpy(cn->name, sym->name, sym->nlen);
    }
    for (sym = g->syms; sym != 0; sym = sym->next) {
        if (!sym->added)
            continue;
        for (i = 0; i < (sym->count != 0 ? sym->count : 1); i++) {
            if (sym->idx + i < s->used[sym->kind])
                chunk_clear(s, sym->kind, sym->idx + i);
            __atomic_fetch_add(&s->refs[gen_ref(s, sym->kind, sym->idx + i)], 1, __ATOMIC_RELAXED);
        }
    }
    s->nnames += n;
    for (i = 0; i < GEN_NKINDS; i++)
        s->used[i] += g->nfresh[i];
    return 0;
fail:
    for (i = base; i < base + n; i++)
        if (s->names[i].name != 0)
            a->free(a->ud, s->names[i].name);
    return -1;
}

static int chunk_build(moth_chunk *c, moth_state *s, gen_comp *g, const moth_alloc *a,
                       moth_lang_error *e)
{
    uint32_t i, n, ntests = 0;
    const gen_sym *sym;
    moth_error le;

    for (i = 0; i < g->nprogs; i++)
        ntests += g->progs[i].nwhen;
    if (ntests != 0 && (c->tests = a->alloc(a->ud, ntests * sizeof(*c->tests))) == 0)
        return lang_fail(e, 0, 0, "no memory for the chunk's tests", 0, 0);
    for (i = ntests = 0; i < g->nprogs; i++) {
        c->when_at[i] = ntests;
        c->nwhen[i] = g->progs[i].nwhen;
        if (c->nwhen[i] != 0)
            __builtin_memcpy(c->tests + ntests, g->progs[i].when, c->nwhen[i] * sizeof(*c->tests));
        ntests += c->nwhen[i];
    }
    c->faults = g->faults;      /* the chunk's from here, and freed with it */
    c->nfaults = g->nfaults;
    g->faults = 0;

    for (i = 0; i <= GEN_MAX_CAPS; i++) {
        c->env[i].owner = c;
        c->env[i].helpers = s->helpers;
        c->env[i].nhelpers = s->nhelpers;
        c->env[i].maps = s->mapp;
        c->env[i].nmaps = s->nmaps;
        c->env[i].ctx_size = g->ctx_size;
        c->env[i].max_insns = g->max_insns;
        c->env[i].max_cost = g->max_cost;
        c->env[i].cap_size = 8 * i;
    }

    for (i = 0; i < g->nprogs; i++) {
        moth_load_err r = moth_load(&c->progs[i], g->progs[i].insns, g->progs[i].n,
                                    &c->env[g->progs[i].nblock], a, &le);

        if (r == MOTH_E_COST)
            return lang_fail(e, 0, 0, "a program whose longest run passes the steps a run may take: "
                                      "lower a loop's max, or raise the limits' cost", 0, 0);
        if (r != MOTH_OK) {
            uint32_t n = 0;

            while (le.what != 0 && le.what[n] != 0)
                n++;
            return lang_fail(e, 0, 0, "the VM refused what the compiler made", le.what, n);
        }
        c->result[i] = g->progs[i].answer;
        c->nprogs = i + 1;
    }
    /* every name of the state it reaches holds its slot while the chunk lives */
    n = 0;
    for (sym = g->syms; sym != 0; sym = sym->next)
        n += sym->count != 0 ? sym->count : 1;
    if (n != 0 && (c->slots = a->alloc(a->ud, n * sizeof(*c->slots))) == 0)
        return lang_fail(e, 0, 0, "no memory for the chunk's slots", 0, 0);
    if (chunk_commit(s, g, a) != 0)
        return lang_fail(e, 0, 0, "no memory for the chunk's names", 0, 0);
    c->refs = s->refs;
    for (sym = g->syms; sym != 0; sym = sym->next)
        for (i = 0; i < (sym->count != 0 ? sym->count : 1); i++) {
            c->slots[c->nslots] = gen_ref(s, sym->kind, sym->idx + i);
            __atomic_fetch_add(&c->refs[c->slots[c->nslots++]], 1, __ATOMIC_RELAXED);
        }
    return 0;
}

int lang_compile(moth_chunk **out, moth_state *s, uint32_t space, const char *src, size_t len,
                 const moth_lang_limits *lim, uint32_t unroll, const moth_alloc *a, moth_lang_error *e)
{
    lang_arena ar = { a, 0, 0, 0 };
    uint32_t arena = lim != 0 ? lim->arena : 0;      /* no limits is every default */
    uint32_t stack = lim != 0 ? lim->stack : 0;
    uint32_t insns = lim != 0 && lim->insns != 0 ? lim->insns : MOTH_MAX_INSNS;
    lang_parser *ps;
    lang_node *chunk;
    gen_comp *g = 0;
    moth_chunk *c = 0;
    uint32_t i;
    int rc = -1;

    __builtin_memset(e, 0, sizeof(*e));
    *out = 0;
    if (insns > MOTH_INSNS_LIMIT)
        return lang_fail(e, 0, 0, "a program may have at most MOTH_INSNS_LIMIT instructions", 0, 0);
    ar.cap = arena ? arena : LANG_ARENA_DEFAULT;
    if (len > ar.cap)
        return lang_fail(e, 0, 0, "a chunk longer than the compile arena", 0, 0);
    if ((ps = lang_new(&ar, sizeof(*ps))) == 0 || (g = lang_new(&ar, sizeof(*g))) == 0) {
        lang_fail(e, 0, 0, "no memory to compile", 0, 0);
        goto out;
    }
    lex_init(&ps->lx, src, len, e);
    ps->ar = &ar;
    ps->e = e;
    if (stack != 0)
        ps->floor = (uintptr_t)__builtin_frame_address(0) - stack;
    if ((chunk = parse_chunk(ps)) == 0)
        goto out;
    g->a = a;
    g->ar = &ar;
    g->e = e;
    g->pv = s->pv;
    g->s = s;
    g->space = space;
    g->floor = ps->floor;
    g->max_insns = insns;
    g->max_cost = lim != 0 ? lim->cost : 0;
    g->unroll = unroll;
    if (gen_chunk(g, chunk) != 0)
        goto out;
    if ((c = a->alloc(a->ud, sizeof(*c))) == 0) {
        lang_fail(e, 0, 0, "no memory for the chunk", 0, 0);
        goto out;
    }
    __builtin_memset(c, 0, sizeof(*c));
    if (chunk_build(c, s, g, a, e) != 0) {
        moth_chunk_free(c, a);
        goto out;
    }
    *out = c;
    rc = 0;
out:
    if (g != 0) {
        gen_ool *o;

        for (i = 0; i < GEN_MAX_PROGS; i++)
            if (g->progs[i].insns != 0)
                a->free(a->ud, g->progs[i].insns);
        for (o = g->ools; o != 0; o = o->all)
            if (o->code.insns != 0)
                a->free(a->ud, o->code.insns);
        if (g->faults != 0)
            a->free(a->ud, g->faults);
    }
    lang_arena_free(&ar);
    return rc;
}

int moth_compile(moth_chunk **out, moth_state *s, uint32_t space, const char *src, size_t len,
                 const moth_lang_limits *lim, const moth_alloc *a, moth_lang_error *e)
{
    return lang_compile(out, s, space, src, len, lim, GEN_UNROLL_NODES, a, e);
}

/* A run of program idx of `c`, given `in`, ended: how, into *r. */
static int chunk_run(const moth_chunk *c, uint32_t idx, const void *cap, const moth_input *in,
                     moth_result *r)
{
    moth_exec x;
    int rc;

    __builtin_memset(&x, 0, sizeof(x));
    __builtin_memset(r, 0, sizeof(*r));
    x.prog = &c->progs[idx];
    x.ctx = in->ctx;
    x.cap = cap;
    x.lane = in->lane;
    x.user = in->user;
    rc = moth_run(&x, &r->answer);
    r->steps = x.steps;
    r->fault = x.fault;
    r->fault_pc = x.fault_pc;
    r->fault_addr = x.fault_addr;
    r->lang = moth_lang_fault_of(&x);
    if (r->lang != MOTH_LANG_NONE)
        moth_chunk_where(c, &x, &r->line, &r->col);
    return rc;
}

int moth_chunk_run(moth_chunk *c, void *user, moth_result *r)
{
    moth_input in = { 0, 0, user };

    return chunk_run(c, 0, 0, &in, r);
}

/* A function a host function took, kept: its program, its block copied,
   and its when, each test of a name it captured given its value. */
struct moth_fn {
    const moth_chunk *c;
    uint32_t prog;
    uint32_t nwhen;
    moth_test *when;            /* after the block, in the same allocation */
    uint8_t cap[];
};

int moth_fn_keep(moth_fn **out, const moth_exec *x, uint64_t prog, uint64_t cap, const moth_alloc *a)
{
    const moth_chunk *c = x->prog != 0 && x->prog->env != 0 ? x->prog->env->owner : 0;
    const moth_test *t;
    uint32_t size, n;
    moth_fn *f;

    *out = 0;
    if (c == 0 || prog == 0 || prog >= c->nprogs)
        return -1;
    size = c->progs[prog].env->cap_size;
    if ((size != 0) != (cap != 0))
        return -1;
    t = moth_chunk_when(c, (uint32_t)prog, &n);
    if ((f = a->alloc(a->ud, sizeof(*f) + size + n * sizeof(*t))) == 0)
        return -1;
    f->c = c;
    f->prog = (uint32_t)prog;
    f->nwhen = n;
    f->when = (moth_test *)(f->cap + size);    /* the block is a multiple of 8 bytes */
    if (size != 0)
        __builtin_memcpy(f->cap, (const void *)(uintptr_t)cap, size);
    moth_when_bind(t, n, size != 0 ? f->cap : 0, f->when);
    *out = f;
    return 0;
}

int moth_fn_run(const moth_fn *f, const moth_input *in, moth_result *r)
{
    return chunk_run(f->c, f->prog, f->c->progs[f->prog].env->cap_size != 0 ? f->cap : 0, in, r);
}

moth_type moth_fn_result(const moth_fn *f)
{
    return (moth_type)f->c->result[f->prog];
}

const moth_test *moth_fn_when(const moth_fn *f, uint32_t *n)
{
    *n = f->nwhen;
    return f->nwhen != 0 ? f->when : 0;
}

void moth_fn_free(moth_fn *f, const moth_alloc *a)
{
    if (f != 0)
        a->free(a->ud, f);
}

moth_type moth_chunk_result(const moth_chunk *c, uint32_t idx)
{
    return idx < c->nprogs ? (moth_type)c->result[idx] : MOTH_V_VOID;
}

const moth_prog *moth_chunk_prog(const moth_chunk *c, uint32_t idx)
{
    return idx < c->nprogs ? &c->progs[idx] : 0;
}

uint32_t moth_chunk_nprogs(const moth_chunk *c)
{
    return c->nprogs;
}

uint32_t moth_chunk_cap_size(const moth_chunk *c, uint32_t idx)
{
    return idx < c->nprogs ? c->progs[idx].env->cap_size : 0;
}

uint32_t moth_chunk_insns(const moth_chunk *c)
{
    uint32_t i, n = 0;

    for (i = 0; i < c->nprogs; i++)
        n += c->progs[i].n;
    return n;
}

/* Slot `slot` of `kind`, summed over every lane for a percpu one, each copy
   read whole while functions may still be writing it. */
static uint64_t chunk_slot_value(const moth_state *s, uint8_t kind, uint32_t slot)
{
    const moth_map *m = &s->maps[kind];
    uint64_t v = 0;
    uint32_t lane;

    for (lane = 0; lane < (kind == MOTH_K_PERCPU ? m->nlanes : 1); lane++)
        v += __atomic_load_n((const uint64_t *)moth_map_value(m, lane, 0) + slot, __ATOMIC_RELAXED);
    return v;
}

int moth_state_name(const moth_state *s, uint32_t i, moth_name *out)
{
    const chunk_name *cn;

    if (i >= s->nnames)
        return -1;
    cn = &s->names[i];
    out->name = cn->name;
    out->len = cn->nlen;
    out->space = cn->space;
    out->kind = (moth_kind)cn->kind;
    out->type = (moth_type)cn->type;
    out->count = cn->count;
    out->value = chunk_slot_value(s, cn->kind, cn->slot);
    return 0;
}

int moth_state_find(const moth_state *s, uint32_t space, const char *name, uint32_t len, moth_name *out)
{
    uint32_t i;

    for (i = 0; i < s->nnames && i <= INT32_MAX; i++)
        if (s->names[i].space == space && s->names[i].nlen == len && lang_same(s->names[i].name, name, len))
            return moth_state_name(s, i, out) == 0 ? (int)i : -1;
    return -1;
}

int moth_state_elem(const moth_state *s, uint32_t i, uint32_t elem, uint64_t *out)
{
    const chunk_name *cn;

    if (i >= s->nnames)
        return -1;
    cn = &s->names[i];
    if (elem >= (cn->count != 0 ? cn->count : 1))
        return -1;
    *out = chunk_slot_value(s, cn->kind, cn->slot + elem);
    return 0;
}

void moth_state_forget(moth_state *s, uint32_t space, const moth_alloc *a)
{
    uint32_t i, j, n = 0;

    for (i = 0; i < s->nnames; i++) {
        if (s->names[i].space == space) {
            for (j = 0; j < (s->names[i].count != 0 ? s->names[i].count : 1); j++)
                __atomic_fetch_sub(&s->refs[gen_ref(s, s->names[i].kind, s->names[i].slot + j)], 1,
                                   __ATOMIC_RELEASE);
            a->free(a->ud, s->names[i].name);
            continue;
        }
        s->names[n++] = s->names[i];
    }
    s->nnames = n;
}
