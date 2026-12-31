/* SPDX-License-Identifier: GPL-2.0-only */
/* The state chunks compile against and functions run on: its provider's
   functions and the language's own as the VM's helpers, the tables that hold
   its values, and its names, read and forgotten. A compile gives it names
   (chunk.c). */
#include "chunk.h"

/* ---- errors and names, which the compiler shares -------------------------- */

int lang_fail(moth_lang_error *e, uint32_t line, uint32_t col, const char *what,
              const char *name, uint32_t namelen)
{
    if (e != 0 && e->what == 0) {
        e->line = line;
        e->col = col;
        e->what = what;
        e->name = name;
        e->namelen = name != 0 ? namelen : 0;
    }
    return -1;
}

/* A program of the compiler's that the load refused. */
int lang_fail_load(moth_lang_error *e, moth_load_err r, const moth_error *le)
{
    if (r == MOTH_E_COST)
        return lang_fail(e, 0, 0, "a program whose longest run passes the steps a run may take: "
                                  "lower a loop's max, or raise the limits' cost", 0, 0);
    if (r == MOTH_E_SIZE)
        return lang_fail(e, 0, 0, "a program past the instructions it may have", 0, 0);
    return lang_fail(e, 0, 0, "the VM refused what the compiler made", le->what,
                     le->what != 0 ? lang_len(le->what) : 0);
}

int lang_eq(const char *a, uint32_t alen, const char *z)
{
    uint32_t i;

    for (i = 0; i < alen; i++)
        if (z[i] == 0 || z[i] != a[i])
            return 0;
    return z[alen] == 0;
}

int lang_same(const char *a, const char *b, uint32_t n)
{
    uint32_t i;

    for (i = 0; i < n; i++)
        if (a[i] != b[i])
            return 0;
    return 1;
}

uint32_t lang_len(const char *z)
{
    uint32_t n = 0;

    while (z[n] != 0)
        n++;
    return n;
}

/* ---- the helpers ---------------------------------------------------------- */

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
        if (f->params[p] > MOTH_P_U8_ARRAY && f->params[p] != MOTH_P_S64_ARRAY)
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

/* ---- the state ------------------------------------------------------------ */

/* The slots a table of `n` has: a table of none is one a program never names,
   and the VM wants a map. */
static uint32_t state_slots(uint32_t n)
{
    return n != 0 ? n : 1;
}

/* 0, or -1 for a config whose tables or flags no state is made with. */
static int state_config_ok(const moth_state_config *cfg)
{
    return cfg->globals <= LANG_MAX_SLOTS && cfg->percpu <= LANG_MAX_SLOTS &&
           (cfg->percpu == 0 || cfg->lanes != 0) && (cfg->flags & ~MOTH_LANES_OWNED) == 0 ? 0 : -1;
}

size_t moth_state_tables(const moth_state_config *cfg)
{
    uint64_t pc = 0;

    if (state_config_ok(cfg) != 0)
        return 0;
    if (cfg->percpu != 0 &&
        (pc = moth_map_bytes(MOTH_MAP_PERCPU_ARRAY, 8 * cfg->percpu, 1, cfg->lanes)) == 0)
        return 0;
    return (size_t)(moth_map_bytes(MOTH_MAP_ARRAY, 8 * state_slots(cfg->globals), 1, 1) + pc);
}

/* One of the state's tables, a value of `slots` slots: at *at in the host's
   memory, which it is moved past, or the allocator's where *at is 0. */
static int state_table(moth_map *m, moth_map_type type, uint32_t slots, uint32_t nlanes, uint8_t **at,
                       const moth_alloc *a)
{
    if (*at == 0)
        return moth_map_init(m, type, 8 * slots, 1, nlanes, a);
    if (moth_map_over(m, type, 8 * slots, 1, nlanes, *at) != 0)
        return -1;
    *at += m->stride * m->nlanes;
    return 0;
}

int moth_state_new(moth_state **out, const moth_state_config *cfg, const moth_alloc *a)
{
    static const moth_provider none = { 0, 0, 0, 0 };
    const moth_provider *pv = cfg->provider != 0 ? cfg->provider : &none;
    uint32_t nglobals = cfg->globals, npercpu = cfg->percpu, nlanes = cfg->lanes;
    uint8_t *tables = cfg->tables;
    moth_state *s;
    uint32_t i;

    *out = 0;
    if (state_config_ok(cfg) != 0)
        return -1;
    for (i = 0; i < pv->nfns; i++)
        if (!chunk_hostfn_ok(&pv->fns[i]))
            return -1;
    if ((s = a->alloc(a->ud, sizeof(*s))) == 0)
        return -1;
    __builtin_memset(s, 0, sizeof(*s));
    s->pv = pv;
    s->flags = cfg->flags;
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
    if (state_table(&s->maps[MOTH_K_GLOBAL], MOTH_MAP_ARRAY, state_slots(nglobals), 1, &tables, a) != 0)
        goto fail;
    s->nmaps = 1;
    if (npercpu != 0) {
        if (state_table(&s->maps[MOTH_K_PERCPU], MOTH_MAP_PERCPU_ARRAY, npercpu, nlanes, &tables, a) != 0)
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

/* What a program of the state's reaches: the state's helpers and tables, a
   context and a block of these sizes, and these limits. */
void chunk_env(moth_env *env, const moth_state *s, uint32_t ctx_size, uint32_t cap_size,
               uint32_t max_insns, uint64_t max_cost)
{
    __builtin_memset(env, 0, sizeof(*env));
    env->helpers = s->helpers;
    env->nhelpers = s->nhelpers;
    env->maps = s->mapp;
    env->nmaps = s->nmaps;
    env->ctx_size = ctx_size;
    env->cap_size = cap_size;
    env->max_insns = max_insns;
    env->max_cost = max_cost;
}

/* ---- its names ------------------------------------------------------------- */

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
