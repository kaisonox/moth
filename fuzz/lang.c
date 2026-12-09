/* libFuzzer: any bytes as a chunk. What compiles must load, and its top
   level and every function the host keeps must run to EXIT or to a fault, under ASan and
   UBSan; what does not compile must say where. */
#include <stdlib.h>
#include <string.h>

#include "moth_lang.h"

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
    free(src);
    for (i = 0; moth_state_name(s, i, &nm) == 0; i++)
        if (nm.len == 0 || nm.space != 1)
            abort();
    moth_state_free(s, &A);
    return 0;
}
