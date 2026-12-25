/* SPDX-License-Identifier: GPL-2.0-only */
/* libFuzzer: any bytes as a chunk. What compiles must load, and its top
   level and every function the host keeps must run to EXIT or to a fault, under ASan and
   UBSan; what does not compile must say where. And a chunk means the same
   however its loops compile: unrolled, repeated by the VM, or as moth_compile
   chooses, down to the place of a fault; and whether its host tests a function's `when` before running it
   or not; and an index of its functions by their `when` finds what testing
   each one does; and a function reads no field of its context that
   moth_fn_reads leaves out; and a function packed and unpacked over the same
   memory, on a side whose provider holds only what it calls, is the same function,
   and hands the host the same functions as it runs. */
#include <stdlib.h>
#include <string.h>

#include "moth.h"
#include "../src/gen.h"

#define FZ_KEEP 1
#include "host.h"

#define FZ_TAKES    32      /* the functions the host keeps of one chunk */

#if FZ_TAKES < GEN_MAX_PROGS
#error "the host keeps fewer functions than a chunk has programs"
#endif

/* A function the host took: its program, and the function, kept. */
typedef struct fz_take {
    uint32_t prog;
    moth_fn *fn;
} fz_take;

/* The functions the host took as the top level ran, or one of its own, in
   that order: every one counted, the first FZ_TAKES kept. A program none of
   them is, as one whose call the top level never reached, runs with a block
   of zeros. `c` is 0 for a run of one unpacked, whose chunk is no host's. */
typedef struct fz_keeps {
    const moth_chunk *c;
    uint32_t n;
    fz_take take[FZ_TAKES];
    uint8_t kept[GEN_MAX_PROGS];
} fz_keeps;

/* A function the host takes: its program a function's, and its block there
   exactly when the program has one, which moth_fn_keep then keeps. Its
   handle is the order it was taken; in a run that keeps none, its program. */
static uint64_t fz_keep(moth_exec *x, uint64_t prog, uint64_t cap)
{
    fz_keeps *k = x->user;
    uint32_t size;
    fz_take *t;

    if (k == 0)
        return prog + 1;
    if (prog == 0 || prog >= moth_chunk_nprogs(x->prog->env->owner) ||
        (k->c != 0 && x->prog->env->owner != k->c))
        abort();
    size = moth_chunk_cap_size(x->prog->env->owner, (uint32_t)prog);
    if ((cap != 0) != (size != 0) || size > 8 * GEN_MAX_CAPS)
        abort();
    if (k->n < FZ_TAKES) {
        t = &k->take[k->n];
        t->prog = (uint32_t)prog;
        if (moth_fn_keep(&t->fn, x, prog, cap, &A) != 0)
            abort();
        k->kept[prog] = 1;
    }
    return ++k->n;
}

static void fz_drop(fz_keeps *k)
{
    uint32_t i;

    for (i = 0; i < k->n && i < FZ_TAKES; i++)
        moth_fn_free(k->take[i].fn, &A);
}

static uint32_t fz_nkept(const fz_keeps *k)
{
    return k->n < FZ_TAKES ? k->n : FZ_TAKES;
}

/* Every name's value in `s`, each element of an array's, as many as fit;
   how many. */
static uint32_t fz_values(const moth_state *s, uint64_t *v, uint32_t max)
{
    uint32_t i, e, n = 0;

    for (i = 0; n < max && moth_state_elem(s, i, 0, &v[n]) == 0; i++)
        for (n++, e = 1; n < max && moth_state_elem(s, i, e, &v[n]) == 0; e++)
            n++;
    return n;
}

/* A run of program idx of `c`, which no function the host keeps is, with a
   block of zeros, as moth_fn_run would run it: how it ended, into *r. */
static int fz_raw_run(const moth_chunk *c, uint32_t idx, const void *ctx, uint32_t cpu, moth_result *r)
{
    static const uint8_t zero[8 * GEN_MAX_CAPS];
    moth_exec x;
    int rc;

    memset(&x, 0, sizeof(x));
    memset(r, 0, sizeof(*r));
    x.prog = moth_chunk_prog(c, idx);
    x.ctx = ctx;
    x.cap = zero;
    x.lane = cpu;
    rc = moth_run(&x, &r->answer);
    r->steps = x.steps;
    r->fault = x.fault;
    r->lang = moth_lang_fault_of(&x);
    if (r->lang != MOTH_LANG_NONE && !moth_chunk_where(c, &x, &r->line, &r->col))
        abort();
    return rc;
}

/* The place of what ended run `r` of a program made from `src`: a fault the
   language names is at a line and column of the text, and any other end at
   none (L1). Its steps no more than its program's cost. */
static void fz_where(const moth_chunk *c, uint32_t idx, const moth_result *r, int rc, const char *src,
                     size_t size)
{
    uint32_t lines = 1;
    size_t i;

    if (r->steps > moth_chunk_prog(c, idx)->cost)
        abort();
    if ((r->lang != MOTH_LANG_NONE) != (r->line != 0) || (r->lang != MOTH_LANG_NONE && rc >= 0))
        abort();
    if (r->lang == MOTH_LANG_NONE)
        return;
    for (i = 0; i < size; i++)
        lines += src[i] == '\n';
    if (r->line > lines || r->col == 0 || r->col > size)
        abort();
}

/* Functions on one event, by their `when`: each program's, its tests as the
   chunk gives them, or with `keep` each function the host took, its tests
   bound to its block. moth_hook finds on each context just the ones
   moth_when_pass passes, in order (L16). */
static void fz_hook(const moth_chunk *c, const fz_keeps *keep)
{
    moth_hook_entry ent[FZ_TAKES];
    void *got[FZ_TAKES], *want[FZ_TAKES];
    uint64_t ctx[8];
    moth_hook *h;
    uint32_t i, n, nw, k, r;

    n = keep != 0 ? fz_nkept(keep) : moth_chunk_nprogs(c) - 1;
    for (i = 0; i < n; i++) {
        if (keep != 0)
            ent[i].t = moth_fn_when(keep->take[i].fn, &ent[i].nt);
        else
            ent[i].t = moth_chunk_when(c, i + 1, &ent[i].nt);
        ent[i].user = &ent[i];
        if (ent[i].nt > GEN_WHEN_TESTS)
            abort();
    }
    if (moth_hook_build(&h, ent, n, &A) != 0)
        abort();
    for (k = 0; k < 3; k++) {
        for (r = 0; r < 8; r++)
            ctx[r] = k == 2 ? 0 : r * 0x9e3779b97f4a7c15ull ^ (k + 1);
        for (i = nw = 0; i < n; i++)
            if (moth_when_pass(ent[i].t, ent[i].nt, ctx))
                want[nw++] = ent[i].user;
        if (moth_hook_match(h, ctx, got, FZ_TAKES) != nw || memcmp(got, want, nw * sizeof(got[0])) != 0)
            abort();
    }
    moth_hook_free(h, &A);
}

/* What a chunk left: the top level's end, and every name's value once each
   function has run. */
typedef struct fz_seen {
    int rc;
    uint64_t answer;
    uint32_t n;
    uint64_t v[32];
} fz_seen;

/* Every lane's copy of the state's percpu values but `lane`'s, whole lines,
   into `buf`: what a run on `lane` writes none of (L3). Their bytes. */
static size_t fz_others(const moth_state *s, uint32_t lane, uint8_t *buf, size_t max)
{
    const moth_map *m = &s->maps[MOTH_K_PERCPU];
    size_t n = 0;
    uint32_t l;

    if (s->nmaps <= MOTH_K_PERCPU)
        return 0;
    for (l = 0; l < m->nlanes; l++) {
        if (l == lane)
            continue;
        if (n + m->stride > max)
            abort();
        memcpy(buf + n, m->data + (size_t)l * m->stride, (size_t)m->stride);
        n += (size_t)m->stride;
    }
    return n;
}

/* The other side: a state over the memory of `s`, whose provider holds only
   the functions a callback may call, in another order. */
static _Alignas(MOTH_MAP_LINE) uint8_t tables[256];

static moth_state *fz_state(int there)
{
    static moth_hostfn fn[8];
    static moth_provider there_pv = { fn, 0, 0, 0 };
    moth_state_config cfg = { .provider = there ? &there_pv : &pv, .globals = 8, .percpu = 4, .lanes = 2,
                              .tables = tables };
    moth_state *s;
    uint32_t i;

    if (there_pv.nfns == 0)
        for (i = pv.nfns; i-- > 0;)
            if (pv.fns[i].flags & MOTH_AT_FN)
                fn[there_pv.nfns++] = pv.fns[i];
    if (moth_state_tables(&cfg) > sizeof(tables) || moth_state_new(&s, &cfg, &A) != 0)
        abort();
    return s;
}

/* `f` packed, and unpacked on the other side, `t`. */
static moth_fn *fz_twin(const moth_fn *f, const moth_state *t)
{
    uint32_t n = moth_fn_pack(f, 0, 0);
    uint8_t *b = malloc(n);
    moth_lang_error e;
    moth_fn *g;

    if (n == 0 || moth_fn_pack(f, b, n) != n || moth_fn_unpack(&g, t, b, n, 0, &A, &e) != 0 ||
        moth_fn_reads(g) != moth_fn_reads(f) || moth_fn_result(g) != moth_fn_result(f) ||
        moth_fn_cost(g) != moth_fn_cost(f))
        abort();
    free(b);
    return g;
}

/* The bytes of every table of the state, one after another: into `buf`, or
   back from it where `back`. How many. */
static size_t fz_state_bytes(moth_state *s, uint8_t *buf, size_t max, int back)
{
    size_t n = 0, len;
    uint32_t i;

    for (i = 0; i < s->nmaps; i++) {
        moth_map *m = &s->maps[i];

        len = (size_t)(m->stride * m->nlanes);
        if (n + len > max)
            abort();
        if (back)
            memcpy(m->data, buf + n, len);
        else
            memcpy(buf + n, m->data, len);
        n += len;
    }
    return n;
}

/* `ctx` into `out` with every byte no field of `reads` covers changed. */
static void fz_unread(const uint64_t *ctx, uint64_t reads, uint64_t *out, uint32_t seed)
{
    uint8_t keep[sizeof(uint64_t) * 8], *b = (uint8_t *)out;
    uint32_t i, j, w;
    int sg;

    memset(keep, 0, sizeof(keep));
    for (i = 0; i < ctx_type.nfields; i++) {
        const moth_field *f = &ctx_type.fields[i];

        if (!(reads & (1ull << (i < 63 ? i : 63))))
            continue;
        w = lang_field_width(f->type, &sg) * (f->count != 0 ? f->count : 1);
        for (j = 0; j < w && f->off + j < sizeof(keep); j++)
            keep[f->off + j] = 1;
    }
    memcpy(out, ctx, sizeof(keep));
    for (j = 0; j < sizeof(keep); j++)
        if (!keep[j])
            b[j] ^= (uint8_t)((0xa5 + j + seed) | 1);
}

/* The same functions, handed to the host in the same order by two runs that
   are to be the same, each with the same block. */
static void fz_same_takes(const fz_keeps *a, const fz_keeps *b)
{
    uint32_t i, na, nb;

    if (a->n != b->n)
        abort();
    for (i = 0; i < fz_nkept(a); i++) {
        const moth_fn *f = a->take[i].fn, *g = b->take[i].fn;
        const moth_test *t = moth_fn_when(f, &na), *u = moth_fn_when(g, &nb);

        if (a->take[i].prog != b->take[i].prog || f->p->env.cap_size != g->p->env.cap_size ||
            memcmp(f->cap, g->cap, f->p->env.cap_size) != 0 || na != nb ||
            moth_fn_reads(f) != moth_fn_reads(g) || moth_fn_result(f) != moth_fn_result(g))
            abort();
        while (na-- > 0)
            if (t[na].off != u[na].off || t[na].type != u[na].type || t[na].conv != u[na].conv ||
                t[na].cmp != u[na].cmp || t[na].mask != u[na].mask || t[na].k != u[na].k)
                abort();
    }
}

/* How many of the functions a run of a function hands the host run in turn. */
#define FZ_NESTED   3

/* Runs program `idx` of `c` on two contexts that differ by CPU and on one
   of zeros, `seed` in each: as the function `fn` the host kept, or, for 0,
   with a block of zeros. Where its `when`, as the function holds it, would
   have the host skip the run, the run answers 0 and changes nothing (L14).
   Any run leaves every line of another lane's copies as it was (L3). Each
   runs again from the state it started from, on its context with every
   byte no field moth_fn_reads names changed, and ends the same way and
   leaves the state the same (L18), and so does a function kept, packed
   and unpacked on `t` (L19): `twin`, or for 0 made here. Each run of one
   kept hands the host the same functions, and the first few that its run and
   its twin's handed on are run here too, as a function and its twin. */
static void fz_skips(moth_state *s, const moth_state *t2, const moth_chunk *c, uint32_t idx, const moth_fn *fn,
                     const moth_fn *twin, uint32_t seed, const char *src, size_t size)
{
    fz_keeps took, again[2];
    moth_fn *made = 0;
    static const uint8_t zero[8 * GEN_MAX_CAPS];
    static uint8_t others[2][4096], st[3][4096];
    uint64_t ctx[8], unread[8], before[32], after[32], reads;
    size_t no, ns;
    moth_result r2;
    int rc2;
    const moth_test *t;
    moth_test bt[GEN_WHEN_TESTS];
    moth_input in;
    moth_result r;
    uint32_t k, i, cpu, n, n2, nb = 0;
    int rc, skip, way;

    if (fn != 0) {
        t = moth_fn_when(fn, &n);
        if (twin == 0)
            twin = made = fz_twin(fn, t2);
        else if (moth_fn_pack(twin, 0, 0) != moth_fn_pack(fn, 0, 0))
            abort();
        (void)moth_fn_when(twin, &n2);
        if (n2 != n)
            abort();
    } else {
        t = moth_chunk_when(c, idx, &n);
        if (n > GEN_WHEN_TESTS)
            abort();
        moth_when_bind(t, n, zero, bt);
        t = bt;
    }
    reads = moth_chunk_reads(c, idx);
    if (fn != 0 && moth_fn_reads(fn) != reads)
        abort();
    for (k = 0; k < 3; k++) {
        cpu = k & 1;
        for (i = 0; i < 8; i++)
            ctx[i] = k == 2 ? 0 : i * 0x9e3779b97f4a7c15ull ^ (cpu + seed);
        if ((skip = n != 0 && !moth_when_pass(t, n, ctx)))
            nb = fz_values(s, before, 32);
        in.ctx = ctx;
        in.lane = cpu;
        memset(&took, 0, sizeof(took));
        memset(again, 0, sizeof(again));
        took.c = again[0].c = c;
        in.user = &took;
        no = fz_others(s, cpu, others[0], sizeof(others[0]));
        ns = fz_state_bytes(s, st[0], sizeof(st[0]), 0);
        rc = fn != 0 ? moth_fn_run(fn, &in, &r) : fz_raw_run(c, idx, ctx, cpu, &r);
        fz_where(c, idx, &r, rc, src, size);
        if (fz_others(s, cpu, others[1], sizeof(others[1])) != no || memcmp(others[0], others[1], no) != 0)
            abort();
        if (skip && (rc != 0 || r.answer != 0 || fz_values(s, after, 32) != nb ||
                     memcmp(before, after, nb * sizeof(before[0])) != 0))
            abort();
        fz_state_bytes(s, st[1], sizeof(st[1]), 0);
        fz_unread(ctx, reads, unread, k + seed);
        for (way = 0; way < (twin != 0 ? 2 : 1); way++) {
            fz_state_bytes(s, st[0], sizeof(st[0]), 1);
            in.ctx = way == 0 ? unread : ctx;
            in.user = &again[way];
            rc2 = fn != 0 ? moth_fn_run(way == 0 ? fn : twin, &in, &r2) : fz_raw_run(c, idx, unread, cpu, &r2);
            fz_state_bytes(s, st[2], sizeof(st[2]), 0);
            if (rc2 != rc || r2.answer != r.answer || r2.steps != r.steps || r2.fault != r.fault ||
                r2.lang != r.lang || r2.line != r.line || r2.col != r.col || r2.fault_pc != r.fault_pc ||
                memcmp(st[1], st[2], ns) != 0)
                abort();
            fz_same_takes(&took, &again[way]);
        }
        if (twin != 0 && moth_when_pass(moth_fn_when(twin, &n2), n2, ctx) != moth_when_pass(t, n, ctx))
            abort();
        /* what both handed on, which needs neither of the two that did */
        if (made != 0 && k == 2) {
            moth_fn_free(made, &A);
            made = 0;
        }
        for (i = 0; twin != 0 && i < fz_nkept(&took) && i < FZ_NESTED; i++)
            fz_skips(s, t2, c, took.take[i].prog, took.take[i].fn, again[1].take[i].fn, seed + i + 1, src, size);
        fz_drop(&took);
        fz_drop(&again[0]);
        fz_drop(&again[1]);
    }
}

/* Compiles and runs `src` against `s`: 0 if it compiled. Each function the
   host took runs with its block as fz_skips says, and each program none of
   them is with a block of zeros. What it left goes in `seen`, if not 0. */
static int fz_one(moth_state *s, const moth_state *t, uint32_t space, const char *src, size_t size, fz_seen *seen)
{
    static const moth_lang_limits lim = { 16 << 10, 0, 0, 0 };
    moth_lang_error e;
    moth_chunk *c;
    moth_result r;
    fz_keeps keep;
    uint32_t i;
    int rc;

    if (moth_compile(&c, s, space, src, size, &lim, &A, &e) != 0) {
        if (e.what == 0)
            abort();
        return -1;
    }
    fz_hook(c, 0);
    memset(&keep, 0, sizeof(keep));
    keep.c = c;
    rc = moth_chunk_run(c, &keep, &r);
    fz_hook(c, &keep);
    fz_where(c, 0, &r, rc, src, size);
    if (seen != 0) {
        seen->rc = rc;
        seen->answer = rc == 0 ? r.answer : 0;
    }
    for (i = 0; i < fz_nkept(&keep); i++)
        fz_skips(s, t, c, keep.take[i].prog, keep.take[i].fn, 0, i + 1, src, size);
    for (i = 1; i < moth_chunk_nprogs(c); i++)
        if (!keep.kept[i])
            fz_skips(s, t, c, i, 0, 0, i, src, size);
    if (seen != 0)
        seen->n = fz_values(s, seen->v, 32);
    fz_drop(&keep);
    moth_chunk_free(c, &A);
    return 0;
}

/* ---- one chunk, its loops compiled three ways, its lanes owned, plain, and by the tree - */

#define FZ_WAYS     6
#define FZ_PLAIN    4               /* the way whose programs are left as they are laid out */
#define FZ_TREE     5               /* the way run by the tree (fuzz/tree.c) */
#define FZ_RUNS     (1 + 2 * 16)    /* the top level, and up to 16 functions on 2 CPUs */
#define FZ_NAMES    16

/* What a run ended with, and the place of a fault the language names: its
   answer is compared only where it has one. */
typedef struct fz_end {
    int ok;
    moth_fault fault;
    moth_lang_fault lang;
    uint32_t line, col;
    uint64_t answer;
    uint64_t steps;                 /* compared only with the same loops' */
} fz_end;

/* Every moth_run of the library's comes here (the Makefile's --wrap). */
static int fz_by_tree;
int moth_run_tree(moth_exec *x, uint64_t *ret);
int __real_moth_run(moth_exec *x, uint64_t *ret);
int __wrap_moth_run(moth_exec *x, uint64_t *ret);
int __wrap_moth_run(moth_exec *x, uint64_t *ret)
{
    return fz_by_tree ? moth_run_tree(x, ret) : __real_moth_run(x, ret);
}

typedef struct fz_way {
    int compiled;
    const char *refused;            /* why, where it was not */
    uint32_t ntakes, nruns, nnames;    /* the functions the host took, every one counted */
    fz_end runs[FZ_RUNS];
    moth_name names[FZ_NAMES];      /* `name` points into the state, kept until compared */
    uint64_t vals[4 * FZ_NAMES];    /* every element of every name's array */
    uint32_t nvals;
    moth_state *s;
} fz_way;

static fz_end fz_end_of(const moth_chunk *c, uint32_t idx, int rc, const moth_result *r,
                        const char *src, size_t size)
{
    fz_end e;

    memset(&e, 0, sizeof(e));
    fz_where(c, idx, r, rc, src, size);
    e.ok = rc == 0;
    e.fault = e.ok ? MOTH_FAULT_NONE : r->fault;
    e.lang = e.ok ? MOTH_LANG_NONE : r->lang;
    e.line = r->line;
    e.col = r->col;
    e.steps = r->steps;
    if (e.ok && moth_chunk_result(c, idx) != MOTH_V_VOID)
        e.answer = r->answer;
    return e;
}

/* Compiles `src` in a state of its own, its loops weighed against `unroll`,
   its programs left as they are laid out if `plain`, and runs the top level
   and then each function the host took, in the order it took them, with its
   block: those the functions run here hand on after those the top level
   did. */
static void fz_way_run(fz_way *w, const char *src, size_t size, uint32_t unroll, uint32_t flags, int plain)
{
    static const moth_lang_limits lim = { 16 << 10, 0, 0, 0 };
    uint64_t ctx[8];
    moth_lang_error e;
    moth_chunk *c;
    moth_result r;
    moth_input in;
    fz_keeps keep;
    const fz_take *t;
    uint32_t i, j, cpu;
    int rc;

    memset(w, 0, sizeof(*w));
    if (moth_state_new(&w->s, &(moth_state_config){ .provider = &pv, .globals = 8, .percpu = 4,
                                                     .lanes = 2, .flags = flags }, &A) != 0)
        abort();
    if ((plain ? lang_compile_plain : lang_compile)(&c, w->s, 0, src, size, &lim, unroll, &A, &e) != 0) {
        w->refused = e.what;
        return;
    }
    w->compiled = 1;
    memset(&keep, 0, sizeof(keep));
    keep.c = c;
    rc = moth_chunk_run(c, &keep, &r);
    w->runs[w->nruns++] = fz_end_of(c, 0, rc, &r, src, size);
    for (i = 0; i < fz_nkept(&keep) && w->nruns + 2 <= FZ_RUNS; i++)
        for (cpu = 0; cpu < 2; cpu++) {
            t = &keep.take[i];
            for (j = 0; j < 8; j++)
                ctx[j] = j * 0x9e3779b97f4a7c15ull ^ (cpu + i + 1);
            in.ctx = ctx;
            in.lane = cpu;
            in.user = &keep;
            rc = moth_fn_run(t->fn, &in, &r);
            w->runs[w->nruns++] = fz_end_of(c, t->prog, rc, &r, src, size);
        }
    w->ntakes = keep.n;
    fz_drop(&keep);
    while (w->nnames < FZ_NAMES && moth_state_name(w->s, w->nnames, &w->names[w->nnames]) == 0)
        w->nnames++;
    w->nvals = fz_values(w->s, w->vals, 4 * FZ_NAMES);
    moth_chunk_free(c, &A);
}

/* A refusal one way may make and another not: what the chunk takes of a
   limit, which a loop takes more or less of as it compiles. */
static int fz_a_limit(const char *what)
{
    static const char *const limits[] = {
        "past the instructions",            /* copies of an unrolled loop */
        "longest run passes",               /* a repeated loop's steps */
        "past 8 deep",                      /* a repeated loop holds an entry, as a call does */
        "MOTH_MAX_CALLS",
        "512-byte stack",
        "fits the stack below",
        "compile arena",                    /* what each copy allocates */
        "more than ten registers",
        "more functions than a chunk holds",    /* a literal in each copy of one */
    };
    uint32_t i;

    for (i = 0; i < sizeof(limits) / sizeof(limits[0]); i++)
        if (strstr(what, limits[i]) != 0)
            return 1;
    return 0;
}

static int fz_same_end(const fz_end *a, const fz_end *b)
{
    return a->ok == b->ok && a->fault == b->fault && a->lang == b->lang && a->line == b->line &&
           a->col == b->col && a->answer == b->answer;
}

static int fz_same_name(const moth_name *a, const moth_name *b)
{
    return a->len == b->len && memcmp(a->name, b->name, a->len) == 0 && a->kind == b->kind &&
           a->type == b->type && a->count == b->count && a->value == b->value;
}

/* Every way that compiled ends each run as the others do and leaves the same
   names with the same values. A way may be refused where another is not only
   for a limit: a repeated loop costs more steps and an entry deeper, and an
   unrolled one more instructions. A loop that holds a function literal makes a program for
   each copy where it unrolls and one the VM repeats where it does not, so
   the functions the host took are compared in the order it took them, each
   with its block, and a handle is that order, not a program's index (L6).
   The fourth way is the
   first in a state whose host owns its lanes: its percpu adds are plain,
   and on one thread mean what the atomics mean (L17). The fifth is the first
   without what gen_opt.c does to a program, which then takes as many steps
   or more (L20). The last is the first, run by the tree and not the table, in
   as many steps. */
static void fz_ways(const char *src, size_t size)
{
    static const uint32_t unroll[FZ_WAYS] = { GEN_UNROLL_NODES, 0, UINT32_MAX, GEN_UNROLL_NODES,
                                              GEN_UNROLL_NODES, GEN_UNROLL_NODES };
    static const uint32_t flags[FZ_WAYS] = { 0, 0, 0, MOTH_LANES_OWNED, 0, 0 };
    fz_way w[FZ_WAYS];
    uint32_t i, j;

    for (i = 0; i < FZ_WAYS; i++) {
        fz_by_tree = i == FZ_TREE;
        fz_way_run(&w[i], src, size, unroll[i], flags[i], i == FZ_PLAIN);
    }
    fz_by_tree = 0;
    for (i = 0; i < FZ_WAYS; i++)
        for (j = i + 1; j < FZ_WAYS; j++) {
            uint32_t k;

            if (w[i].compiled != w[j].compiled &&
                !fz_a_limit(w[i].compiled ? w[j].refused : w[i].refused))
                abort();
            if (!w[i].compiled || !w[j].compiled)
                continue;
            if (w[i].ntakes != w[j].ntakes || w[i].nruns != w[j].nruns || w[i].nnames != w[j].nnames)
                abort();
            for (k = 0; k < w[i].nruns; k++)
                if (!fz_same_end(&w[i].runs[k], &w[j].runs[k]) ||
                    (i == 0 && j == FZ_PLAIN && w[i].runs[k].steps > w[j].runs[k].steps) ||
                    (i == 0 && j == FZ_TREE && w[i].runs[k].steps != w[j].runs[k].steps))
                    abort();
            for (k = 0; k < w[i].nnames; k++)
                if (!fz_same_name(&w[i].names[k], &w[j].names[k]))
                    abort();
            if (w[i].nvals != w[j].nvals || memcmp(w[i].vals, w[j].vals, w[i].nvals * sizeof(w[i].vals[0])) != 0)
                abort();
        }
    for (i = 0; i < FZ_WAYS; i++)
        moth_state_free(w[i].s, &A);
}

/* Twice in one space of one state, so the second meets every name the first
   left; then those forgotten, and once in another space. With every chunk
   freed and every name forgotten, no slot is held, so the last compiles and
   runs as the first did in a state that was new: a slot given again starts
   at 0, and one the first two took is no reason to refuse it. */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    static fz_seen first, last;
    moth_state *s, *t;
    char *src;
    moth_name nm;
    uint32_t i;

    memset(tables, 0, sizeof(tables));
    s = fz_state(0);
    t = fz_state(1);
    /* a copy of its own size, so ASan sees a read past the text */
    src = malloc(size ? size : 1);
    memcpy(src, data, size);
    if (fz_one(s, t, 0, src, size, &first) == 0) {
        (void)fz_one(s, t, 0, src, size, 0);
        moth_state_forget(s, 0, &A);
        if (fz_one(s, t, 1, src, size, &last) != 0 || last.rc != first.rc ||
            last.answer != first.answer || last.n != first.n ||
            memcmp(last.v, first.v, first.n * sizeof(first.v[0])) != 0)
            abort();
    }
    fz_ways(src, size);
    free(src);
    for (i = 0; moth_state_name(s, i, &nm) == 0; i++)
        if (nm.len == 0 || nm.space != 1)
            abort();
    moth_state_free(t, &A);
    moth_state_free(s, &A);
    return 0;
}
