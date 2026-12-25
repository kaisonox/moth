/* SPDX-License-Identifier: GPL-2.0-only */
/* libFuzzer: any bytes as a program. What the load accepts must run to EXIT or
   to a fault, inside its regions, under ASan and UBSan: an access the load
   proved is made with no check at all, so ASan is what sees one it got wrong.
   And what it made of a program reads back as the program. Each program runs
   by the table and by the tree, which do the same to it. */
#include <stdlib.h>
#include <string.h>

#include "moth_vm.h"
#include "../src/isa.h"

static void *fz_alloc(void *ud, size_t n) { (void)ud; return malloc(n); }
static void fz_free(void *ud, void *p) { (void)ud; free(p); }
static const moth_alloc A = { fz_alloc, fz_free, 0 };

static uint64_t fz_helper(moth_exec *x, uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e)
{
    if (a == 0xdead)
        x->fault = MOTH_FAULT_HELPER;
    return a ^ b ^ c ^ d ^ e;
}

int moth_run_tree(moth_exec *x, uint64_t *ret);     /* fuzz/tree.c */

/* One run of `p`, by `run`, as the first byte of the input says. */
static int fz_run(int (*run)(moth_exec *, uint64_t *), const moth_prog *p, uint8_t how,
                  const uint8_t *ctx, const uint8_t *cap, moth_exec *x, uint64_t *r0)
{
    int rc;

    memset(x, 0, sizeof(*x));
    x->prog = p;
    x->ctx = ctx;
    x->cap = how & 0x80 ? 0 : cap;      /* a program that reads it ends at once without */
    x->lane = how % 5;       /* 4 is past the per-CPU map's copies */
    *r0 = 0;
    rc = run(x, r0);
    if (x->steps > p->cost)     /* the cost is a bound on every run */
        abort();
    if (x->fault == MOTH_FAULT_ADDR && x->steps != 0) {     /* and an access the load proved never misses */
        uint32_t mode = ISA_MODE(p->insns[x->fault_pc].op);

        if (mode == ISA_PROVEN || mode == ISA_PROVEN_X)
            abort();
    }
    return rc;
}

/* What the maps hold, to or from `b`. */
static size_t fz_maps(moth_map *const *maps, uint32_t n, uint8_t *b, size_t size, int back)
{
    size_t at = 0;
    uint32_t i;

    for (i = 0; i < n; i++) {
        size_t len = maps[i]->type == MOTH_MAP_PERCPU_ARRAY ? (size_t)maps[i]->stride * maps[i]->nlanes
                                                            : maps[i]->len;

        if (len > size - at)
            abort();
        if (back)
            memcpy(maps[i]->data, b + at, len);
        else
            memcpy(b + at, maps[i]->data, len);
        at += len;
    }
    return at;
}

static const moth_helper helpers[] = { { 1, 3, fz_helper, "h" } };

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    static moth_map arr, pcpu;
    static moth_map *maps[] = { &arr, &pcpu };
    static const moth_env env = { helpers, 1, maps, 2, 24, 0, 1u << 16, 16, 0 };
    static int ready;
    uint8_t ctx[24] = { 0 }, cap[16] = { 0 };
    moth_insn *code;
    moth_prog p;
    moth_error e;
    moth_exec x, y;
    uint64_t r0, r1;
    uint8_t was[4096], table[4096], tree[4096];
    size_t len;
    int rc;
    uint32_t n;

    if (!ready) {
        if (moth_map_init(&arr, MOTH_MAP_ARRAY, 8, 4, 0, &A) != 0 ||
            moth_map_init(&pcpu, MOTH_MAP_PERCPU_ARRAY, 16, 2, 4, &A) != 0)
            abort();
        ready = 1;
    }
    if (size < 1)
        return 0;
    n = (uint32_t)((size - 1) / sizeof(moth_insn));
    if (n == 0)
        return 0;
    /* a copy of its own size, so ASan sees a read past the program */
    code = malloc(n * sizeof(*code));
    memcpy(code, data + 1, n * sizeof(*code));
    if (moth_load(&p, code, n, &env, &A, &e) == MOTH_OK) {
        uint32_t i, calls = 0;

        for (i = 0; i < n; i++) {       /* the program reads out as it was given */
            moth_insn in = moth_prog_insn(&p, i);

            if (memcmp(&in, &code[i], sizeof(in)) != 0)
                abort();
        }
        for (i = 0; i < n; i++)
            if ((p.insns[i].op == (ISA_JMP | ISA_K | ISA_CALL) && ISA_SRCREG(&p.insns[i]) != 0) ||
                p.insns[i].op == (ISA_JMP | ISA_K | ISA_MOTH_LOOP))
                calls = 1;
        /* with no call of its own and no loop, each instruction runs once at
           most: a call runs a function as often as it is called, and a loop
           its instructions as many times as its LOOP says */
        if (!calls && p.cost > n + 3 * n)
            abort();
        (void)fz_maps(maps, 2, was, sizeof(was), 0);
        rc = fz_run(moth_run, &p, data[0], ctx, cap, &x, &r0);
        len = fz_maps(maps, 2, table, sizeof(table), 0);
        (void)fz_maps(maps, 2, was, sizeof(was), 1);
        /* the same from the tree, but where a program can tell one stack's
           address from another's: it names r10 */
        if (fz_run(moth_run_tree, &p, data[0], ctx, cap, &y, &r1) != rc && !p.uses_stack)
            abort();
        (void)fz_maps(maps, 2, tree, sizeof(tree), 0);
        if (!p.uses_stack && (r1 != r0 || y.steps != x.steps || y.fault != x.fault || y.fault_pc != x.fault_pc ||
                              y.fault_addr != x.fault_addr || memcmp(tree, table, len) != 0))
            abort();
        moth_unload(&p, &A);
    }
    free(code);
    return 0;
}
