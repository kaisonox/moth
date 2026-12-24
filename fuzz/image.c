/* SPDX-License-Identifier: GPL-2.0-only */
/* libFuzzer: a packed function with any of its bytes changed. What unpacks
   must run to EXIT or to a fault, inside its regions, its when tested inside
   its context, under ASan and UBSan, and pack again as itself; and so must
   every function a run of it hands the host run. The host functions it calls
   take only values, and one a function, whose block it gives itself: a changed
   program hands a host function any address, which no load can see. */
#include <stdlib.h>
#include <string.h>

#include "moth.h"
#include "../src/chunk.h"

static void *fz_alloc(void *ud, size_t n) { (void)ud; return malloc(n); }
static void fz_free(void *ud, void *p) { (void)ud; free(p); }
static const moth_alloc A = { fz_alloc, fz_free, 0 };

static moth_fn *kept;

static uint64_t fz_later(moth_exec *x, uint64_t prog, uint64_t cap, uint64_t a3, uint64_t a4, uint64_t a5)
{
    if (moth_fn_keep(&kept, x, prog, cap, &A) != 0)
        abort();
    return 1;
}

/* The functions a run handed the host: the first few, kept. */
#define FZ_TAKES 4
typedef struct fz_took {
    uint32_t n;
    moth_fn *fn[FZ_TAKES];
} fz_took;

/* Keeps what the bytes hold at `prog`, if anything, with a block of zeros. */
static uint64_t fz_on(moth_exec *x, uint64_t prog, uint64_t cap, uint64_t a3, uint64_t a4, uint64_t a5)
{
    static const uint8_t zero[8 * GEN_MAX_CAPS];
    fz_took *t = x->user;

    if (t == 0 || t->n == FZ_TAKES ||
        moth_fn_keep(&t->fn[t->n], x, prog, cap != 0 ? (uintptr_t)zero : 0, &A) != 0)
        return 0;
    return ++t->n;
}

static uint64_t fz_add(moth_exec *x, uint64_t a, uint64_t b, uint64_t a3, uint64_t a4, uint64_t a5)
{
    return a + b;
}

static uint64_t fz_sub(moth_exec *x, uint64_t a, uint64_t b, uint64_t a3, uint64_t a4, uint64_t a5)
{
    return a - b;
}

static const moth_field fields[] = {
    { "x", 0, 0, MOTH_W_U64 }, { "v", 8, 6, MOTH_W_U64 }, { "p", 56, 0, MOTH_W_U16 | MOTH_BE },
    { "s", 58, 0, MOTH_W_S8 }, { "n", 59, 5, MOTH_W_U8 },
};
static const moth_ctx_type ctx_type = { fields, 5, 64 };
static const moth_hostfn fns[] = {
    { .name = "h.later", .fn = fz_later, .cost = 1, .params = { MOTH_P_FN },
      .result = MOTH_V_HANDLE, .flags = MOTH_AT_TOP, .ctx = &ctx_type },
    { .name = "h.add", .fn = fz_add, .cost = 1, .params = { MOTH_V_U64, MOTH_V_U64 },
      .result = MOTH_V_U64, .flags = MOTH_AT_TOP | MOTH_AT_FN },
    { .name = "h.sub", .fn = fz_sub, .cost = 1, .params = { MOTH_V_U64, MOTH_V_U64 },
      .result = MOTH_V_U64, .flags = MOTH_AT_FN },
    { .name = "h.on", .fn = fz_on, .cost = 1, .params = { MOTH_P_FN },
      .result = MOTH_V_HANDLE, .flags = MOTH_AT_FN, .ctx = &ctx_type },
};
static const moth_provider pv = { fns, 4, 0, 0 };

/* Between them, every part of an image, and every kind of instruction the
   load writes over. */
static const char *const srcs[] = {
    "global g: u64\nh.later(fn(e) { g += e.x\nreturn 100 / e.s })",
    "percpu p: u64\nlet a = h.add(1, 2)\nh.later(fn(e) when e.x != a && (e.p == 80 || e.s < 0) {\n"
    "p += a\nreturn h.sub(h.add(e.x, a), 3) })",
    "global g: u64[4]\nfn sum(n: u64) -> u64 { let t = 0\nfor i in 0..n max 300 { t += i }\nreturn t }\n"
    "h.later(fn(e) { let b: u64[4]\nb[1] = sum(e.v(1))\ng[e.v(2)] = b[e.v(3)]\nreturn h.add(b[1], sum(3)) })",
    "h.later(fn(e) when starts(e.n, \"ab\") { for i in 0..6 max 6 { if e.v(i) == 3 { return i } }\nreturn 9 })",
    "global g: u64\nh.later(fn(e) { let k = e.x\nh.on(fn(d) when d.x == k || d.s < k { g += k\nreturn 9 / d.x })\n"
    "return h.add(k, 1) })",
    "percpu p: u64\nh.later(fn(e) { let k = e.x\nfor i in 0..2 max 2 { h.on(fn(d) when d.v(1) != k {\n"
    "let j = d.x + k\nh.on(fn(c) when c.p != j { p += j\nreturn h.sub(c.x, j) })\nreturn i }) }\nreturn 1 })",
};
#define NSRCS (sizeof(srcs) / sizeof(srcs[0]))

static struct { uint8_t b[4096]; uint32_t len; } base[NSRCS];
static moth_state *s;

/* One run of `f`, which it frees, on a context of its own size, so ASan sees a
   read past it; and one of each function that run handed the host, once `f` is
   gone. A changed one may hand on itself, so no deeper than `depth`. */
static void fz_run(moth_fn *f, uint8_t fill, uint32_t depth)
{
    uint8_t *ctx;
    uint32_t nt;
    const moth_test *t = moth_fn_when(f, &nt);
    fz_took took = { 0 };
    moth_input in = { 0, fill & 1, depth != 0 ? &took : 0 };
    moth_result r;

    /* a changed head may ask for a context of any size */
    if (f->p->env.ctx_size > 1 << 16) {
        moth_fn_free(f, &A);
        return;
    }
    in.ctx = ctx = malloc(f->p->env.ctx_size);
    memset(ctx, fill, f->p->env.ctx_size);
    (void)moth_when_pass(t, nt, ctx);
    (void)moth_fn_run(f, &in, &r);
    if (r.steps > f->p->prog.cost)
        abort();
    free(ctx);
    moth_fn_free(f, &A);
    while (took.n-- > 0)
        fz_run(took.fn[took.n], (uint8_t)(fill + took.n), depth - 1);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    static const moth_lang_limits lim = { .cost = 1 << 14 };
    moth_lang_error e;
    moth_result r;
    moth_chunk *c;
    moth_fn *f, *g;
    uint8_t *b, *again;
    uint32_t len, n, i;

    if (s == 0) {
        moth_state_config cfg = { .provider = &pv, .globals = 8, .percpu = 2, .lanes = 2 };

        if (moth_state_new(&s, &cfg, &A) != 0)
            abort();
        for (i = 0; i < NSRCS; i++) {
            if (moth_compile(&c, s, i, srcs[i], strlen(srcs[i]), 0, &A, &e) != 0 ||
                moth_chunk_run(c, 0, &r) != 0)
                abort();
            base[i].len = moth_fn_pack(kept, base[i].b, sizeof(base[i].b));
            if (base[i].len == 0 || base[i].len > sizeof(base[i].b))
                abort();
            moth_fn_free(kept, &A);
            moth_chunk_free(c, &A);
        }
    }
    if (size < 2)
        return 0;
    /* which image and how many bytes fewer, then a place and a byte each */
    i = data[0] % NSRCS;
    len = base[i].len - (data[1] < 0xe0 ? 0 : data[1] - 0xe0);
    b = malloc(len);
    memcpy(b, base[i].b, len);
    for (data += 2, size -= 2; size >= 3; data += 3, size -= 3)
        b[(data[0] | (uint32_t)data[1] << 8) % len] ^= data[2];

    if (moth_fn_unpack(&f, s, b, len, &lim, &A, &e) != 0) {
        if (f != 0 || e.what == 0)
            abort();
        free(b);
        return 0;
    }
    /* whatever was changed, it packs again, and that unpacks as the same: all
       of it, where two runs of a changed program may differ, answering an
       address */
    n = moth_fn_pack(f, 0, 0);
    again = malloc(2 * (size_t)n);
    if (n == 0 || moth_fn_pack(f, again, n) != n || moth_fn_unpack(&g, s, again, n, &lim, &A, &e) != 0 ||
        moth_fn_pack(g, again + n, n) != n || memcmp(again, again + n, n) != 0 ||
        g->p->prog.cost != f->p->prog.cost)
        abort();
    fz_run(f, 3, 3);
    fz_run(g, 0, 3);
    free(again);
    free(b);
    return 0;
}
