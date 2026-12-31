/* SPDX-License-Identifier: GPL-2.0-only */
/* The host both fuzzers' chunks are compiled against, and fuzz/dump.c
   too: what the corpus means depends on it, so it lives in one place. */
#ifndef MOTH_FUZZ_HOST_H
#define MOTH_FUZZ_HOST_H

#include <stdlib.h>
#include <string.h>

/* this tree's moth.h is the language; a BASE's from before is the VM, and
   its language is moth_lang.h */
#if __has_include("moth_vm.h")
#include "moth.h"
#else
#include "moth_lang.h"
#endif

/* A BASE that named its moth_hostfn so, before MOTH_LANG_API. */
#if !defined(MOTH_LANG_API) && defined(MOTH_HOSTFN)
#define MOTH_LANG_API 1
#endif

/* make same-code builds this against a BASE whose provider is a table of
   moth_libfn and one of moth_helper, whose types are MOTH_T_: the names
   here are this tree's, given their old meaning there. */
#if MOTH_LANG_API < 1
#define MOTH_V_U64          MOTH_T_U64
#define MOTH_V_HANDLE       MOTH_T_HANDLE
#define MOTH_P_FN           MOTH_T_FN
#define MOTH_P_U8_ARRAY     MOTH_T_U8_ARRAY
#define MOTH_W_U8           MOTH_T_U8
#define MOTH_W_U16          MOTH_T_U16
#define MOTH_W_U32          MOTH_T_U32
#define MOTH_W_S8           MOTH_T_S8
#define MOTH_W_S16          MOTH_T_S16
#define MOTH_W_S32          MOTH_T_S32
#define MOTH_W_U64          MOTH_T_U64
#define MOTH_W_S64          MOTH_T_S64
#endif

static void *fz_alloc(void *ud, size_t n) { (void)ud; return malloc(n); }
static void fz_free(void *ud, void *p) { (void)ud; free(p); }
static const moth_alloc A = { fz_alloc, fz_free, 0 };

/* The handle of a function the host takes. A fuzzer that runs the functions
   the host takes defines FZ_KEEP and fz_keep, which keeps each function, its
   program and its block, in the order they were taken, and answers that
   order from 1: a handle that is the same however many programs the chunk's
   loops made. dump.c, built against a BASE that may have no block, runs
   nothing, and answers the program's index from 1. */
#ifdef FZ_KEEP
static uint64_t fz_keep(moth_exec *x, uint64_t prog, uint64_t cap);
#else
#define fz_keep(x, prog, cap) ((void)(x), (void)(cap), (prog) + 1)
#endif

static uint64_t fz_later(moth_exec *x, uint64_t tag, uint64_t prog, uint64_t cap, uint64_t a4, uint64_t a5)
{
    if (tag == 0xdead)
        return x->fault = MOTH_FAULT_HELPER, 0;
    return fz_keep(x, prog, cap);
}

static uint64_t fz_idle(moth_exec *x, uint64_t prog, uint64_t cap, uint64_t a3, uint64_t a4, uint64_t a5)
{
    return fz_keep(x, prog, cap);
}

/* The one a callback calls: a function that hands a function on. */
static uint64_t fz_on(moth_exec *x, uint64_t prog, uint64_t cap, uint64_t a3, uint64_t a4, uint64_t a5)
{
    return fz_keep(x, prog, cap);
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

#if MOTH_LANG_API >= 5
/* A number of every value of the array, in their order; its last is then that
   number. Fails on odd i. An array left out has no address and no values. */
static uint64_t fz_sum(moth_exec *x, uint64_t i, uint64_t at, uint64_t n, uint64_t err, uint64_t a5)
{
    int64_t *v = (int64_t *)(uintptr_t)at;
    uint64_t s = i, k;

    if (at % 8 != 0 || (at == 0) != (n == 0) || n > 32)
        abort();
    for (k = 0; k < n; k++)
        s = s * 31 + (uint64_t)v[k];
    if (i & 1) {
        moth_fail(err, 3);
        return 0;
    }
    if (n != 0)
        v[n - 1] = (int64_t)s;
    return s;
}
#endif

static const moth_field fields[] = {
    { "x", 0, 0, MOTH_W_U64 },
    { "v", 8, 6, MOTH_W_U64 },
    { "s", 56, 0, MOTH_W_S64 },
    /* bytes, a name's and one that ends where the record does */
    { "n", 8, 16, MOTH_W_U8 },
    { "t", 59, 5, MOTH_W_U8 },
#ifdef MOTH_BE
    /* narrow ones over the same bytes, at offsets no width divides; left
       out for a library that has none, which make same-code may build */
    { "b", 1, 7, MOTH_W_S8 },
    { "h", 8, 6, MOTH_W_U16 | MOTH_BE },
    { "w", 21, 0, MOTH_W_S32 | MOTH_BE },
    { "q", 57, 0, MOTH_W_U32 },
#endif
};
static const moth_ctx_type ctx_type = { fields, sizeof(fields) / sizeof(fields[0]), 64 };
static const moth_const consts[] = { { "K", 56 } };
#if MOTH_LANG_API >= 1
/* In the order of the helper ids the table before moth_hostfn gave them,
   which moth now gives by place, so the code made is the same. */
static const moth_hostfn fns[] = {
    { .name = "host.later", .fn = fz_later, .cost = 10, .params = { MOTH_V_U64, MOTH_P_FN },
      .result = MOTH_V_HANDLE, .flags = MOTH_AT_TOP, .ctx = &ctx_type },
    { .name = "host.add3", .fn = fz_add3, .cost = 1, .params = { MOTH_V_U64, MOTH_V_U64, MOTH_V_U64 },
      .result = MOTH_V_U64, .flags = MOTH_AT_TOP | MOTH_AT_FN },
    { .name = "host.idle", .fn = fz_idle, .cost = 10, .params = { MOTH_P_FN },
      .result = MOTH_V_HANDLE, .flags = MOTH_AT_TOP },
    { .name = "host.read", .fn = fz_read, .cost = 2, .params = { MOTH_V_U64 },
      .result = MOTH_V_U64, .flags = MOTH_AT_TOP | MOTH_AT_FN | MOTH_FAILS },
    { .name = "host.cstr", .fn = fz_cstr, .cost = 4, .params = { MOTH_V_U64, MOTH_P_U8_ARRAY },
      .result = MOTH_V_U64, .flags = MOTH_AT_TOP | MOTH_AT_FN | MOTH_FAILS },
    { .name = "host.on", .fn = fz_on, .cost = 10, .params = { MOTH_P_FN },
      .result = MOTH_V_HANDLE, .flags = MOTH_AT_FN, .ctx = &ctx_type },
#if MOTH_LANG_API >= 5      /* a BASE from before takes no array of s64 */
    { .name = "host.sum", .fn = fz_sum, .cost = 32, .params = { MOTH_V_U64, MOTH_P_S64_ARRAY }, .nopt = 1,
      .result = MOTH_V_U64, .flags = MOTH_AT_TOP | MOTH_AT_FN | MOTH_FAILS },
#endif
};
static const moth_provider pv = { fns, sizeof(fns) / sizeof(fns[0]), consts, 1 };
#else
static const moth_libfn fns[] = {
    { "host.later", 1, 2, 0, { MOTH_V_U64, MOTH_P_FN }, MOTH_V_HANDLE, MOTH_AT_TOP, &ctx_type, 0 },
    { "host.idle", 3, 1, 0, { MOTH_P_FN }, MOTH_V_HANDLE, MOTH_AT_TOP, 0, 0 },
    { "host.add3", 2, 3, 0, { MOTH_V_U64, MOTH_V_U64, MOTH_V_U64 }, MOTH_V_U64,
      MOTH_AT_TOP | MOTH_AT_FN, 0, 0 },
    { "host.read", 4, 1, 0, { MOTH_V_U64 }, MOTH_V_U64, MOTH_AT_TOP | MOTH_AT_FN, 0, 1 },
    { "host.cstr", 5, 2, 0, { MOTH_V_U64, MOTH_P_U8_ARRAY }, MOTH_V_U64, MOTH_AT_TOP | MOTH_AT_FN, 0, 1 },
    { "host.on", 6, 1, 0, { MOTH_P_FN }, MOTH_V_HANDLE, MOTH_AT_FN, &ctx_type, 0 },
};
static const moth_helper helpers[] = {
    { 1, 10, fz_later, "host.later" },
    { 2, 1, fz_add3, "host.add3" },
    { 3, 10, fz_idle, "host.idle" },
    { 4, 2, fz_read, "host.read" },
    { 5, 4, fz_cstr, "host.cstr" },
    { 6, 10, fz_on, "host.on" },
};
static const moth_provider pv = { fns, 6, helpers, 6, consts, 1 };
#endif

#endif
