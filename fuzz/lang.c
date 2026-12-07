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

static const moth_field fields[] = {
    { "x", 0, 0, MOTH_T_U64 },
    { "v", 8, 6, MOTH_T_U64 },
    { "s", 56, 0, MOTH_T_S64 },
};
static const moth_ctx_type ctx_type = { fields, 3, 64 };
static const moth_libfn fns[] = {
    { "host.later", 1, 2, 0, { MOTH_T_U64, MOTH_T_FN }, MOTH_T_HANDLE, MOTH_AT_TOP, &ctx_type },
    { "host.idle", 3, 1, 0, { MOTH_T_FN }, MOTH_T_HANDLE, MOTH_AT_TOP, 0 },
    { "host.add3", 2, 3, 0, { MOTH_T_U64, MOTH_T_U64, MOTH_T_U64 }, MOTH_T_U64,
      MOTH_AT_TOP | MOTH_AT_FN, 0 },
};
static const moth_helper helpers[] = {
    { 1, 10, fz_later, "host.later" },
    { 2, 1, fz_add3, "host.add3" },
    { 3, 10, fz_idle, "host.idle" },
};
static const moth_const consts[] = { { "K", 56 } };
static const moth_provider pv = { fns, 3, helpers, 3, consts, 1 };

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    static const moth_lang_limits lim = { 16 << 10, 2, 0 };
    uint64_t ctx[8], r;
    moth_lang_error e;
    moth_chunk *c;
    moth_exec x;
    uint32_t i, cpu;
    char *src;

    /* a copy of its own size, so ASan sees a read past the text */
    src = malloc(size ? size : 1);
    memcpy(src, data, size);
    if (moth_compile(&c, src, size, &pv, &lim, &A, &e) != 0) {
        if (e.what == 0)
            abort();
        free(src);
        return 0;
    }
    free(src);
    (void)moth_chunk_run(c, &x, 0, &r);
    for (i = 1; i < moth_chunk_nprogs(c); i++)
        for (cpu = 0; cpu < 2; cpu++) {
            memset(&x, 0, sizeof(x));
            for (r = 0; r < 8; r++)
                ctx[r] = r * 0x9e3779b97f4a7c15ull ^ (cpu + i);
            x.prog = moth_chunk_prog(c, i);
            x.ctx = ctx;
            x.cpu = cpu;
            (void)moth_run(&x, &r);
        }
    {
        const char *name;
        uint32_t len;
        int percpu;
        moth_type t;
        uint64_t v;

        for (i = 0; moth_chunk_name(c, i, &name, &len, &percpu, &t, &v) == 0; i++)
            if (len == 0)
                abort();
    }
    moth_chunk_free(c, &A);
    return 0;
}
