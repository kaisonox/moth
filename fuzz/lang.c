/* libFuzzer: any bytes as a chunk. What compiles must load, and its top
   level and every function the host keeps must run to EXIT or to a fault, under ASan and
   UBSan; what does not compile must say where. And a chunk means the same
   however its loops compile: unrolled, repeated by the VM, or as moth_compile
   chooses, down to the place of a fault; and whether its host tests a function's `when` before running it
   or not; and an index of its functions by their `when` finds what testing
   each one does. */
#include <stdlib.h>
#include <string.h>

#include "moth_lang.h"
#include "../src/gen.h"

#define FZ_KEEP 1
#include "host.h"

/* The block of the first function each program was taken as, which the host
   keeps: each run of the program is given it, and one never taken a block of
   zeros. */
typedef struct fz_keeps {
    const moth_chunk *c;
    uint8_t got[GEN_MAX_PROGS];
    uint8_t cap[GEN_MAX_PROGS][8 * GEN_MAX_CAPS];
} fz_keeps;

static void fz_keep(moth_exec *x, uint64_t prog, uint64_t cap)
{
    fz_keeps *k = x->user;

    if (k == 0 || cap == 0 || prog >= GEN_MAX_PROGS || k->got[prog])
        return;
    memcpy(k->cap[prog], (const void *)(uintptr_t)cap, moth_chunk_cap_size(k->c, (uint32_t)prog));
    k->got[prog] = 1;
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

/* The place of what ended run `x` of a program of `c`, made from `src`: a
   fault the language names is at a line and column of the text, and any
   other end at none (L1). */
static void fz_where(const moth_chunk *c, const moth_exec *x, int rc, const char *src, size_t size,
                     uint32_t *line, uint32_t *col)
{
    uint32_t lines = 1;
    size_t i;

    *line = *col = 0;
    if (!moth_chunk_where(c, x, line, col)) {
        if (rc < 0 && moth_lang_fault_of(x) != MOTH_LANG_NONE)
            abort();
        return;
    }
    if (rc >= 0)
        abort();
    for (i = 0; i < size; i++)
        lines += src[i] == '\n';
    if (*line == 0 || *line > lines || *col == 0 || *col > size)
        abort();
}

/* The chunk's functions on one event, by their `when`, as the chunk gives
   them or bound to each one's block in `k`: moth_hook finds on each context
   just the ones moth_when_pass passes, in order (L16). */
static void fz_hook(const moth_chunk *c, const fz_keeps *keep)
{
    moth_hook_entry ent[GEN_MAX_PROGS];
    moth_test bt[GEN_MAX_PROGS][GEN_WHEN_TESTS];
    void *got[GEN_MAX_PROGS], *want[GEN_MAX_PROGS];
    uint64_t ctx[8];
    moth_hook *h;
    uint32_t i, n = 0, nw, k, r;

    for (i = 1; i < moth_chunk_nprogs(c); i++, n++) {
        ent[n].t = moth_chunk_when(c, i, &ent[n].nt);
        ent[n].user = &ent[n];
        if (keep != 0) {
            if (ent[n].nt > GEN_WHEN_TESTS)
                abort();
            moth_when_bind(ent[n].t, ent[n].nt, keep->cap[i], bt[n]);
            ent[n].t = bt[n];
        }
    }
    if (moth_hook_build(&h, ent, n, &A) != 0)
        abort();
    for (k = 0; k < 3; k++) {
        for (r = 0; r < 8; r++)
            ctx[r] = k == 2 ? 0 : r * 0x9e3779b97f4a7c15ull ^ (k + 1);
        for (i = nw = 0; i < n; i++)
            if (moth_when_pass(ent[i].t, ent[i].nt, ctx))
                want[nw++] = ent[i].user;
        if (moth_hook_match(h, ctx, got, GEN_MAX_PROGS) != nw || memcmp(got, want, nw * sizeof(got[0])) != 0)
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

/* Compiles and runs `src` against `s`: 0 if it compiled. Each function runs
   on two contexts that differ by CPU and on one of zeros, and where its
   `when`, bound to its block, would have the host skip the run, the run
   answers 0 and changes nothing (L14). What it left goes in `seen`, if not 0. */
static int fz_one(moth_state *s, uint32_t space, const char *src, size_t size, fz_seen *seen)
{
    static const moth_lang_limits lim = { 16 << 10, 0, 0, 0 };
    uint64_t ctx[8], r, before[32], after[32];
    moth_lang_error e;
    const moth_test *t;
    moth_test bt[GEN_WHEN_TESTS];
    moth_chunk *c;
    moth_exec x;
    fz_keeps keep;
    uint32_t i, k, cpu, n, nb = 0, line, col;
    int rc, skip;

    if (moth_compile(&c, s, space, src, size, &lim, &A, &e) != 0) {
        if (e.what == 0)
            abort();
        return -1;
    }
    fz_hook(c, 0);
    memset(&keep, 0, sizeof(keep));
    keep.c = c;
    rc = moth_chunk_run(c, &x, &keep, &r);
    fz_hook(c, &keep);
    if (x.steps > moth_chunk_prog(c, 0)->cost)
        abort();
    fz_where(c, &x, rc, src, size, &line, &col);
    if (seen != 0) {
        seen->rc = rc;
        seen->answer = rc == 0 ? r : 0;
    }
    for (i = 1; i < moth_chunk_nprogs(c); i++)
        for (k = 0; k < 3; k++) {
            cpu = k & 1;
            memset(&x, 0, sizeof(x));
            for (r = 0; r < 8; r++)
                ctx[r] = k == 2 ? 0 : r * 0x9e3779b97f4a7c15ull ^ (cpu + i);
            t = moth_chunk_when(c, i, &n);
            if (n > GEN_WHEN_TESTS)
                abort();
            moth_when_bind(t, n, keep.cap[i], bt);
            if ((skip = n != 0 && !moth_when_pass(bt, n, ctx)))
                nb = fz_values(s, before, 32);
            x.prog = moth_chunk_prog(c, i);
            x.ctx = ctx;
            x.cap = keep.cap[i];
            x.cpu = cpu;
            rc = moth_run(&x, &r);
            if (x.steps > x.prog->cost)
                abort();
            fz_where(c, &x, rc, src, size, &line, &col);
            if (skip && (rc != 0 || r != 0 || fz_values(s, after, 32) != nb ||
                         memcmp(before, after, nb * sizeof(before[0])) != 0))
                abort();
        }
    if (seen != 0)
        seen->n = fz_values(s, seen->v, 32);
    moth_chunk_free(c, &A);
    return 0;
}

/* ---- one chunk, its loops compiled three ways, and its lanes owned -------- */

#define FZ_WAYS     4
#define FZ_RUNS     (1 + 2 * 8)     /* the top level, and up to 8 functions on 2 CPUs */
#define FZ_NAMES    16

/* What a run ended with, and the place of a fault the language names: its
   answer is compared only where it has one. */
typedef struct fz_end {
    int ok;
    moth_fault fault;
    moth_lang_fault lang;
    uint32_t line, col;
    uint64_t answer;
} fz_end;

typedef struct fz_way {
    int compiled;
    const char *refused;            /* why, where it was not */
    uint32_t nprogs, nruns, nnames;
    fz_end runs[FZ_RUNS];
    moth_name names[FZ_NAMES];      /* `name` points into the state, kept until compared */
    uint64_t vals[4 * FZ_NAMES];    /* every element of every name's array */
    uint32_t nvals;
    moth_state *s;
} fz_way;

static fz_end fz_end_of(const moth_chunk *c, uint32_t idx, int rc, const moth_exec *x, uint64_t r,
                        const char *src, size_t size)
{
    fz_end e;

    memset(&e, 0, sizeof(e));
    e.ok = rc == 0;
    e.fault = e.ok ? MOTH_FAULT_NONE : x->fault;
    e.lang = e.ok ? MOTH_LANG_NONE : moth_lang_fault_of(x);
    fz_where(c, x, rc, src, size, &e.line, &e.col);
    if (e.ok && moth_chunk_result(c, idx) != MOTH_T_VOID)
        e.answer = r;
    return e;
}

/* Compiles `src` in a state of its own, its loops weighed against `unroll`,
   and runs the top level and then each function as fz_one does. */
static void fz_way_run(fz_way *w, const char *src, size_t size, uint32_t unroll, uint32_t flags)
{
    static const moth_lang_limits lim = { 16 << 10, 0, 0, 0 };
    uint64_t ctx[8], r;
    moth_lang_error e;
    moth_chunk *c;
    moth_exec x;
    fz_keeps keep;
    uint32_t i, cpu;
    int rc;

    memset(w, 0, sizeof(*w));
    if (moth_state_new(&w->s, &pv, 8, 4, 2, flags, &A) != 0)
        abort();
    if (lang_compile(&c, w->s, 0, src, size, &lim, unroll, &A, &e) != 0) {
        w->refused = e.what;
        return;
    }
    w->compiled = 1;
    w->nprogs = moth_chunk_nprogs(c);
    memset(&keep, 0, sizeof(keep));
    keep.c = c;
    rc = moth_chunk_run(c, &x, &keep, &r);
    w->runs[w->nruns++] = fz_end_of(c, 0, rc, &x, r, src, size);
    for (i = 1; i < w->nprogs && w->nruns + 2 <= FZ_RUNS; i++)
        for (cpu = 0; cpu < 2; cpu++) {
            memset(&x, 0, sizeof(x));
            for (r = 0; r < 8; r++)
                ctx[r] = r * 0x9e3779b97f4a7c15ull ^ (cpu + i);
            x.prog = moth_chunk_prog(c, i);
            x.ctx = ctx;
            x.cap = keep.cap[i];
            x.cpu = cpu;
            rc = moth_run(&x, &r);
            w->runs[w->nruns++] = fz_end_of(c, i, rc, &x, r, src, size);
        }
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
   each copy where it unrolls, so ways with other counts of programs number
   the host's handles otherwise, and are not compared. The last way is the
   first in a state whose host owns its lanes: its percpu adds are plain,
   and on one thread mean what the atomics mean (L17). */
static void fz_ways(const char *src, size_t size)
{
    static const uint32_t unroll[FZ_WAYS] = { GEN_UNROLL_NODES, 0, UINT32_MAX, GEN_UNROLL_NODES };
    static const uint32_t flags[FZ_WAYS] = { 0, 0, 0, MOTH_LANES_OWNED };
    fz_way w[FZ_WAYS];
    uint32_t i, j;

    for (i = 0; i < FZ_WAYS; i++)
        fz_way_run(&w[i], src, size, unroll[i], flags[i]);
    for (i = 0; i < FZ_WAYS; i++)
        for (j = i + 1; j < FZ_WAYS; j++) {
            uint32_t k;

            if (w[i].compiled != w[j].compiled &&
                !fz_a_limit(w[i].compiled ? w[j].refused : w[i].refused))
                abort();
            if (!w[i].compiled || !w[j].compiled || w[i].nprogs != w[j].nprogs)
                continue;
            if (w[i].nruns != w[j].nruns || w[i].nnames != w[j].nnames)
                abort();
            for (k = 0; k < w[i].nruns; k++)
                if (!fz_same_end(&w[i].runs[k], &w[j].runs[k]))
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
    moth_state *s;
    char *src;
    moth_name nm;
    uint32_t i;

    if (moth_state_new(&s, &pv, 8, 4, 2, 0, &A) != 0)
        abort();
    /* a copy of its own size, so ASan sees a read past the text */
    src = malloc(size ? size : 1);
    memcpy(src, data, size);
    if (fz_one(s, 0, src, size, &first) == 0) {
        (void)fz_one(s, 0, src, size, 0);
        moth_state_forget(s, 0, &A);
        if (fz_one(s, 1, src, size, &last) != 0 || last.rc != first.rc ||
            last.answer != first.answer || last.n != first.n ||
            memcmp(last.v, first.v, first.n * sizeof(first.v[0])) != 0)
            abort();
    }
    fz_ways(src, size);
    free(src);
    for (i = 0; moth_state_name(s, i, &nm) == 0; i++)
        if (nm.len == 0 || nm.space != 1)
            abort();
    moth_state_free(s, &A);
    return 0;
}
