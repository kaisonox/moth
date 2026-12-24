/* SPDX-License-Identifier: GPL-2.0-only */
/* Text into a chunk: the compile, from the arena it works in to the programs
   loaded and the names it gives the state. */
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

void moth_chunk_free(moth_chunk *c, const moth_alloc *a)
{
    uint32_t i;

    if (c == 0)
        return;
    /* the slots its programs named: once no name and no chunk holds one, a
       compile may clear it and give it another name. The host frees a chunk
       once no run is inside it, so what its runs stored comes before this */
    for (i = 0; i < c->nslots; i++)
        __atomic_fetch_sub(&c->s->refs[c->slots[i]], 1, __ATOMIC_RELEASE);
    chunk_free(c, a);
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
    uint32_t i, j, n, ntests = 0, nplaces = 0;
    const gen_sym *sym;
    moth_error le;

    c->s = s;
    for (i = 0; i < g->nprogs; i++)
        ntests += g->progs[i].nwhen;
    if (ntests != 0 && (c->tests = a->alloc(a->ud, ntests * sizeof(*c->tests))) == 0)
        return lang_fail(e, 0, 0, "no memory for the chunk's tests", 0, 0);
    if (g->nfaults != 0 && (c->places = a->alloc(a->ud, (size_t)g->nfaults * sizeof(*c->places))) == 0)
        return lang_fail(e, 0, 0, "no memory for the places of the faults", 0, 0);
    for (i = ntests = 0; i < g->nprogs; i++) {
        const gen_code *gc = &g->progs[i];
        chunk_prog *p = &c->progs[i];
        moth_load_err r;

        if ((p->nwhen = gc->nwhen) != 0) {
            p->when = c->tests + ntests;
            __builtin_memcpy(c->tests + ntests, gc->when, p->nwhen * sizeof(*c->tests));
            ntests += p->nwhen;
        }
        for (j = 0; j < g->nfaults; j++)
            if (g->faults[j].prog == i) {
                if (p->nplaces++ == 0)
                    p->places = c->places + nplaces;
                c->places[nplaces].pc = g->faults[j].pc;
                c->places[nplaces].line = g->faults[j].line;
                c->places[nplaces++].col = g->faults[j].col;
            }
        p->reads = g->reads[i];
        p->hands = gc->hands;
        p->result = gc->answer;
        chunk_env(&p->env, s, gc->ctx != 0 ? gc->ctx->size : 0, 8 * gc->nblock, g->max_insns, g->max_cost);
        p->env.owner = c;
        if ((r = moth_load(&p->prog, gc->insns, gc->n, &p->env, a, &le)) != MOTH_OK)
            return lang_fail_load(e, r, &le);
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
    for (sym = g->syms; sym != 0; sym = sym->next)
        for (i = 0; i < (sym->count != 0 ? sym->count : 1); i++) {
            c->slots[c->nslots] = gen_ref(s, sym->kind, sym->idx + i);
            __atomic_fetch_add(&s->refs[c->slots[c->nslots++]], 1, __ATOMIC_RELAXED);
        }
    return 0;
}

static int chunk_compile(moth_chunk **out, moth_state *s, uint32_t space, const char *src, size_t len,
                         const moth_lang_limits *lim, uint32_t unroll, int plain, const moth_alloc *a,
                         moth_lang_error *e)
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
    g->plain = plain != 0;
    if (gen_chunk(g, chunk) != 0)
        goto out;
    if ((c = a->alloc(a->ud, sizeof(*c) + g->nprogs * sizeof(c->progs[0]))) == 0) {
        lang_fail(e, 0, 0, "no memory for the chunk", 0, 0);
        goto out;
    }
    __builtin_memset(c, 0, sizeof(*c) + g->nprogs * sizeof(c->progs[0]));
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

int lang_compile(moth_chunk **out, moth_state *s, uint32_t space, const char *src, size_t len,
                 const moth_lang_limits *lim, uint32_t unroll, const moth_alloc *a, moth_lang_error *e)
{
    return chunk_compile(out, s, space, src, len, lim, unroll, 0, a, e);
}

int lang_compile_plain(moth_chunk **out, moth_state *s, uint32_t space, const char *src, size_t len,
                       const moth_lang_limits *lim, uint32_t unroll, const moth_alloc *a, moth_lang_error *e)
{
    return chunk_compile(out, s, space, src, len, lim, unroll, 1, a, e);
}

int moth_compile(moth_chunk **out, moth_state *s, uint32_t space, const char *src, size_t len,
                 const moth_lang_limits *lim, const moth_alloc *a, moth_lang_error *e)
{
    return lang_compile(out, s, space, src, len, lim, GEN_UNROLL_NODES, a, e);
}

/* ---- what it made ---------------------------------------------------------- */

uint32_t moth_chunk_nprogs(const moth_chunk *c)
{
    return c->nprogs;
}

const moth_prog *moth_chunk_prog(const moth_chunk *c, uint32_t idx)
{
    return idx < c->nprogs ? &c->progs[idx].prog : 0;
}

moth_type moth_chunk_result(const moth_chunk *c, uint32_t idx)
{
    return idx < c->nprogs ? (moth_type)c->progs[idx].result : MOTH_V_VOID;
}

uint32_t moth_chunk_cap_size(const moth_chunk *c, uint32_t idx)
{
    return idx < c->nprogs ? c->progs[idx].env.cap_size : 0;
}

uint64_t moth_chunk_reads(const moth_chunk *c, uint32_t idx)
{
    return idx < c->nprogs ? c->progs[idx].reads : 0;
}

const moth_test *moth_chunk_when(const moth_chunk *c, uint32_t idx, uint32_t *n)
{
    *n = idx < c->nprogs ? c->progs[idx].nwhen : 0;
    return *n != 0 ? c->progs[idx].when : 0;
}

uint32_t moth_chunk_insns(const moth_chunk *c)
{
    uint32_t i, n = 0;

    for (i = 0; i < c->nprogs; i++)
        n += c->progs[i].prog.n;
    return n;
}
