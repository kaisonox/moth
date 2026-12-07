/* A compiled chunk: its programs, the env they are loaded against, the maps
   that hold its globals and percpu values, and their names. */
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

typedef struct chunk_name {
    const char *name;           /* into the chunk's own copy */
    uint32_t nlen;
    uint8_t percpu;
    uint8_t type;
    uint32_t map, off;
} chunk_name;

struct moth_chunk {
    moth_env env;
    moth_helper *helpers;
    moth_map maps[MOTH_MAX_MAPS];
    moth_map *mapp[MOTH_MAX_MAPS];
    uint32_t nmaps;
    moth_prog progs[GEN_MAX_PROGS];
    uint32_t nprogs;
    uint8_t result[GEN_MAX_PROGS];
    chunk_name *names;
    uint32_t nnames;
};

static uint64_t chunk_fault(moth_exec *x, uint64_t code, uint64_t a2, uint64_t a3,
                            uint64_t a4, uint64_t a5)
{
    (void)a2; (void)a3; (void)a4; (void)a5;
    x->fault = MOTH_FAULT_HELPER;
    x->fault_addr = (LANG_FAULT_TAG << 32) | (uint32_t)code;
    return 0;
}

static const moth_helper chunk_lang_helpers[] = {
    { LANG_H_FAULT, 1, chunk_fault, "fault" },
};
#define CHUNK_NLANG (sizeof(chunk_lang_helpers) / sizeof(chunk_lang_helpers[0]))

moth_lang_fault moth_lang_fault_of(const moth_exec *x)
{
    if (x->fault != MOTH_FAULT_HELPER || (x->fault_addr >> 32) != LANG_FAULT_TAG)
        return MOTH_LANG_NONE;
    return (moth_lang_fault)(uint32_t)x->fault_addr;
}

void moth_chunk_free(moth_chunk *c, const moth_alloc *a)
{
    uint32_t i;

    if (c == 0)
        return;
    for (i = 0; i < c->nprogs; i++)
        moth_unload(&c->progs[i], a);
    for (i = 0; i < c->nmaps; i++)
        moth_map_fini(&c->maps[i], a);
    if (c->helpers != 0)
        a->free(a->ud, c->helpers);
    if (c->names != 0)
        a->free(a->ud, c->names);
    a->free(a->ud, c);
}

/* The names, copied out of the source, which the caller keeps no longer. */
static int chunk_names(moth_chunk *c, const gen_comp *g, const moth_alloc *a)
{
    const gen_global *gl;
    const gen_percpu *pc;
    uint32_t bytes = 0, n = g->nglobals + g->npercpu, i = 0;
    char *text;

    for (gl = g->globals; gl != 0; gl = gl->next)
        bytes += gl->nlen;
    for (pc = g->percpus; pc != 0; pc = pc->next)
        bytes += pc->nlen;
    if (n == 0)
        return 0;
    if ((c->names = a->alloc(a->ud, n * sizeof(chunk_name) + bytes)) == 0)
        return -1;
    text = (char *)(c->names + n);
    /* lists are newest first; a stat reads better in the order of the text */
    for (gl = g->globals; gl != 0; gl = gl->next, i++) {
        chunk_name *cn = &c->names[g->nglobals - 1 - i];

        __builtin_memcpy(text, gl->name, gl->nlen);
        cn->name = text;
        cn->nlen = gl->nlen;
        cn->percpu = 0;
        cn->type = gl->type;
        cn->map = 0;
        cn->off = gl->idx * 8;
        text += gl->nlen;
    }
    for (pc = g->percpus, i = 0; pc != 0; pc = pc->next, i++) {
        chunk_name *cn = &c->names[n - 1 - i];

        __builtin_memcpy(text, pc->name, pc->nlen);
        cn->name = text;
        cn->nlen = pc->nlen;
        cn->percpu = 1;
        cn->type = pc->type;
        cn->map = pc->map;
        cn->off = 0;
        text += pc->nlen;
    }
    c->nnames = n;
    return 0;
}

static int chunk_build(moth_chunk *c, gen_comp *g, const moth_provider *pv,
                       const moth_lang_limits *lim, const moth_alloc *a, moth_lang_error *e)
{
    const gen_percpu *pc;
    uint32_t i, nh = (uint32_t)CHUNK_NLANG + pv->nhelpers;
    moth_error le;

    if ((c->helpers = a->alloc(a->ud, nh * sizeof(*c->helpers))) == 0)
        return lang_fail(e, 0, 0, "no memory for the chunk", 0, 0);
    for (i = 0; i < CHUNK_NLANG; i++)
        c->helpers[i] = chunk_lang_helpers[i];
    for (i = 0; i < pv->nhelpers; i++)
        c->helpers[CHUNK_NLANG + i] = pv->helpers[i];

    /* map 0 holds the globals; one per percpu value after it, at the index gen gave */
    if (moth_map_init(&c->maps[0], MOTH_MAP_ARRAY, 8 * (g->nglobals ? g->nglobals : 1), 1, 1, a) != 0)
        return lang_fail(e, 0, 0, "no memory for the globals", 0, 0);
    c->nmaps = 1 + g->npercpu;
    for (pc = g->percpus; pc != 0; pc = pc->next)
        if (moth_map_init(&c->maps[pc->map], MOTH_MAP_PERCPU_ARRAY, 8, 1,
                          lim->ncpu ? lim->ncpu : 1, a) != 0)
            return lang_fail(e, 0, 0, "no memory for a percpu value", 0, 0);
    for (i = 0; i < c->nmaps; i++)
        c->mapp[i] = &c->maps[i];

    c->env.helpers = c->helpers;
    c->env.nhelpers = nh;
    c->env.maps = c->mapp;
    c->env.nmaps = c->nmaps;
    c->env.ctx_size = g->ctx_size;

    for (i = 0; i < g->nprogs; i++) {
        if (moth_load(&c->progs[i], g->progs[i].insns, g->progs[i].n, &c->env, a, &le) != MOTH_OK) {
            uint32_t n = 0;

            while (le.what != 0 && le.what[n] != 0)
                n++;
            return lang_fail(e, 0, 0, "the VM refused what the compiler made", le.what, n);
        }
        c->result[i] = g->progs[i].answer;
        c->nprogs = i + 1;
    }
    if (chunk_names(c, g, a) != 0)
        return lang_fail(e, 0, 0, "no memory for the chunk", 0, 0);
    return 0;
}

int moth_compile(moth_chunk **out, const char *src, size_t len, const moth_provider *pv,
                 const moth_lang_limits *lim, const moth_alloc *a, moth_lang_error *e)
{
    lang_arena ar = { a, 0, 0, 0 };
    lang_parser *ps;
    lang_node *chunk;
    gen_comp *g = 0;
    moth_chunk *c = 0;
    uint32_t i;
    int rc = -1;

    __builtin_memset(e, 0, sizeof(*e));
    *out = 0;
    ar.cap = lim->arena ? lim->arena : LANG_ARENA_DEFAULT;
    if (len > ar.cap)
        return lang_fail(e, 0, 0, "a chunk longer than the compile arena", 0, 0);
    if ((ps = lang_new(&ar, sizeof(*ps))) == 0 || (g = lang_new(&ar, sizeof(*g))) == 0) {
        lang_fail(e, 0, 0, "no memory to compile", 0, 0);
        goto out;
    }
    lex_init(&ps->lx, src, len, e);
    ps->ar = &ar;
    ps->e = e;
    if (lim->stack != 0)
        ps->floor = (uintptr_t)__builtin_frame_address(0) - lim->stack;
    if ((chunk = parse_chunk(ps)) == 0)
        goto out;
    g->a = a;
    g->ar = &ar;
    g->e = e;
    g->pv = pv;
    g->floor = ps->floor;
    if (gen_chunk(g, chunk) != 0)
        goto out;
    if ((c = a->alloc(a->ud, sizeof(*c))) == 0) {
        lang_fail(e, 0, 0, "no memory for the chunk", 0, 0);
        goto out;
    }
    __builtin_memset(c, 0, sizeof(*c));
    if (chunk_build(c, g, pv, lim, a, e) != 0) {
        moth_chunk_free(c, a);
        goto out;
    }
    *out = c;
    rc = 0;
out:
    if (g != 0)
        for (i = 0; i < GEN_MAX_PROGS; i++)
            if (g->progs[i].insns != 0)
                a->free(a->ud, g->progs[i].insns);
    lang_arena_free(&ar);
    return rc;
}

int moth_chunk_run(moth_chunk *c, moth_exec *x, void *user, uint64_t *answer)
{
    __builtin_memset(x, 0, sizeof(*x));
    x->prog = &c->progs[0];
    x->user = user;
    return moth_run(x, answer);
}

moth_type moth_chunk_result(const moth_chunk *c, uint32_t idx)
{
    return idx < c->nprogs ? (moth_type)c->result[idx] : MOTH_T_VOID;
}

const moth_prog *moth_chunk_prog(const moth_chunk *c, uint32_t idx)
{
    return idx < c->nprogs ? &c->progs[idx] : 0;
}

uint32_t moth_chunk_nprogs(const moth_chunk *c)
{
    return c->nprogs;
}

uint32_t moth_chunk_insns(const moth_chunk *c)
{
    uint32_t i, n = 0;

    for (i = 0; i < c->nprogs; i++)
        n += c->progs[i].n;
    return n;
}

int moth_chunk_name(const moth_chunk *c, uint32_t i, const char **name, uint32_t *namelen,
                    int *percpu, moth_type *type, uint64_t *value)
{
    const chunk_name *cn;
    const moth_map *m;
    uint64_t v = 0;
    uint32_t cpu;

    if (i >= c->nnames)
        return -1;
    cn = &c->names[i];
    m = &c->maps[cn->map];
    if (cn->percpu) {
        for (cpu = 0; cpu < m->ncpu; cpu++)
            v += __atomic_load_n((const uint64_t *)moth_map_value(m, cpu, 0), __ATOMIC_RELAXED);
    } else {
        v = __atomic_load_n((const uint64_t *)((const uint8_t *)moth_map_value(m, 0, 0) + cn->off),
                            __ATOMIC_RELAXED);
    }
    *name = cn->name;
    *namelen = cn->nlen;
    *percpu = cn->percpu;
    *type = (moth_type)cn->type;
    *value = v;
    return 0;
}
