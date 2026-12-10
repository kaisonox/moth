/* libFuzzer: any bytes as a chunk. What compiles must load, and its top
   level and every function the host keeps must run to EXIT or to a fault, under ASan and
   UBSan; what does not compile must say where. And a chunk means the same
   however its loops compile: unrolled, repeated by the VM, or as moth_compile
   chooses. */
#include <stdlib.h>
#include <string.h>

#include "moth_lang.h"
#include "../src/gen.h"

static void *fz_alloc(void *ud, size_t n) { (void)ud; return malloc(n); }
static void fz_free(void *ud, void *p) { (void)ud; free(p); }
static const moth_alloc A = { fz_alloc, fz_free, 0 };

static uint64_t fz_later(moth_exec *x, uint64_t tag, uint64_t prog, uint64_t a3, uint64_t a4, uint64_t a5)
{
    return tag == 0xdead ? (x->fault = MOTH_FAULT_HELPER, 0) : prog + 1;
}

static uint64_t fz_idle(moth_exec *x, uint64_t prog, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5)
{
    return prog + 1;
}

static uint64_t fz_add3(moth_exec *x, uint64_t a, uint64_t b, uint64_t c, uint64_t a4, uint64_t a5)
{
    return a + b + c;
}

/* No answer for an odd address, and the error it was. */
static uint64_t fz_read(moth_exec *x, uint64_t a, uint64_t err, uint64_t a3, uint64_t a4, uint64_t a5)
{
    if (a & 1)
        *(uint64_t *)(uintptr_t)err = a | 1;
    return a * 3;
}

/* Up to n bytes of a fixed text, a 0 after if there is room; fails on odd i. */
static uint64_t fz_cstr(moth_exec *x, uint64_t i, uint64_t at, uint64_t n, uint64_t err, uint64_t a5)
{
    static const char text[] = "/data/local/tmp/fuzz/a/very/long/path/name/that/runs/past/eight/words";
    uint8_t *b = (uint8_t *)(uintptr_t)at;
    uint64_t len = (sizeof(text) - 1) - (i % 16);

    if (i & 1) {
        *(uint64_t *)(uintptr_t)err = 2;
        return 0;
    }
    if (len > n)
        len = n;
    memcpy(b, text, len);
    if (len < n)
        b[len] = 0;
    return len;
}

static const moth_field fields[] = {
    { "x", 0, 0, MOTH_T_U64 },
    { "v", 8, 6, MOTH_T_U64 },
    { "s", 56, 0, MOTH_T_S64 },
};
static const moth_ctx_type ctx_type = { fields, 3, 64 };
static const moth_libfn fns[] = {
    { "host.later", 1, 2, 0, { MOTH_T_U64, MOTH_T_FN }, MOTH_T_HANDLE, MOTH_AT_TOP, &ctx_type, 0 },
    { "host.idle", 3, 1, 0, { MOTH_T_FN }, MOTH_T_HANDLE, MOTH_AT_TOP, 0, 0 },
    { "host.add3", 2, 3, 0, { MOTH_T_U64, MOTH_T_U64, MOTH_T_U64 }, MOTH_T_U64,
      MOTH_AT_TOP | MOTH_AT_FN, 0, 0 },
    { "host.read", 4, 1, 0, { MOTH_T_U64 }, MOTH_T_U64, MOTH_AT_TOP | MOTH_AT_FN, 0, 1 },
    { "host.cstr", 5, 2, 0, { MOTH_T_U64, MOTH_T_U8_ARRAY }, MOTH_T_U64, MOTH_AT_TOP | MOTH_AT_FN, 0, 1 },
};
static const moth_helper helpers[] = {
    { 1, 10, fz_later, "host.later" },
    { 2, 1, fz_add3, "host.add3" },
    { 3, 10, fz_idle, "host.idle" },
    { 4, 2, fz_read, "host.read" },
    { 5, 4, fz_cstr, "host.cstr" },
};
static const moth_const consts[] = { { "K", 56 } };
static const moth_provider pv = { fns, 5, helpers, 5, consts, 1 };

/* Compiles and runs `src` against `s`: 0 if it compiled. */
static int fz_one(moth_state *s, uint32_t space, const char *src, size_t size)
{
    static const moth_lang_limits lim = { 16 << 10, 0, 0, 0 };
    uint64_t ctx[8], r;
    moth_lang_error e;
    moth_chunk *c;
    moth_exec x;
    uint32_t i, cpu;

    if (moth_compile(&c, s, space, src, size, &lim, &A, &e) != 0) {
        if (e.what == 0)
            abort();
        return -1;
    }
    (void)moth_chunk_run(c, &x, 0, &r);
    if (x.steps > moth_chunk_prog(c, 0)->cost)
        abort();
    for (i = 1; i < moth_chunk_nprogs(c); i++)
        for (cpu = 0; cpu < 2; cpu++) {
            memset(&x, 0, sizeof(x));
            for (r = 0; r < 8; r++)
                ctx[r] = r * 0x9e3779b97f4a7c15ull ^ (cpu + i);
            x.prog = moth_chunk_prog(c, i);
            x.ctx = ctx;
            x.cpu = cpu;
            (void)moth_run(&x, &r);
            if (x.steps > x.prog->cost)
                abort();
        }
    moth_chunk_free(c, &A);
    return 0;
}

/* ---- one chunk, its loops compiled three ways ----------------------------- */

#define FZ_WAYS     3
#define FZ_RUNS     (1 + 2 * 8)     /* the top level, and up to 8 functions on 2 CPUs */
#define FZ_NAMES    16

/* What a run ended with: its answer is compared only where it has one. */
typedef struct fz_end {
    int ok;
    moth_fault fault;
    moth_lang_fault lang;
    uint64_t answer;
} fz_end;

typedef struct fz_way {
    int compiled;
    const char *refused;            /* why, where it was not */
    uint32_t nprogs, nruns, nnames;
    fz_end runs[FZ_RUNS];
    moth_name names[FZ_NAMES];      /* `name` points into the state, kept until compared */
    moth_state *s;
} fz_way;

static fz_end fz_end_of(const moth_chunk *c, uint32_t idx, int rc, const moth_exec *x, uint64_t r)
{
    fz_end e;

    memset(&e, 0, sizeof(e));
    e.ok = rc == 0;
    e.fault = e.ok ? MOTH_FAULT_NONE : x->fault;
    e.lang = e.ok ? MOTH_LANG_NONE : moth_lang_fault_of(x);
    if (e.ok && moth_chunk_result(c, idx) != MOTH_T_VOID)
        e.answer = r;
    return e;
}

/* Compiles `src` in a state of its own, its loops weighed against `unroll`,
   and runs the top level and then each function as fz_one does. */
static void fz_way_run(fz_way *w, const char *src, size_t size, uint32_t unroll)
{
    static const moth_lang_limits lim = { 16 << 10, 0, 0, 0 };
    uint64_t ctx[8], r;
    moth_lang_error e;
    moth_chunk *c;
    moth_exec x;
    uint32_t i, cpu;
    int rc;

    memset(w, 0, sizeof(*w));
    if (moth_state_new(&w->s, &pv, 8, 4, 2, &A) != 0)
        abort();
    if (lang_compile(&c, w->s, 0, src, size, &lim, unroll, &A, &e) != 0) {
        w->refused = e.what;
        return;
    }
    w->compiled = 1;
    w->nprogs = moth_chunk_nprogs(c);
    rc = moth_chunk_run(c, &x, 0, &r);
    w->runs[w->nruns++] = fz_end_of(c, 0, rc, &x, r);
    for (i = 1; i < w->nprogs && w->nruns + 2 <= FZ_RUNS; i++)
        for (cpu = 0; cpu < 2; cpu++) {
            memset(&x, 0, sizeof(x));
            for (r = 0; r < 8; r++)
                ctx[r] = r * 0x9e3779b97f4a7c15ull ^ (cpu + i);
            x.prog = moth_chunk_prog(c, i);
            x.ctx = ctx;
            x.cpu = cpu;
            rc = moth_run(&x, &r);
            w->runs[w->nruns++] = fz_end_of(c, i, rc, &x, r);
        }
    while (w->nnames < FZ_NAMES && moth_state_name(w->s, w->nnames, &w->names[w->nnames]) == 0)
        w->nnames++;
    moth_chunk_free(c, &A);
}

/* A refusal one way may make and another not: what the chunk takes of a
   limit, which a loop takes more or less of as it compiles. */
static int fz_a_limit(const char *what)
{
    static const char *const limits[] = {
        "past the instructions",            /* copies of an unrolled loop */
        "longest run passes",               /* a repeated loop's steps */
        "past 8 deep",                      /* a repeated loop is a call */
        "MOTH_MAX_CALLS",
        "512-byte stack",
        "fits the stack below",
        "compile arena",                    /* what each copy allocates */
        "more than ten registers",
    };
    uint32_t i;

    for (i = 0; i < sizeof(limits) / sizeof(limits[0]); i++)
        if (strstr(what, limits[i]) != 0)
            return 1;
    return 0;
}

static int fz_same_end(const fz_end *a, const fz_end *b)
{
    return a->ok == b->ok && a->fault == b->fault && a->lang == b->lang && a->answer == b->answer;
}

static int fz_same_name(const moth_name *a, const moth_name *b)
{
    return a->len == b->len && memcmp(a->name, b->name, a->len) == 0 && a->kind == b->kind &&
           a->type == b->type && a->value == b->value;
}

/* Every way that compiled ends each run as the others do and leaves the same
   names with the same values. A way may be refused where another is not only
   for a limit: a repeated loop costs more steps and a call deeper, and an
   unrolled one more instructions. A loop that holds a function literal makes a program for
   each copy where it unrolls, so ways with other counts of programs number
   the host's handles otherwise, and are not compared. */
static void fz_ways(const char *src, size_t size)
{
    static const uint32_t unroll[FZ_WAYS] = { GEN_UNROLL_NODES, 0, UINT32_MAX };
    fz_way w[FZ_WAYS];
    uint32_t i, j;

    for (i = 0; i < FZ_WAYS; i++)
        fz_way_run(&w[i], src, size, unroll[i]);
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
        }
    for (i = 0; i < FZ_WAYS; i++)
        moth_state_free(w[i].s, &A);
}

/* Twice in one space of one state, so the second meets every name the first
   left; then those forgotten, and once in another space. */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    moth_state *s;
    char *src;
    moth_name nm;
    uint32_t i;

    if (moth_state_new(&s, &pv, 8, 4, 2, &A) != 0)
        abort();
    /* a copy of its own size, so ASan sees a read past the text */
    src = malloc(size ? size : 1);
    memcpy(src, data, size);
    if (fz_one(s, 0, src, size) == 0) {
        (void)fz_one(s, 0, src, size);
        moth_state_forget(s, 0, &A);
        (void)fz_one(s, 1, src, size);
    }
    fz_ways(src, size);
    free(src);
    for (i = 0; moth_state_name(s, i, &nm) == 0; i++)
        if (nm.len == 0 || nm.space != 1)
            abort();
    moth_state_free(s, &A);
    return 0;
}
