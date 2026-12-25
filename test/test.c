/* SPDX-License-Identifier: GPL-2.0-only */
/* The host tests: every instruction class, every load refusal, every fault. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "asm.h"

static int checks, fails;

#define CHECK(c) do {                                                   \
        checks++;                                                       \
        if (!(c)) {                                                     \
            fails++;                                                    \
            printf("%s:%d: %s\n", __FILE__, __LINE__, #c);              \
        }                                                               \
    } while (0)

#define CHECK_EQ(a, b) do {                                             \
        uint64_t a_ = (uint64_t)(a), b_ = (uint64_t)(b);                \
        checks++;                                                       \
        if (a_ != b_) {                                                 \
            fails++;                                                    \
            printf("%s:%d: %s == %s: 0x%llx != 0x%llx\n", __FILE__,     \
                   __LINE__, #a, #b, (unsigned long long)a_,            \
                   (unsigned long long)b_);                             \
        }                                                               \
    } while (0)

static void *host_alloc(void *ud, size_t n) { (void)ud; return malloc(n); }
static void host_free(void *ud, void *p) { (void)ud; free(p); }
static const moth_alloc A = { host_alloc, host_free, 0 };

static uint64_t h_add3(moth_exec *x, uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e)
{
    (void)x; (void)d; (void)e;
    return a + b + c;
}

static uint64_t h_fail(moth_exec *x, uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e)
{
    (void)a; (void)b; (void)c; (void)d; (void)e;
    x->fault = MOTH_FAULT_HELPER;
    x->fault_addr = 77;
    return 0;
}

static const moth_helper helpers[] = {
    { 1, 5, h_add3, "add3" },
    { 2, 1, h_fail, "fail" },
};

static moth_map arr, pcpu;
static moth_map *maps[] = { &arr, &pcpu };
static const moth_env env = { helpers, 2, maps, 2, 16, 0, 0, 16, 0 };
static uint8_t ctx[16] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16 };
static uint8_t cap[16] = { 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x28,
                           0x29, 0x2a, 0x2b, 0x2c, 0x2d, 0x2e, 0x2f, 0x30 };

#define PROG(...) ((const moth_insn[]){ __VA_ARGS__ }), \
    (uint32_t)(sizeof((const moth_insn[]){ __VA_ARGS__ }) / sizeof(moth_insn))

/* What the load made of a program reads back as the program it was given. */
static void reads_back(const moth_prog *p, const moth_insn *c, int line)
{
    uint32_t i;

    checks++;
    for (i = 0; i < p->n; i++) {
        moth_insn in = moth_prog_insn(p, i);

        if (memcmp(&in, &c[i], sizeof(in)) != 0) {
            printf("%s:%d: instruction %u reads back as %02x %02x %d %d\n", __FILE__, line, i,
                   in.op, in.regs, in.off, in.imm);
            fails++;
            return;
        }
    }
}

/* load and run on `cpu`; the load must pass */
static int run_(const moth_insn *c, uint32_t n, uint32_t cpu, uint64_t *r0, moth_exec *out, int line)
{
    moth_prog p;
    moth_error e;
    moth_exec x;
    int rc;

    if (moth_load(&p, c, n, &env, &A, &e) != MOTH_OK) {
        printf("%s:%d: load refused at %u: %s\n", __FILE__, line, e.pc, e.what);
        fails++;
        return -1000;
    }
    reads_back(&p, c, line);
    memset(&x, 0, sizeof(x));
    x.prog = &p;
    x.ctx = ctx;
    x.cap = cap;
    x.lane = cpu;
    *r0 = 0;
    rc = moth_run(&x, r0);
    if (x.steps > p.cost) {     /* every run, whichever way it ends */
        printf("%s:%d: %llu steps past a cost of %llu\n", __FILE__, line,
               (unsigned long long)x.steps, (unsigned long long)p.cost);
        fails++;
    }
    checks++;
    if (out)
        *out = x;
    moth_unload(&p, &A);
    return rc;
}

static uint64_t ev_(const moth_insn *c, uint32_t n, int line)
{
    uint64_t r0;
    int rc = run_(c, n, 0, &r0, 0, line);

    if (rc != 0) {
        printf("%s:%d: run faulted: %d\n", __FILE__, line, rc);
        fails++;
    }
    return r0;
}

/* r0 of a program that ends in EXIT */
#define EV(...)       ev_(PROG(__VA_ARGS__, EXIT()), __LINE__)
/* the fault a program ends in, and the exec it left */
#define FAULT(x, ...) ({ uint64_t r0_; run_(PROG(__VA_ARGS__, EXIT()), 0, &r0_, &(x), __LINE__); })
/* what a load says */
#define LOADS(...)    load_(PROG(__VA_ARGS__))

static moth_load_err load_(const moth_insn *c, uint32_t n)
{
    moth_prog p;
    moth_error e;
    moth_load_err r = moth_load(&p, c, n, &env, &A, &e);

    if (r == MOTH_OK) {
        reads_back(&p, c, __LINE__);
        moth_unload(&p, &A);
    }
    return r;
}

/* r0 = 1 if the jump is taken */
#define TAKEN(j) EV(MOV64_K(0, 0), j, EXIT(), MOV64_K(0, 1))

static void test_alu64(void)
{
    CHECK_EQ(EV(MOV64_K(0, -1)), 0xffffffffffffffffULL);
    CHECK_EQ(EV(LD64(0, 0xffffffffffffffffULL), ALU64_K(ISA_ADD, 0, 1)), 0);
    CHECK_EQ(EV(MOV64_K(0, 5), ALU64_K(ISA_SUB, 0, 7)), (uint64_t)-2);
    CHECK_EQ(EV(MOV64_K(0, 6), ALU64_K(ISA_MUL, 0, 7)), 42);
    CHECK_EQ(EV(MOV64_K(0, 42), ALU64_K(ISA_DIV, 0, 5)), 8);
    CHECK_EQ(EV(MOV64_K(0, 42), MOV64_K(2, 0), ALU64_X(ISA_DIV, 0, 2)), 0);
    CHECK_EQ(EV(MOV64_K(0, 10), ALU64_K(ISA_DIV, 0, -1)), 0);   /* imm is u64 max */
    CHECK_EQ(EV(MOV64_K(0, -42), MOV64_K(2, 5), SALU64_X(ISA_DIV, 0, 2)), (uint64_t)-8);
    CHECK_EQ(EV(LD64(0, 0x8000000000000000ULL), MOV64_K(2, -1), SALU64_X(ISA_DIV, 0, 2)),
             0x8000000000000000ULL);
    CHECK_EQ(EV(MOV64_K(0, 42), MOV64_K(2, 0), ALU64_X(ISA_MOD, 0, 2)), 42);
    CHECK_EQ(EV(MOV64_K(0, 43), ALU64_K(ISA_MOD, 0, 5)), 3);
    CHECK_EQ(EV(MOV64_K(0, -13), MOV64_K(2, 3), SALU64_X(ISA_MOD, 0, 2)), (uint64_t)-1);
    CHECK_EQ(EV(LD64(0, 0x8000000000000000ULL), MOV64_K(2, -1), SALU64_X(ISA_MOD, 0, 2)), 0);
    CHECK_EQ(EV(MOV64_K(0, 0x0f), ALU64_K(ISA_OR, 0, 0xf0)), 0xff);
    CHECK_EQ(EV(MOV64_K(0, 0x3c), ALU64_K(ISA_AND, 0, 0x0f)), 0x0c);
    CHECK_EQ(EV(MOV64_K(0, 0xff), ALU64_K(ISA_XOR, 0, 0x0f)), 0xf0);
    CHECK_EQ(EV(MOV64_K(0, 1), MOV64_K(2, 65), ALU64_X(ISA_LSH, 0, 2)), 2);
    CHECK_EQ(EV(MOV64_K(0, -1), ALU64_K(ISA_RSH, 0, 60)), 0xf);
    CHECK_EQ(EV(MOV64_K(0, -16), ALU64_K(ISA_ARSH, 0, 2)), (uint64_t)-4);
    CHECK_EQ(EV(MOV64_K(0, 5), ALU64_K(ISA_NEG, 0, 0)), (uint64_t)-5);
    CHECK_EQ(EV(MOV64_K(2, 0x80), MOVSX64(0, 2, 8)), 0xffffffffffffff80ULL);
    CHECK_EQ(EV(MOV64_K(2, 0x8000), MOVSX64(0, 2, 16)), 0xffffffffffff8000ULL);
    CHECK_EQ(EV(MOV32_K(2, 0x80000000), MOVSX64(0, 2, 32)), 0xffffffff80000000ULL);
    CHECK_EQ(EV(LD64(0, 0x0102030405060708ULL), BSWAP(0, 16)), 0x0807);
    CHECK_EQ(EV(LD64(0, 0x0102030405060708ULL), BSWAP(0, 32)), 0x08070605);
    CHECK_EQ(EV(LD64(0, 0x0102030405060708ULL), BSWAP(0, 64)), 0x0807060504030201ULL);
    CHECK_EQ(EV(LD64(0, 0x123456789abcdef0ULL)), 0x123456789abcdef0ULL);
}

static void test_alu32(void)
{
    CHECK_EQ(EV(MOV32_K(0, -1)), 0xffffffff);
    CHECK_EQ(EV(LD64(0, 0xffffffff00000005ULL), ALU32_K(ISA_ADD, 0, 1)), 6);
    CHECK_EQ(EV(MOV32_K(0, -1), ALU32_K(ISA_ADD, 0, 1)), 0);
    CHECK_EQ(EV(LD64(0, 0x10000002aULL), MOV64_K(2, 0), ALU32_X(ISA_MOD, 0, 2)), 0x2a);
    CHECK_EQ(EV(MOV64_K(0, 42), MOV64_K(2, 0), ALU32_X(ISA_DIV, 0, 2)), 0);
    CHECK_EQ(EV(MOV32_K(0, -42), MOV32_K(2, 5), SALU32_X(ISA_DIV, 0, 2)), 0xfffffff8);
    CHECK_EQ(EV(MOV32_K(0, 0x80000000), MOV32_K(2, -1), SALU32_X(ISA_DIV, 0, 2)), 0x80000000);
    CHECK_EQ(EV(MOV32_K(0, 0x80000000), MOV32_K(2, -1), SALU32_X(ISA_MOD, 0, 2)), 0);
    CHECK_EQ(EV(MOV32_K(0, -13), MOV32_K(2, 3), SALU32_X(ISA_MOD, 0, 2)), 0xffffffff);
    CHECK_EQ(EV(MOV64_K(0, 1), MOV64_K(2, 33), ALU32_X(ISA_LSH, 0, 2)), 2);
    CHECK_EQ(EV(MOV32_K(0, -16), ALU32_K(ISA_ARSH, 0, 2)), 0xfffffffc);
    CHECK_EQ(EV(MOV64_K(0, -1), ALU32_K(ISA_RSH, 0, 28)), 0xf);
    CHECK_EQ(EV(MOV64_K(0, 5), ALU32_K(ISA_NEG, 0, 0)), 0xfffffffb);
    CHECK_EQ(EV(MOV64_K(2, 0x80), MOVSX32(0, 2, 8)), 0xffffff80);
    CHECK_EQ(EV(MOV64_K(2, 0x8000), MOVSX32(0, 2, 16)), 0xffff8000);
    CHECK_EQ(EV(LD64(0, 0x0102030405060708ULL), END_LE(0, 16)), 0x0708);
    CHECK_EQ(EV(LD64(0, 0x0102030405060708ULL), END_LE(0, 32)), 0x05060708);
    CHECK_EQ(EV(LD64(0, 0x0102030405060708ULL), END_LE(0, 64)), 0x0102030405060708ULL);
    CHECK_EQ(EV(LD64(0, 0x0102030405060708ULL), END_BE(0, 16)), 0x0807);
    CHECK_EQ(EV(LD64(0, 0x0102030405060708ULL), END_BE(0, 64)), 0x0807060504030201ULL);
}

static void test_jmp(void)
{
    CHECK_EQ(TAKEN(JMP_K(ISA_JEQ, 0, 0, 1)), 1);
    CHECK_EQ(TAKEN(JMP_K(ISA_JEQ, 0, 1, 1)), 0);
    CHECK_EQ(EV(MOV64_K(0, 0), MOV64_K(2, -1), JMP_K(ISA_JEQ, 2, -1, 1), EXIT(), MOV64_K(0, 1)), 1);
    CHECK_EQ(EV(MOV64_K(0, 0), MOV64_K(2, -1), JMP_K(ISA_JGT, 2, 1, 1), EXIT(), MOV64_K(0, 1)), 1);
    CHECK_EQ(EV(MOV64_K(0, 0), MOV64_K(2, -1), JMP_K(ISA_JSGT, 2, 1, 1), EXIT(), MOV64_K(0, 1)), 0);
    CHECK_EQ(EV(MOV64_K(0, 0), MOV64_K(2, -1), JMP_K(ISA_JSLT, 2, 1, 1), EXIT(), MOV64_K(0, 1)), 1);
    CHECK_EQ(EV(MOV64_K(0, 0), MOV64_K(2, 3), JMP_K(ISA_JGE, 2, 3, 1), EXIT(), MOV64_K(0, 1)), 1);
    CHECK_EQ(EV(MOV64_K(0, 0), MOV64_K(2, 3), JMP_K(ISA_JLE, 2, 3, 1), EXIT(), MOV64_K(0, 1)), 1);
    CHECK_EQ(EV(MOV64_K(0, 0), MOV64_K(2, 3), JMP_K(ISA_JLT, 2, 3, 1), EXIT(), MOV64_K(0, 1)), 0);
    CHECK_EQ(EV(MOV64_K(0, 0), MOV64_K(2, -3), JMP_K(ISA_JSGE, 2, -3, 1), EXIT(), MOV64_K(0, 1)), 1);
    CHECK_EQ(EV(MOV64_K(0, 0), MOV64_K(2, -3), JMP_K(ISA_JSLE, 2, -4, 1), EXIT(), MOV64_K(0, 1)), 0);
    CHECK_EQ(EV(MOV64_K(0, 0), MOV64_K(2, 6), JMP_K(ISA_JSET, 2, 2, 1), EXIT(), MOV64_K(0, 1)), 1);
    CHECK_EQ(EV(MOV64_K(0, 0), MOV64_K(2, 6), JMP_K(ISA_JNE, 2, 6, 1), EXIT(), MOV64_K(0, 1)), 0);
    CHECK_EQ(EV(MOV64_K(0, 0), MOV64_K(2, 6), MOV64_K(3, 7), JMP_X(ISA_JLT, 2, 3, 1), EXIT(), MOV64_K(0, 1)), 1);
    /* JMP32 compares the low halves */
    CHECK_EQ(EV(MOV64_K(0, 0), LD64(2, 0x100000005ULL), JMP32_K(ISA_JEQ, 2, 5, 1), EXIT(), MOV64_K(0, 1)), 1);
    CHECK_EQ(EV(MOV64_K(0, 0), LD64(2, 0x100000005ULL), JMP_K(ISA_JEQ, 2, 5, 1), EXIT(), MOV64_K(0, 1)), 0);
    CHECK_EQ(EV(MOV64_K(0, 0), MOV32_K(2, -1), JMP32_K(ISA_JSLT, 2, 0, 1), EXIT(), MOV64_K(0, 1)), 1);
    CHECK_EQ(EV(MOV64_K(0, 0), MOV32_K(2, -1), MOV64_K(3, 1), JMP32_X(ISA_JGT, 2, 3, 1), EXIT(), MOV64_K(0, 1)), 1);
    CHECK_EQ(EV(MOV64_K(0, 0), JA(1), EXIT(), MOV64_K(0, 1)), 1);
    CHECK_EQ(EV(MOV64_K(0, 0), JA32(1), EXIT(), MOV64_K(0, 1)), 1);
    CHECK_EQ(EV(MOV64_K(0, 0), JA(0), MOV64_K(0, 1)), 1);
}

static void test_mem(void)
{
    moth_exec x;

    CHECK_EQ(EV(ST(ISA_DW, 10, -8, -2), LDX(ISA_DW, 0, 10, -8)), (uint64_t)-2);
    CHECK_EQ(EV(MOV32_K(2, 0x11223344), STX(ISA_W, 10, 2, -4), LDX(ISA_B, 0, 10, -4)), 0x44);
    CHECK_EQ(EV(MOV32_K(2, 0x11223344), STX(ISA_W, 10, 2, -4), LDX(ISA_H, 0, 10, -2)), 0x1122);
    CHECK_EQ(EV(ST(ISA_B, 10, -1, 0x80), LDXSX(ISA_B, 0, 10, -1)), 0xffffffffffffff80ULL);
    CHECK_EQ(EV(ST(ISA_H, 10, -2, 0x8000), LDXSX(ISA_H, 0, 10, -2)), 0xffffffffffff8000ULL);
    CHECK_EQ(EV(ST(ISA_W, 10, -4, 0x80000000), LDXSX(ISA_W, 0, 10, -4)), 0xffffffff80000000ULL);
    CHECK_EQ(EV(LDX(ISA_DW, 0, 10, -512)), 0);          /* the stack is zeroed */
    CHECK_EQ(EV(LDX(ISA_W, 0, 1, 4)), 0x08070605);      /* the context */
    CHECK_EQ(EV(LDX(ISA_DW, 0, 1, 8)), 0x100f0e0d0c0b0a09ULL);

    CHECK_EQ(FAULT(x, LDX(ISA_DW, 0, 10, 0)), -MOTH_FAULT_ADDR);
    CHECK_EQ(FAULT(x, LDX(ISA_DW, 0, 10, -513)), -MOTH_FAULT_ADDR);
    CHECK_EQ(FAULT(x, LDX(ISA_B, 0, 10, -513)), -MOTH_FAULT_ADDR);
    CHECK_EQ(FAULT(x, LDX(ISA_DW, 0, 1, 12)), -MOTH_FAULT_ADDR);
    CHECK_EQ(FAULT(x, STX(ISA_W, 1, 0, 0)), -MOTH_FAULT_ADDR);   /* ctx is read only */
    CHECK_EQ(FAULT(x, MOV64_K(0, 1), LD64(2, 0x1000), LDX(ISA_DW, 0, 2, 0)), -MOTH_FAULT_ADDR);
    CHECK_EQ(x.fault, MOTH_FAULT_ADDR);
    CHECK_EQ(x.fault_addr, 0x1000);
    CHECK_EQ(x.fault_pc, 3);
}

/* Every run from one place, so that each has its frame where the last had it. */
__attribute__((__noinline__)) static int run_here(const moth_prog *p, uint64_t *r0)
{
    static const uint8_t ctx[16];
    moth_exec x;

    memset(&x, 0, sizeof(x));
    x.prog = p;
    x.ctx = ctx;
    return moth_run(&x, r0);
}

/* A program that names r10 nowhere has no stack: the bytes are not cleared
   for it, so one that works out where they lie, as from a context on the
   same stack, faults there. One that names r10 reads the same address. */
static void test_no_stack(void)
{
    enum { RUNS = 2048 };       /* more than the frames ASan gives a function in turn */
    const moth_insn top[] = { MOV64_X(0, 10), EXIT() };
    moth_prog p, rd, wr, named;
    moth_error e;
    uint64_t at = 0, r0;
    uint32_t i, read = 0, wrote = 0, found = 0, dirty = 0;

    CHECK_EQ(moth_load(&p, top, 2, &env, &A, &e), MOTH_OK);
    CHECK_EQ(run_here(&p, &at), 0);
    {
        const moth_insn a[] = { LD64(2, at - 8), LDX(ISA_DW, 0, 2, 0), EXIT() };
        const moth_insn b[] = { LD64(2, at - 8), ST(ISA_DW, 2, 0, 1), EXIT() };
        const moth_insn c[] = { MOV64_X(3, 10), LD64(2, at - 8), LDX(ISA_DW, 0, 2, 0), EXIT() };

        CHECK_EQ(moth_load(&rd, a, 4, &env, &A, &e), MOTH_OK);
        CHECK_EQ(moth_load(&wr, b, 4, &env, &A, &e), MOTH_OK);
        CHECK_EQ(moth_load(&named, c, 5, &env, &A, &e), MOTH_OK);
    }
    for (i = 0; i < RUNS; i++) {
        read += run_here(&rd, &r0) != -MOTH_FAULT_ADDR;
        wrote += run_here(&wr, &r0) != -MOTH_FAULT_ADDR;
        if (run_here(&named, &r0) == 0) {
            found++;
            dirty += r0 != 0;
        }
    }
    CHECK_EQ(read, 0);
    CHECK_EQ(wrote, 0);
    CHECK(found != 0);
    CHECK_EQ(dirty, 0);
    moth_unload(&p, &A);
    moth_unload(&rd, &A);
    moth_unload(&wr, &A);
    moth_unload(&named, &A);
}

/* A load and a store at every address of a map, those their size does not
   divide too, by each width: proved, and at an offset the run works out. */
static void test_unaligned(void)
{
    static const uint8_t sizes[] = { ISA_B, ISA_H, ISA_W, ISA_DW }, bytes[] = { 1, 2, 4, 8 };
    const uint64_t v = 0x8191a1b1c1d1e1f1ull;
    uint8_t *m = moth_map_value(&arr, 0, 0), want[32], was[32];
    uint32_t w, off, known;

    memcpy(was, m, sizeof(was));
    for (w = 0; w < 4; w++)
        for (off = 0; off <= 16; off++)
            for (known = 0; known < 2; known++) {
                uint32_t sz = sizes[w], up = 64 - 8 * bytes[w];
                /* r2 is the map's value, and with `off` in a register a sum the load cannot follow */
                const moth_insn add = known ? ALU64_K(ISA_ADD, 2, off) : ALU64_X(ISA_ADD, 2, 4);

                memset(m, 0x5a, sizeof(want));
                memset(want, 0x5a, sizeof(want));
                memcpy(want + off, &v, bytes[w]);
                CHECK_EQ(EV(LDMAP(2, 0, 0), LD64(3, v), MOV64_K(4, off), add, STX(sz, 2, 3, 0), LDX(sz, 0, 2, 0)),
                         v << up >> up);
                CHECK(memcmp(m, want, sizeof(want)) == 0);
                if (sz != ISA_DW)
                    CHECK_EQ(EV(LDMAP(2, 0, 0), MOV64_K(4, off), add, LDXSX(sz, 0, 2, 0)),
                             (uint64_t)((int64_t)(v << up) >> up));
                (void)EV(LDMAP(2, 0, 0), MOV64_K(4, off), add, ST(sz, 2, 0, -2), MOV64_K(0, 0));
                memset(want + off, 0xff, bytes[w]);
                want[off] = 0xfe;
                CHECK(memcmp(m, want, sizeof(want)) == 0);
            }
    memcpy(m, was, sizeof(was));
}

/* A run starts with 0 in every register but the three it is given, whatever
   the run before it left where they are kept. */
static void test_registers(void)
{
    enum { RUNS = 2048 };       /* as test_no_stack's */
    static const uint8_t reg[] = { 0, 3, 4, 5, 6, 7, 8, 9 };
    const moth_insn fill[] = {
        MOV64_K(0, -1), MOV64_K(1, -1), MOV64_K(2, -1), MOV64_K(3, -1), MOV64_K(4, -1), MOV64_K(5, -1),
        MOV64_K(6, -1), MOV64_K(7, -1), MOV64_K(8, -1), MOV64_K(9, -1), EXIT(),
    };
    moth_prog full, p;
    moth_error e;
    uint64_t r0;
    uint32_t i, k, left;

    CHECK_EQ(moth_load(&full, fill, sizeof(fill) / sizeof(fill[0]), &env, &A, &e), MOTH_OK);
    for (k = 0; k < sizeof(reg); k++) {
        const moth_insn c[] = { MOV64_X(0, reg[k]), EXIT() };

        CHECK_EQ(moth_load(&p, c, 2, &env, &A, &e), MOTH_OK);
        for (i = 0; i < RUNS; i++)
            (void)run_here(&full, &r0);
        for (i = left = 0; i < RUNS; i++)
            left += run_here(&p, &r0) != 0 || r0 != 0;
        CHECK_EQ(left, 0);
        moth_unload(&p, &A);
    }
    moth_unload(&full, &A);
}

static void test_maps(void)
{
    static const moth_insn count[] = {
        LDMAP(2, 1, 0),
        LDX(ISA_DW, 0, 2, 0),
        ALU64_K(ISA_ADD, 0, 1),
        STX(ISA_DW, 2, 0, 0),
        EXIT(),
    };
    moth_exec x;
    uint64_t r0;
    int i, bad = 0;

    CHECK_EQ(EV(LDMAP(2, 0, 8), ST(ISA_DW, 2, 0, 7), MOV64_K(0, 0)), 0);
    CHECK_EQ(*(uint64_t *)moth_map_value(&arr, 0, 1), 7);
    CHECK_EQ(*(uint64_t *)moth_map_value(&arr, 9, 1), 7);        /* one copy for every CPU */
    CHECK_EQ(FAULT(x, LDMAP(2, 0, 32), ST(ISA_DW, 2, 0, 7)), -MOTH_FAULT_ADDR);
    CHECK_EQ(FAULT(x, LDMAP(2, 0, 28), ST(ISA_DW, 2, 0, 7)), -MOTH_FAULT_ADDR);

    for (i = 0; i < 1000; i++)
        bad += run_(count, sizeof(count) / sizeof(count[0]), 3, &r0, 0, __LINE__) != 0;
    for (i = 0; i < 5; i++)
        bad += run_(count, sizeof(count) / sizeof(count[0]), 0, &r0, 0, __LINE__) != 0;
    CHECK_EQ(bad, 0);
    CHECK_EQ(*(uint64_t *)moth_map_value(&pcpu, 3, 0), 1000);
    CHECK_EQ(*(uint64_t *)moth_map_value(&pcpu, 0, 0), 5);
    CHECK_EQ(*(uint64_t *)moth_map_value(&pcpu, 1, 0), 0);
    CHECK(moth_map_value(&pcpu, 4, 0) == 0);
    CHECK_EQ(run_(count, sizeof(count) / sizeof(count[0]), 4, &r0, &x, __LINE__), -MOTH_FAULT_LANE);

    /* one CPU's view does not reach the next CPU's copy */
    CHECK_EQ(FAULT(x, LDMAP(2, 1, 0), ALU64_K(ISA_ADD, 2, 64), ST(ISA_DW, 2, 0, 1)), -MOTH_FAULT_ADDR);
}

/* An allocator whose every block starts 16 bytes past a line, as malloc's
   may: the block it gave is kept 8 bytes before it, so a free of any other
   address is caught. */
static int odd_live;

static void *odd_alloc(void *ud, size_t n)
{
    uint8_t *raw = malloc(n + 96), *q;

    (void)ud;
    if (raw == 0)
        return 0;
    q = (uint8_t *)(((uintptr_t)raw + 16 + 63) & ~(uintptr_t)63) + 16;
    memcpy(q - 8, &raw, sizeof(raw));
    odd_live++;
    return q;
}

static void odd_free(void *ud, void *p)
{
    uint8_t *raw;

    (void)ud;
    memcpy(&raw, (uint8_t *)p - 8, sizeof(raw));
    odd_live--;
    free(raw);
}

/* Each lane's copy of a per-CPU array starts on a cache line of its own,
   however the host's allocator aligns, so two lanes never write one line. */
static void test_map_lines(void)
{
    static const moth_alloc odd = { odd_alloc, odd_free, 0 };
    static const uint32_t sizes[] = { 8, 56, 64, 72, 200 };
    moth_map m;
    uint32_t i, lane;

    for (i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
        CHECK_EQ(moth_map_init(&m, MOTH_MAP_PERCPU_ARRAY, sizes[i], 1, 4, &odd), 0);
        for (lane = 0; lane < 4; lane++) {
            uintptr_t first = (uintptr_t)moth_map_value(&m, lane, 0);

            CHECK_EQ(first % 64, 0);
            if (lane > 0)
                CHECK(((uintptr_t)moth_map_value(&m, lane - 1, 0) + sizes[i] - 1) / 64 < first / 64);
            memset((void *)first, 0xff, sizes[i]);      /* every byte its own, under ASan */
        }
        moth_map_fini(&m, &odd);
    }
    CHECK_EQ(odd_live, 0);
}

static void test_atomic(void)
{
    moth_exec x;
    uint64_t *v;

    v = moth_map_value(&arr, 0, 2);
    *v = 0;
    CHECK_EQ(EV(LDMAP(2, 0, 16), MOV64_K(3, 5), ATOM(ISA_DW, 2, 3, 0, ISA_ADD),
                ATOM(ISA_DW, 2, 3, 0, ISA_ADD | ISA_FETCH), MOV64_X(0, 3)), 5);
    CHECK_EQ(*v, 10);
    CHECK_EQ(EV(LDMAP(2, 0, 16), MOV64_K(3, 9), ATOM(ISA_DW, 2, 3, 0, ISA_XCHG), MOV64_X(0, 3)), 10);
    CHECK_EQ(*v, 9);
    CHECK_EQ(EV(LDMAP(2, 0, 16), MOV64_K(0, 9), MOV64_K(3, 4), ATOM(ISA_DW, 2, 3, 0, ISA_CMPXCHG)), 9);
    CHECK_EQ(*v, 4);
    CHECK_EQ(EV(LDMAP(2, 0, 16), MOV64_K(0, 9), MOV64_K(3, 1), ATOM(ISA_DW, 2, 3, 0, ISA_CMPXCHG)), 4);
    CHECK_EQ(*v, 4);
    CHECK_EQ(EV(LDMAP(2, 0, 16), MOV64_K(3, 3), ATOM(ISA_DW, 2, 3, 0, ISA_OR | ISA_FETCH), MOV64_X(0, 3)), 4);
    CHECK_EQ(*v, 7);
    CHECK_EQ(EV(LDMAP(2, 0, 16), MOV64_K(3, 6), ATOM(ISA_DW, 2, 3, 0, ISA_AND), MOV64_K(0, 0)), 0);
    CHECK_EQ(*v, 6);
    CHECK_EQ(EV(LDMAP(2, 0, 16), MOV64_K(3, 5), ATOM(ISA_DW, 2, 3, 0, ISA_XOR), MOV64_K(0, 0)), 0);
    CHECK_EQ(*v, 3);
    /* 32 bits: the low word of the value, and a fetch is zero-extended */
    *v = 0xfffffffe;
    CHECK_EQ(EV(LDMAP(2, 0, 16), MOV64_K(3, -1), ATOM(ISA_W, 2, 3, 0, ISA_ADD | ISA_FETCH), MOV64_X(0, 3)),
             0xfffffffe);
    CHECK_EQ(*v, 0xfffffffd);
    CHECK_EQ(FAULT(x, LDMAP(2, 0, 4), MOV64_K(3, 1), ATOM(ISA_DW, 2, 3, 0, ISA_ADD)), -MOTH_FAULT_ALIGN);
    CHECK_EQ(FAULT(x, LDMAP(2, 0, 2), MOV64_K(3, 1), ATOM(ISA_W, 2, 3, 0, ISA_ADD)), -MOTH_FAULT_ALIGN);

    /* each operation, with FETCH and without, of each width: what it leaves
       in memory, and in src what it found or what src held */
    {
        static const struct { int32_t op; uint64_t left; } ops[] = {
            { ISA_ADD, 0xc + 0xa }, { ISA_OR, 0xc | 0xa }, { ISA_AND, 0xc & 0xa }, { ISA_XOR, 0xc ^ 0xa },
        };
        static const uint8_t sizes[] = { ISA_W, ISA_DW };
        uint32_t i, k, f;

        for (i = 0; i < 4; i++)
            for (k = 0; k < 2; k++)
                for (f = 0; f < 2; f++) {
                    *v = 0xc;
                    CHECK_EQ(EV(LDMAP(2, 0, 16), MOV64_K(3, 0xa),
                                ATOM(sizes[k], 2, 3, 0, ops[i].op | (f ? ISA_FETCH : 0)), MOV64_X(0, 3)),
                             f ? 0xc : 0xa);
                    CHECK_EQ(*v, ops[i].left);
                }
    }
}

static void test_call(void)
{
    moth_exec x;

    CHECK_EQ(EV(MOV64_K(1, 1), MOV64_K(2, 2), MOV64_K(3, 3), CALL(1)), 6);
    CHECK_EQ(FAULT(x, MOV64_K(0, 0), CALL(2)), -MOTH_FAULT_HELPER);
    CHECK_EQ(x.fault_addr, 77);
    CHECK_EQ(x.fault_pc, 1);
    CHECK_EQ(LOADS(CALL(99), EXIT()), MOTH_E_HELPER);
}

static void test_refusals(void)
{
    moth_prog p;
    moth_error e;

    CHECK_EQ(moth_load(&p, 0, 0, &env, &A, &e), MOTH_E_SIZE);
    CHECK_EQ(LOADS(JA(-1), EXIT()), MOTH_E_BACKWARD);
    CHECK_EQ(LOADS(MOV64_K(0, 0), JA(-2), EXIT()), MOTH_E_BACKWARD);
    CHECK_EQ(LOADS(MOV64_K(0, 0), JMP_K(ISA_JEQ, 0, 0, -2), EXIT()), MOTH_E_BACKWARD);
    CHECK_EQ(LOADS(MOV64_K(0, 0), JMP_K(ISA_JEQ, 0, 0, -1), EXIT()), MOTH_E_BACKWARD);
    CHECK_EQ(LOADS(JA32(-1), EXIT()), MOTH_E_BACKWARD);
    CHECK_EQ(LOADS(JA(5), EXIT()), MOTH_E_JUMP);
    CHECK_EQ(LOADS(JA(1), LD64(0, 1), EXIT()), MOTH_E_JUMP);      /* into a second slot */
    CHECK_EQ(LOADS(MOV64_K(0, 1)), MOTH_E_END);
    CHECK_EQ(LOADS(MOV64_K(0, 1), LD64(0, 1)), MOTH_E_END);
    CHECK_EQ(LOADS(MOV64_K(10, 1), EXIT()), MOTH_E_REG);
    CHECK_EQ(LOADS(MOV64_K(11, 1), EXIT()), MOTH_E_REG);
    CHECK_EQ(LOADS(MOV64_X(0, 11), EXIT()), MOTH_E_REG);
    CHECK_EQ(LOADS(LDX(ISA_DW, 10, 1, 0), EXIT()), MOTH_E_REG);
    CHECK_EQ(LOADS(I(ISA_ALU64 | ISA_K | ISA_ADD, 0, 3, 0, 1), EXIT()), MOTH_E_FIELD);
    CHECK_EQ(LOADS(I(ISA_ALU64 | ISA_X | ISA_ADD, 0, 3, 0, 1), EXIT()), MOTH_E_FIELD);
    CHECK_EQ(LOADS(I(ISA_ALU64 | ISA_K | ISA_ADD, 0, 0, 1, 1), EXIT()), MOTH_E_FIELD);
    CHECK_EQ(LOADS(I(ISA_JMP | ISA_EXIT, 0, 0, 0, 1)), MOTH_E_FIELD);
    CHECK_EQ(LOADS(I(ISA_ALU64 | ISA_X | ISA_NEG, 0, 0, 0, 0), EXIT()), MOTH_E_FIELD);
    CHECK_EQ(LOADS(MOVSX32(0, 2, 32), EXIT()), MOTH_E_FIELD);
    CHECK_EQ(LOADS(I(ISA_ALU64 | ISA_K | ISA_MOV, 0, 0, 8, 0), EXIT()), MOTH_E_FIELD);
    CHECK_EQ(LOADS(I(ISA_ALU64 | ISA_K | ISA_END, 0, 0, 0, 8), EXIT()), MOTH_E_FIELD);
    CHECK_EQ(LOADS(I(0xf7, 0, 0, 0, 0), EXIT()), MOTH_E_OPCODE);
    CHECK_EQ(LOADS(I(0xe6, 0, 0, 0, 0), EXIT()), MOTH_E_OPCODE);              /* LOOP is JMP's alone */
    CHECK_EQ(LOADS(I(ISA_JMP32 | ISA_EXIT, 0, 0, 0, 0), EXIT()), MOTH_E_FIELD);
    CHECK_EQ(LOADS(I(ISA_JMP | ISA_CALL, 0, 2, 0, 0), EXIT()), MOTH_E_OPCODE);    /* by BTF id */
    CHECK_EQ(LOADS(I(ISA_JMP | ISA_CALL, 0, 3, 0, 1), EXIT(), EXIT()), MOTH_E_OPCODE);
    CHECK_EQ(LOADS(I(ISA_JMP | ISA_CALL, 0, 1, 0, 0), EXIT()), MOTH_E_END);       /* runs into it */
    CHECK_EQ(LOADS(I(ISA_LD_IMM64, 0, 0, 0, 1)), MOTH_E_WIDE);
    CHECK_EQ(LOADS(I(ISA_LD_IMM64, 0, 0, 0, 1), I(0, 1, 0, 0, 0), EXIT()), MOTH_E_WIDE);
    CHECK_EQ(LOADS(I(ISA_LD_IMM64, 0, 1, 0, 0), I(0, 0, 0, 0, 0), EXIT()), MOTH_E_OPCODE);
    CHECK_EQ(LOADS(I(ISA_LD | ISA_W | 0x20, 0, 0, 0, 0), EXIT()), MOTH_E_OPCODE);  /* legacy packet */
    CHECK_EQ(LOADS(LDMAP(0, 2, 0), EXIT()), MOTH_E_MAP);
    CHECK_EQ(LOADS(LDMAP(0, -1, 0), EXIT()), MOTH_E_MAP);
    CHECK_EQ(LOADS(LDXSX(ISA_DW, 0, 10, -8), EXIT()), MOTH_E_OPCODE);
    CHECK_EQ(LOADS(ATOM(ISA_H, 10, 2, -8, ISA_ADD), EXIT()), MOTH_E_OPCODE);
    CHECK_EQ(LOADS(ATOM(ISA_DW, 10, 2, -8, 0x10), EXIT()), MOTH_E_OPCODE);
    CHECK_EQ(LOADS(ATOM(ISA_DW, 10, 2, -8, 0xe0), EXIT()), MOTH_E_FIELD);
    CHECK_EQ(LOADS(ATOM(ISA_DW, 2, 10, 0, ISA_ADD | ISA_FETCH), EXIT()), MOTH_E_REG);
    CHECK_EQ(LOADS(I(ISA_ST | ISA_ATOMIC | ISA_DW, 10, 0, -8, 0), EXIT()), MOTH_E_OPCODE);
    CHECK_EQ(LOADS(I(ISA_ST | ISA_MEM | ISA_DW, 10, 2, -8, 0), EXIT()), MOTH_E_FIELD);
}

static void test_cost(void)
{
    moth_prog p;
    moth_error e;
    const moth_insn diamond[] = {
        MOV64_K(0, 0),
        JMP_K(ISA_JEQ, 0, 0, 2),
        MOV64_K(2, 0),
        MOV64_K(3, 0),
        CALL(1),
        EXIT(),
    };
    const moth_insn flat[] = { MOV64_K(0, 0), EXIT() };

    CHECK_EQ(moth_load(&p, diamond, 6, &env, &A, &e), MOTH_OK);
    CHECK_EQ(p.cost, 11);       /* every instruction, and add3 at 5 */
    CHECK_EQ(p.uses_stack, 0);
    moth_unload(&p, &A);
    CHECK_EQ(moth_load(&p, flat, 2, &env, &A, &e), MOTH_OK);
    CHECK_EQ(p.cost, 2);
    moth_unload(&p, &A);
}

/* The instructions a program may have: the env's, MOTH_MAX_INSNS by default,
   never past MOTH_INSNS_LIMIT. */
static void test_insns_limit(void)
{
    static moth_insn code[MOTH_INSNS_LIMIT + 1];
    moth_env big = env, over = env;
    moth_prog p;
    moth_error e;
    moth_exec x;
    uint64_t r0 = 0;
    uint32_t i, n = 3 * MOTH_MAX_INSNS;

    for (i = 0; i + 1 < n; i++)
        code[i] = ALU64_K(ISA_ADD, 0, 1);
    code[n - 1] = EXIT();
    big.max_insns = MOTH_INSNS_LIMIT;
    over.max_insns = MOTH_INSNS_LIMIT + 1;
    CHECK_EQ(moth_load(&p, code, n, &env, &A, &e), MOTH_E_SIZE);
    CHECK_EQ(moth_load(&p, code, n, &big, &A, &e), MOTH_OK);
    memset(&x, 0, sizeof(x));
    x.prog = &p;
    CHECK_EQ(moth_run(&x, &r0), 0);
    CHECK_EQ(r0, n - 1);
    CHECK_EQ(x.steps, n);
    CHECK_EQ(p.cost, n);
    moth_unload(&p, &A);
    CHECK_EQ(moth_load(&p, code, n, &over, &A, &e), MOTH_E_SIZE);

    /* at the limit, a jump from the first instruction to the last still fits */
    code[0] = JMP_K(ISA_JEQ, 0, 0, MOTH_INSNS_LIMIT - 2);
    for (i = 1; i + 1 < MOTH_INSNS_LIMIT; i++)
        code[i] = ALU64_K(ISA_ADD, 0, 1);
    code[MOTH_INSNS_LIMIT - 1] = EXIT();
    CHECK_EQ(moth_load(&p, code, MOTH_INSNS_LIMIT, &big, &A, &e), MOTH_OK);
    memset(&x, 0, sizeof(x));
    x.prog = &p;
    CHECK_EQ(moth_run(&x, &r0), 0);
    CHECK_EQ(r0, 0);
    CHECK_EQ(x.steps, 2);
    moth_unload(&p, &A);
    CHECK_EQ(moth_load(&p, code, MOTH_INSNS_LIMIT + 1, &big, &A, &e), MOTH_E_SIZE);
}

/* Whether the load proved the access at `pc` lands inside its region. */
static int proven_(const moth_insn *c, uint32_t n, uint32_t pc, int line)
{
    moth_prog p;
    moth_error e;
    uint32_t cls, mode;

    if (moth_load(&p, c, n, &env, &A, &e) != MOTH_OK) {
        printf("%s:%d: load refused at %u: %s\n", __FILE__, line, e.pc, e.what);
        fails++;
        return -1;
    }
    cls = ISA_CLASS(p.insns[pc].op);
    mode = ISA_MODE(p.insns[pc].op);
    moth_unload(&p, &A);
    if (cls != ISA_LDX && cls != ISA_ST && cls != ISA_STX) {
        printf("%s:%d: no access at %u\n", __FILE__, line, pc);
        fails++;
        return -1;
    }
    return mode == ISA_PROVEN || mode == ISA_PROVEN_X;
}

#define PROVEN(pc, ...) proven_(PROG(__VA_ARGS__, EXIT()), (pc), __LINE__)

static void test_prove(void)
{
    moth_exec x;
    uint64_t r0;

    /* the stack, through r10 and through a copy moved by constants */
    CHECK_EQ(PROVEN(0, STX(ISA_DW, 10, 1, -8)), 1);
    CHECK_EQ(PROVEN(0, ST(ISA_DW, 10, -512, 7)), 1);
    CHECK_EQ(PROVEN(0, LDX(ISA_B, 0, 10, -1)), 1);
    CHECK_EQ(PROVEN(0, LDXSX(ISA_W, 0, 10, -4)), 1);
    CHECK_EQ(PROVEN(3, MOV64_X(2, 10), ALU64_K(ISA_ADD, 2, -32), ALU64_K(ISA_SUB, 2, 8),
                    STX(ISA_DW, 2, 1, 0)), 1);
    CHECK_EQ(EV(MOV64_X(2, 10), ALU64_K(ISA_ADD, 2, -16), ST(ISA_DW, 2, 0, 41),
                LDX(ISA_DW, 0, 10, -16), ALU64_K(ISA_ADD, 0, 1)), 42);
    /* past either end of the stack: left to the run, which faults as before */
    CHECK_EQ(PROVEN(0, STX(ISA_DW, 10, 1, 0)), 0);
    CHECK_EQ(PROVEN(0, STX(ISA_DW, 10, 1, -4)), 0);
    CHECK_EQ(PROVEN(0, STX(ISA_DW, 10, 1, -520)), 0);
    CHECK_EQ(PROVEN(0, LDX(ISA_W, 0, 10, -514)), 0);
    CHECK_EQ(FAULT(x, STX(ISA_DW, 10, 1, -4)), -MOTH_FAULT_ADDR);

    /* a map: in bounds of its value, and the next byte past it is not */
    CHECK_EQ(PROVEN(2, LDMAP(2, 0, 0), LDX(ISA_DW, 0, 2, 24)), 1);
    CHECK_EQ(PROVEN(2, LDMAP(2, 0, 8), LDX(ISA_DW, 0, 2, 16)), 1);
    CHECK_EQ(PROVEN(2, LDMAP(2, 0, 8), LDX(ISA_DW, 0, 2, 24)), 0);
    CHECK_EQ(PROVEN(2, LDMAP(2, 0, 0), LDX(ISA_B, 0, 2, -1)), 0);
    CHECK_EQ(FAULT(x, LDMAP(2, 0, 8), LDX(ISA_DW, 0, 2, 24)), -MOTH_FAULT_ADDR);
    /* a per-CPU map: this CPU's copy, proved once for all of them */
    CHECK_EQ(PROVEN(3, LDMAP(2, 1, 0), MOV64_K(3, 5), STX(ISA_DW, 2, 3, 0)), 1);
    CHECK_EQ(run_(PROG(LDMAP(2, 1, 0), MOV64_K(3, 5), STX(ISA_DW, 2, 3, 0), LDX(ISA_DW, 0, 2, 0),
                       EXIT()), 3, &r0, 0, __LINE__), 0);
    CHECK_EQ(r0, 5);
    CHECK_EQ(*(uint64_t *)moth_map_value(&pcpu, 3, 0), 5);
    CHECK_EQ(*(uint64_t *)moth_map_value(&pcpu, 2, 0), 0);
    *(uint64_t *)moth_map_value(&pcpu, 3, 0) = 0;
    /* an atomic is proved, and its alignment still checked at the run */
    CHECK_EQ(PROVEN(3, LDMAP(2, 0, 0), MOV64_K(3, 1), ATOM(ISA_DW, 2, 3, 8, ISA_ADD)), 1);
    CHECK_EQ(FAULT(x, LDMAP(2, 0, 0), MOV64_K(3, 1), ATOM(ISA_DW, 2, 3, 4, ISA_ADD)),
             -MOTH_FAULT_ALIGN);
    CHECK_EQ(EV(LDMAP(2, 0, 0), MOV64_K(0, 3), ATOM(ISA_DW, 2, 0, 16, ISA_XCHG),
                MOV64_K(0, 9), ATOM(ISA_DW, 2, 0, 16, ISA_XCHG)), 3);
    *(uint64_t *)moth_map_value(&arr, 0, 2) = 0;

    /* what the registers hold, and what makes it unknown */
    CHECK_EQ(PROVEN(2, MOV64_X(2, 10), ALU32_K(ISA_ADD, 2, -8), STX(ISA_W, 2, 1, 0)), 0);
    CHECK_EQ(PROVEN(2, MOV64_X(2, 10), ALU64_X(ISA_ADD, 2, 3), STX(ISA_W, 2, 1, -8)), 0);
    CHECK_EQ(PROVEN(2, MOV64_X(2, 10), MOVSX64(2, 2, 32), STX(ISA_W, 2, 1, -8)), 0);
    CHECK_EQ(PROVEN(2, MOV64_X(2, 10), LDX(ISA_DW, 2, 10, -8), STX(ISA_DW, 2, 1, -8)), 0);
    CHECK_EQ(PROVEN(2, LD64(2, 0x1000), STX(ISA_DW, 2, 1, 0)), 0);
    /* a call takes r0 to r5, and leaves r6 to r9 */
    CHECK_EQ(PROVEN(3, MOV64_X(5, 10), MOV64_X(6, 10), CALL(1), STX(ISA_DW, 5, 1, -8)), 0);
    CHECK_EQ(PROVEN(3, MOV64_X(5, 10), MOV64_X(6, 10), CALL(1), STX(ISA_DW, 6, 1, -8)), 1);
    /* a fetch writes its source, and CMPXCHG writes r0 */
    CHECK_EQ(PROVEN(4, LDMAP(2, 0, 0), MOV64_X(3, 10), ATOM(ISA_DW, 2, 3, 0, ISA_ADD | ISA_FETCH),
                    STX(ISA_DW, 3, 1, -8)), 0);
    CHECK_EQ(PROVEN(4, LDMAP(2, 0, 0), MOV64_X(0, 10), ATOM(ISA_DW, 2, 3, 0, ISA_CMPXCHG),
                    STX(ISA_DW, 0, 1, -8)), 0);

    /* paths that meet keep what they agree on */
    CHECK_EQ(PROVEN(5, MOV64_X(2, 10), JMP_K(ISA_JEQ, 1, 0, 1), MOV64_X(2, 10),
                    ALU64_K(ISA_ADD, 2, 0), MOV64_K(0, 0), STX(ISA_DW, 2, 1, -8)), 1);
    CHECK_EQ(PROVEN(5, MOV64_X(2, 10), JMP_K(ISA_JEQ, 1, 0, 2), LDMAP(2, 0, 0),
                    MOV64_K(0, 0), STX(ISA_DW, 2, 1, -8)), 0);
    CHECK_EQ(PROVEN(4, MOV64_X(2, 10), JMP_K(ISA_JEQ, 1, 0, 1), ALU64_K(ISA_ADD, 2, -8),
                    MOV64_K(0, 0), STX(ISA_DW, 2, 1, -8)), 0);
    /* reached only by a jump: what the jump brings */
    CHECK_EQ(PROVEN(3, MOV64_X(2, 10), JA(1), MOV64_K(2, 0), STX(ISA_DW, 2, 1, -8)), 1);
    /* reached by nothing: proves nothing */
    CHECK_EQ(PROVEN(3, MOV64_X(2, 10), EXIT(), MOV64_K(0, 0), STX(ISA_DW, 2, 1, -8)), 0);

    /* the context: r1 on entry and its copies, read only, within ctx_size */
    CHECK_EQ(PROVEN(0, LDX(ISA_DW, 0, 1, 8)), 1);
    CHECK_EQ(PROVEN(1, MOV64_X(2, 1), LDX(ISA_B, 0, 2, 15)), 1);
    CHECK_EQ(PROVEN(0, LDX(ISA_DW, 0, 1, 9)), 0);
    CHECK_EQ(PROVEN(0, LDX(ISA_B, 0, 1, -1)), 0);
    CHECK_EQ(PROVEN(1, MOV64_K(2, 1), STX(ISA_B, 1, 2, 0)), 0);
    CHECK_EQ(FAULT(x, MOV64_K(2, 1), STX(ISA_B, 1, 2, 0)), -MOTH_FAULT_ADDR);
    CHECK_EQ(PROVEN(1, CALL(1), LDX(ISA_B, 0, 1, 0)), 0);
    CHECK_EQ(PROVEN(2, MOV64_X(6, 1), CALL(1), LDX(ISA_B, 0, 6, 0)), 1);
    CHECK_EQ(EV(LDX(ISA_B, 0, 1, 3), LDX(ISA_H, 2, 1, 14), ALU64_X(ISA_ADD, 0, 2)), 4 + 0x100f);

    /* the block: r2 on entry and its copies, read only, within cap_size */
    CHECK_EQ(PROVEN(0, LDX(ISA_DW, 0, 2, 8)), 1);
    CHECK_EQ(PROVEN(2, MOV64_X(3, 2), ALU64_K(ISA_ADD, 3, 8), LDX(ISA_DW, 0, 3, 0)), 1);
    CHECK_EQ(PROVEN(0, LDX(ISA_DW, 0, 2, 9)), 0);
    CHECK_EQ(PROVEN(0, LDX(ISA_B, 0, 2, -1)), 0);
    CHECK_EQ(FAULT(x, LDX(ISA_DW, 0, 2, 9)), -MOTH_FAULT_ADDR);
    CHECK_EQ(PROVEN(1, MOV64_K(3, 1), STX(ISA_B, 2, 3, 0)), 0);
    CHECK_EQ(FAULT(x, MOV64_K(3, 1), STX(ISA_B, 2, 3, 0)), -MOTH_FAULT_ADDR);
    CHECK_EQ(PROVEN(1, CALL(1), LDX(ISA_B, 0, 2, 0)), 0);
    CHECK_EQ(PROVEN(2, MOV64_X(7, 2), CALL(1), LDX(ISA_B, 0, 7, 0)), 1);
    CHECK_EQ(EV(LDX(ISA_B, 0, 2, 3), LDX(ISA_H, 3, 2, 14), ALU64_X(ISA_ADD, 0, 3)), 0x24 + 0x302f);

    /* the modes are the load's own: a program that names one is refused */
    CHECK_EQ(LOADS(I(ISA_LDX | ISA_PROVEN | ISA_DW, 0, 10, -8, 0), EXIT()), MOTH_E_OPCODE);
    CHECK_EQ(LOADS(I(ISA_LDX | ISA_PROVEN_X | ISA_W, 0, 10, -8, 0), EXIT()), MOTH_E_OPCODE);
    CHECK_EQ(LOADS(I(ISA_ST | ISA_PROVEN | ISA_DW, 10, 0, -8, 0), EXIT()), MOTH_E_OPCODE);
    CHECK_EQ(LOADS(I(ISA_STX | ISA_PROVEN | ISA_DW, 10, 1, -8, 0), EXIT()), MOTH_E_OPCODE);
    CHECK_EQ(LOADS(I(ISA_STX | ISA_PROVEN_X | ISA_DW, 10, 1, -8, ISA_ADD), EXIT()), MOTH_E_OPCODE);
}

/* A program the load proved reads its context, run with none: it ends before
   its first instruction, where it could not have read one, rather than at
   the read. One that reads none runs with none. */
static void test_no_ctx(void)
{
    const moth_insn reads[] = { MOV64_K(0, 0), JMP_K(ISA_JEQ, 0, 0, 1), LDX(ISA_B, 0, 1, 0), EXIT() };
    const moth_insn none[] = { MOV64_K(0, 7), EXIT() };
    moth_prog p;
    moth_error e;
    moth_exec x;
    uint64_t r0 = 0;

    CHECK_EQ(moth_load(&p, reads, 4, &env, &A, &e), MOTH_OK);
    CHECK_EQ(p.needs_ctx, 1);
    memset(&x, 0, sizeof(x));
    x.prog = &p;
    CHECK_EQ(moth_run(&x, &r0), -MOTH_FAULT_ADDR);
    CHECK_EQ(x.fault_pc, 0);
    CHECK_EQ(x.fault_addr, 0);
    CHECK_EQ(x.steps, 0);
    x.ctx = ctx;
    CHECK_EQ(moth_run(&x, &r0), 0);     /* the read stepped over: 0 */
    CHECK_EQ(r0, 0);
    moth_unload(&p, &A);

    CHECK_EQ(moth_load(&p, none, 2, &env, &A, &e), MOTH_OK);
    CHECK_EQ(p.needs_ctx, 0);
    CHECK_EQ(p.needs_cap, 0);
    memset(&x, 0, sizeof(x));
    x.prog = &p;
    CHECK_EQ(moth_run(&x, &r0), 0);
    CHECK_EQ(r0, 7);
    moth_unload(&p, &A);
}

/* The same for the block: a program the load proved reads it, run with none,
   ends before its first instruction. */
static void test_no_cap(void)
{
    const moth_insn reads[] = { MOV64_K(0, 0), JMP_K(ISA_JEQ, 0, 0, 1), LDX(ISA_B, 0, 2, 0), EXIT() };
    moth_prog p;
    moth_error e;
    moth_exec x;
    uint64_t r0 = 0;

    CHECK_EQ(moth_load(&p, reads, 4, &env, &A, &e), MOTH_OK);
    CHECK_EQ(p.needs_cap, 1);
    CHECK_EQ(p.needs_ctx, 0);
    memset(&x, 0, sizeof(x));
    x.prog = &p;
    x.ctx = ctx;
    CHECK_EQ(moth_run(&x, &r0), -MOTH_FAULT_ADDR);
    CHECK_EQ(x.fault_pc, 0);
    CHECK_EQ(x.fault_addr, 0);
    CHECK_EQ(x.steps, 0);
    x.cap = cap;
    CHECK_EQ(moth_run(&x, &r0), 0);     /* the read stepped over: 0 */
    CHECK_EQ(r0, 0);
    moth_unload(&p, &A);
}

#define LCALL(k)    I(ISA_JMP | ISA_CALL, 0, ISA_PSEUDO_CALL, 0, k)

/* Calls to a program's own functions: forward, with r0 to answer, r6 to r9
   kept, a frame of their own, and EXIT back to the caller. */
static void test_local_calls(void)
{
    static moth_insn chain[2 * (MOTH_MAX_CALLS + 2)];
    moth_prog p;
    moth_error e;
    moth_exec x;
    uint64_t r0;
    uint32_t i, n;

    /* f(5) * 3, plus 1: the call, its answer, and the cost through it */
    CHECK_EQ(run_(PROG(MOV64_K(1, 5), LCALL(2), ALU64_K(ISA_ADD, 0, 1), EXIT(),
                       MOV64_X(0, 1), ALU64_K(ISA_MUL, 0, 3), EXIT()), 0, &r0, &x, __LINE__), 0);
    CHECK_EQ(r0, 16);
    CHECK_EQ(x.steps, 7);
    CHECK_EQ(moth_load(&p, PROG(MOV64_K(1, 5), LCALL(2), ALU64_K(ISA_ADD, 0, 1), EXIT(),
                                MOV64_X(0, 1), ALU64_K(ISA_MUL, 0, 3), EXIT()), &env, &A, &e), MOTH_OK);
    CHECK_EQ(p.cost, 7);
    moth_unload(&p, &A);
    /* called twice: each run of it counted */
    CHECK_EQ(run_(PROG(MOV64_K(1, 2), LCALL(5), MOV64_X(6, 0), MOV64_K(1, 3), LCALL(2),
                       ALU64_X(ISA_ADD, 0, 6), EXIT(),
                       MOV64_X(0, 1), ALU64_X(ISA_MUL, 0, 1), EXIT()), 0, &r0, &x, __LINE__), 0);
    CHECK_EQ(r0, 4 + 9);
    CHECK_EQ(x.steps, 7 + 2 * 3);
    /* r6 to r9 are the caller's again after the call */
    CHECK_EQ(EV(MOV64_K(6, 7), MOV64_K(9, 8), LCALL(3), ALU64_X(ISA_ADD, 6, 9), MOV64_X(0, 6), EXIT(),
                MOV64_K(6, 99), MOV64_K(9, 99), MOV64_K(0, 0)), 15);
    /* a frame of its own: the callee's r10-8 is not the caller's */
    CHECK_EQ(EV(ST(ISA_DW, 10, -8, 11), LCALL(3), LDX(ISA_DW, 2, 10, -8), ALU64_X(ISA_ADD, 0, 2), EXIT(),
                ST(ISA_DW, 10, -8, 22), LDX(ISA_DW, 0, 10, -8)), 33);
    /* and the caller's frame is where the callee's r10 starts: a pointer
       into it, passed in r1, reaches it */
    CHECK_EQ(EV(ST(ISA_DW, 10, -8, 40), MOV64_X(1, 10), ALU64_K(ISA_ADD, 1, -8), LCALL(2),
                LDX(ISA_DW, 0, 10, -8), EXIT(),
                ST(ISA_DW, 1, 0, 41), MOV64_K(0, 0)), 41);
    /* a helper inside a function, and a fault there: its pc, and the steps */
    CHECK_EQ(EV(LCALL(1), EXIT(), MOV64_K(1, 1), MOV64_K(2, 2), MOV64_K(3, 3), CALL(1)), 6);
    CHECK_EQ(FAULT(x, LCALL(1), EXIT(), MOV64_K(0, 0), CALL(2)), -MOTH_FAULT_HELPER);
    CHECK_EQ(x.fault_pc, 3);
    CHECK_EQ(x.steps, 4);

    /* what a call may not do */
    CHECK_EQ(LOADS(MOV64_K(0, 0), LCALL(-1), EXIT()), MOTH_E_BACKWARD);
    CHECK_EQ(LOADS(MOV64_K(0, 0), LCALL(-2), EXIT()), MOTH_E_BACKWARD);
    CHECK_EQ(LOADS(MOV64_K(0, 0), LCALL(5), EXIT()), MOTH_E_JUMP);
    CHECK_EQ(LOADS(LCALL(0), MOV64_K(0, 0), EXIT()), MOTH_E_END);      /* falls into it */
    CHECK_EQ(LOADS(LCALL(2), EXIT(), LD64(0, 1), EXIT()), MOTH_E_JUMP); /* a wide second half */
    CHECK_EQ(LOADS(MOV64_K(0, 0), LCALL(2), JA(1), EXIT(), MOV64_K(0, 1), EXIT()), MOTH_E_JUMP);
    CHECK_EQ(LOADS(LCALL(2), MOV64_K(0, 0), EXIT(), JA(-3), EXIT()), MOTH_E_BACKWARD);

    /* calls open at once: MOTH_MAX_CALLS, and not one more */
    for (n = MOTH_MAX_CALLS + 1; n <= MOTH_MAX_CALLS + 2; n++) {
        for (i = 0; i + 1 < n; i++) {
            chain[2 * i] = LCALL(1);
            chain[2 * i + 1] = EXIT();
        }
        chain[2 * i] = MOV64_K(0, 77);
        chain[2 * i + 1] = EXIT();
        if (n == MOTH_MAX_CALLS + 1) {
            CHECK_EQ(moth_load(&p, chain, 2 * n, &env, &A, &e), MOTH_OK);
            memset(&x, 0, sizeof(x));
            x.prog = &p;
            x.ctx = ctx;
            CHECK_EQ(moth_run(&x, &r0), 0);
            CHECK_EQ(r0, 77);
            CHECK_EQ(x.steps, 2 * n);
            moth_unload(&p, &A);
        } else {
            CHECK_EQ(moth_load(&p, chain, 2 * n, &env, &A, &e), MOTH_E_CALLS);
        }
    }

    /* frames on the way in share the 512 bytes */
    CHECK_EQ(LOADS(ST(ISA_DW, 10, -504, 1), LCALL(1), EXIT(), ST(ISA_DW, 10, -8, 2), EXIT()), MOTH_OK);
    CHECK_EQ(LOADS(ST(ISA_DW, 10, -512, 1), LCALL(1), EXIT(), ST(ISA_DW, 10, -8, 2), EXIT()), MOTH_E_STACK);
    CHECK_EQ(LOADS(ST(ISA_DW, 10, -256, 1), LCALL(1), EXIT(), ST(ISA_DW, 10, -264, 2), EXIT()), MOTH_E_STACK);
    /* the first function's own frame is the run's to fault, as before */
    CHECK_EQ(LOADS(ST(ISA_DW, 10, -520, 1), MOV64_K(0, 0), EXIT()), MOTH_OK);

    /* proofs inside a function: its own r10, and no context */
    CHECK_EQ(PROVEN(2, LCALL(1), EXIT(), ST(ISA_DW, 10, -8, 1), MOV64_K(0, 0)), 1);
    CHECK_EQ(PROVEN(2, LCALL(1), EXIT(), LDX(ISA_B, 0, 1, 0)), 0);
    CHECK_EQ(PROVEN(2, LCALL(1), EXIT(), LDX(ISA_B, 0, 2, 0)), 0);
    CHECK_EQ(PROVEN(2, MOV64_X(6, 10), LCALL(3), ST(ISA_DW, 6, -8, 1), MOV64_K(0, 0), EXIT(),
                    MOV64_K(0, 0)), 1);
    CHECK_EQ(PROVEN(2, MOV64_X(5, 10), LCALL(3), ST(ISA_DW, 5, -8, 1), MOV64_K(0, 0), EXIT(),
                    MOV64_K(0, 0)), 0);
}

/* `n` loops one inside another, a pass each, their counts r0 to r(n-1) and
   the innermost holding `body`; then r9 into r0 and EXIT. Its length. */
static uint32_t nest(moth_insn *code, uint32_t n, moth_insn body)
{
    uint32_t i, k = 0;

    for (i = 0; i < n; i++)
        code[k++] = MOV64_K(i, 1);
    for (i = 0; i < n; i++)
        code[k++] = LOOP(i, 1, 2 * (n - i) - 1);
    code[k++] = body;
    for (i = n; i-- > 0;)
        code[k++] = NEXT(i);
    code[k++] = MOV64_X(0, 9);
    code[k++] = EXIT();
    return k;
}

/* A loop the VM runs: a LOOP of dst passes, imm at most, and its NEXT, which
   goes back to the loop's first instruction with the pass in dst while
   passes remain. */
static void test_loops(void)
{
    static moth_insn code[3 * MOTH_MAX_CALLS + 16];
    moth_prog p;
    moth_error e;
    moth_exec x;
    uint64_t r0;
    uint32_t n, k;

    /* 0 + 1 + 2 + 3 + 4: the pass in its register at the top of each */
    CHECK_EQ(run_(PROG(MOV64_K(0, 0), MOV64_K(1, 5), LOOP(1, 10, 1), ALU64_X(ISA_ADD, 0, 1), NEXT(1), EXIT()),
                  0, &r0, &x, __LINE__), 0);
    CHECK_EQ(r0, 10);
    CHECK_EQ(x.steps, 2 + 1 + 5 * 2 + 1);
    CHECK_EQ(moth_load(&p, PROG(MOV64_K(0, 0), MOV64_K(1, 5), LOOP(1, 10, 1), ALU64_X(ISA_ADD, 0, 1), NEXT(1),
                                EXIT()), &env, &A, &e), MOTH_OK);
    CHECK_EQ(p.cost, 2 + (1 + 10 * 2) + 1);
    moth_unload(&p, &A);
    /* past the most: the most */
    CHECK_EQ(EV(MOV64_K(0, 0), MOV64_K(1, 100), LOOP(1, 3, 1), ALU64_X(ISA_ADD, 0, 1), NEXT(1)), 0 + 1 + 2);
    CHECK_EQ(EV(MOV64_K(0, 0), MOV64_K(1, -1), LOOP(1, 4, 1), ALU64_X(ISA_ADD, 0, 1), NEXT(1)), 0 + 1 + 2 + 3);
    /* none: on past the NEXT, its register 0 */
    CHECK_EQ(EV(MOV64_K(0, 9), MOV64_K(1, 0), LOOP(1, 4, 1), MOV64_K(0, 5), NEXT(1), ALU64_X(ISA_ADD, 0, 1)), 9);
    CHECK_EQ(run_(PROG(MOV64_K(0, 9), MOV64_K(1, 0), LOOP(1, 4, 1), MOV64_K(0, 5), NEXT(1), EXIT()),
                  0, &r0, &x, __LINE__), 0);
    CHECK_EQ(x.steps, 4);
    /* the count is the VM's: what a pass leaves in the register changes nothing */
    CHECK_EQ(EV(MOV64_K(0, 0), MOV64_K(1, 3), LOOP(1, 3, 2), ALU64_X(ISA_ADD, 0, 1), MOV64_K(1, 1000), NEXT(1)),
             0 + 1 + 2);
    /* out of it, forward: past the NEXT, to it, and by EXIT */
    CHECK_EQ(EV(MOV64_K(0, 0), MOV64_K(1, 100), LOOP(1, 100, 2), JMP_K(ISA_JEQ, 1, 7, 2),
                ALU64_X(ISA_ADD, 0, 1), NEXT(1)), 21);
    CHECK_EQ(EV(MOV64_K(0, 0), MOV64_K(1, 10), LOOP(1, 10, 2), JMP_K(ISA_JGT, 1, 3, 1),
                ALU64_X(ISA_ADD, 0, 1), NEXT(1)), 6);
    CHECK_EQ(EV(MOV64_K(0, 0), MOV64_K(1, 10), LOOP(1, 10, 3), ALU64_X(ISA_ADD, 0, 1), JMP_K(ISA_JNE, 1, 4, 1),
                EXIT(), NEXT(1), MOV64_K(0, 99)), 10);
    /* its cost: imm passes, each the longest way to the NEXT or out, and then
       the longest way on, past the NEXT or from where a pass left */
    CHECK_EQ(run_(PROG(MOV64_K(1, 5), LOOP(1, 5, 2), JMP_K(ISA_JEQ, 1, 2, 2), ALU64_K(ISA_ADD, 0, 1), NEXT(1),
                       ALU64_K(ISA_ADD, 0, 100), ALU64_K(ISA_ADD, 0, 100), EXIT()), 0, &r0, &x, __LINE__), 0);
    CHECK_EQ(r0, 202);
    CHECK_EQ(x.steps, 1 + 1 + 3 + 3 + 1 + 3);
    CHECK_EQ(moth_load(&p, PROG(MOV64_K(1, 5), LOOP(1, 5, 2), JMP_K(ISA_JEQ, 1, 2, 2), ALU64_K(ISA_ADD, 0, 1),
                                NEXT(1), ALU64_K(ISA_ADD, 0, 100), ALU64_K(ISA_ADD, 0, 100), EXIT()),
                       &env, &A, &e), MOTH_OK);
    CHECK_EQ(p.cost, 1 + (1 + 5 * 3 + 3));
    moth_unload(&p, &A);
    /* one inside another, each with a count of its own */
    CHECK_EQ(run_(PROG(MOV64_K(0, 0), MOV64_K(2, 3), LOOP(2, 3, 4), MOV64_K(3, 4), LOOP(3, 4, 1),
                       ALU64_X(ISA_ADD, 0, 2), NEXT(3), NEXT(2), EXIT()), 0, &r0, &x, __LINE__), 0);
    CHECK_EQ(r0, 4 * (0 + 1 + 2));
    CHECK_EQ(x.steps, 2 + 1 + 3 * (1 + 1 + 4 * 2 + 1) + 1);
    CHECK_EQ(moth_load(&p, PROG(MOV64_K(0, 0), MOV64_K(2, 3), LOOP(2, 3, 4), MOV64_K(3, 4), LOOP(3, 4, 1),
                                ALU64_X(ISA_ADD, 0, 2), NEXT(3), NEXT(2), EXIT()), &env, &A, &e), MOTH_OK);
    CHECK_EQ(p.cost, x.steps);
    moth_unload(&p, &A);
    /* a call inside a loop, and a loop inside what it calls: each holds an entry of its own */
    CHECK_EQ(EV(MOV64_K(6, 0), MOV64_K(7, 3), LOOP(7, 3, 2), LCALL(4), ALU64_X(ISA_ADD, 6, 0), NEXT(7),
                MOV64_X(0, 6), EXIT(),
                MOV64_K(0, 0), MOV64_K(1, 2), LOOP(1, 2, 1), ALU64_K(ISA_ADD, 0, 10), NEXT(1)), 3 * 20);
    /* a jump from a loop to the LOOP of another after it */
    CHECK_EQ(EV(MOV64_K(0, 0), MOV64_K(1, 2), LOOP(1, 2, 1), JA(1), NEXT(1), MOV64_K(1, 2), LOOP(1, 2, 1),
                ALU64_K(ISA_ADD, 0, 1), NEXT(1)), 2);
    /* a fault inside one: its pc, and the steps */
    CHECK_EQ(FAULT(x, MOV64_K(1, 3), LOOP(1, 5, 1), CALL(2), NEXT(1)), -MOTH_FAULT_HELPER);
    CHECK_EQ(x.fault_pc, 2);
    CHECK_EQ(x.steps, 4);

    /* proofs inside: a register no pass writes keeps its claim, and after */
    CHECK_EQ(PROVEN(3, MOV64_X(6, 1), MOV64_K(2, 3), LOOP(2, 3, 2), LDX(ISA_DW, 0, 6, 8),
                    ALU64_K(ISA_ADD, 3, 1), NEXT(2)), 1);
    CHECK_EQ(PROVEN(5, MOV64_X(6, 1), MOV64_K(2, 3), LOOP(2, 3, 1), ALU64_K(ISA_ADD, 3, 1), NEXT(2),
                    LDX(ISA_DW, 0, 6, 8)), 1);
    /* one a pass writes claims nothing at the top, though the first pass has it:
       the second reads through what the first left, and faults */
    CHECK_EQ(PROVEN(3, MOV64_X(6, 1), MOV64_K(2, 3), LOOP(2, 3, 2), LDX(ISA_DW, 0, 6, 8), MOV64_X(6, 10),
                    NEXT(2)), 0);
    CHECK_EQ(FAULT(x, MOV64_X(6, 1), MOV64_K(2, 3), LOOP(2, 3, 2), LDX(ISA_DW, 0, 6, 8), MOV64_X(6, 10),
                   NEXT(2)), -MOTH_FAULT_ADDR);
    CHECK_EQ(x.fault_pc, 3);
    /* and a call writes r0 to r5; r6 to r9 it keeps */
    CHECK_EQ(PROVEN(3, MOV64_X(2, 10), MOV64_K(6, 3), LOOP(6, 3, 2), ST(ISA_DW, 2, -8, 1), CALL(1), NEXT(6)), 0);
    CHECK_EQ(PROVEN(3, MOV64_X(7, 10), MOV64_K(6, 3), LOOP(6, 3, 2), ST(ISA_DW, 7, -8, 1), CALL(1), NEXT(6)), 1);
    /* one a pass sets before it reads is proved where it reads */
    CHECK_EQ(PROVEN(3, MOV64_K(2, 3), LOOP(2, 3, 3), MOV64_X(3, 10), ST(ISA_DW, 3, -8, 1), MOV64_K(3, 0),
                    NEXT(2)), 1);

    /* what one may not be */
    CHECK_EQ(LOADS(MOV64_K(1, 1), LOOP(1, 0, 0), NEXT(1), EXIT()), MOTH_E_FIELD);
    CHECK_EQ(LOADS(MOV64_K(1, 1), LOOP(1, 32768, 0), NEXT(1), EXIT()), MOTH_E_FIELD);
    CHECK_EQ(LOADS(MOV64_K(1, 1), LOOP(1, 1, -1), NEXT(1), EXIT()), MOTH_E_FIELD);
    CHECK_EQ(LOADS(MOV64_K(1, 1), LOOP(10, 1, 0), NEXT(10), EXIT()), MOTH_E_FIELD);
    CHECK_EQ(LOADS(MOV64_K(1, 1), I(ISA_JMP | ISA_K | ISA_MOTH_LOOP, 1, 1, 0, 1), NEXT(1), EXIT()), MOTH_E_FIELD);
    CHECK_EQ(LOADS(MOV64_K(1, 1), I(ISA_JMP | ISA_X | ISA_MOTH_LOOP, 1, 0, 0, 1), NEXT(1), EXIT()), MOTH_E_FIELD);
    CHECK_EQ(LOADS(MOV64_K(1, 1), I(ISA_JMP32 | ISA_K | ISA_MOTH_LOOP, 1, 0, 0, 1), NEXT(1), EXIT()),
             MOTH_E_OPCODE);
    CHECK_EQ(LOADS(MOV64_K(1, 1), LOOP(1, 1, 0), I(ISA_JMP | ISA_K | ISA_MOTH_NEXT, 1, 0, 1, 0), EXIT()),
             MOTH_E_FIELD);
    CHECK_EQ(LOADS(MOV64_K(1, 1), LOOP(1, 1, 0), I(ISA_JMP | ISA_K | ISA_MOTH_NEXT, 1, 0, 0, 1), EXIT()),
             MOTH_E_FIELD);
    CHECK_EQ(LOADS(MOV64_K(1, 1), LOOP(1, 1, 0), I(ISA_JMP32 | ISA_K | ISA_MOTH_NEXT, 1, 0, 0, 0), EXIT()),
             MOTH_E_OPCODE);
    CHECK_EQ(LOADS(MOV64_K(1, 1), LOOP(1, 1, 0), NEXT(2), EXIT()), MOTH_E_FIELD);  /* its LOOP's dst */
    /* its offset lands on its NEXT, in its function; loops nest */
    CHECK_EQ(LOADS(MOV64_K(1, 1), LOOP(1, 1, 1), NEXT(1), MOV64_K(0, 0), EXIT()), MOTH_E_JUMP);
    CHECK_EQ(LOADS(MOV64_K(1, 1), LOOP(1, 1, 5), NEXT(1), EXIT()), MOTH_E_JUMP);
    CHECK_EQ(LOADS(MOV64_K(0, 0), NEXT(1), EXIT()), MOTH_E_JUMP);
    CHECK_EQ(LOADS(MOV64_K(1, 1), LOOP(1, 1, 1), LD64(0, 1), NEXT(1), EXIT()), MOTH_E_JUMP);
    CHECK_EQ(LOADS(MOV64_K(1, 1), MOV64_K(2, 1), LOOP(1, 1, 2), LOOP(2, 1, 2), NEXT(1), NEXT(2), EXIT()),
             MOTH_E_JUMP);
    CHECK_EQ(LOADS(MOV64_K(1, 1), LOOP(1, 1, 3), LCALL(1), EXIT(), MOV64_K(0, 0), NEXT(1), EXIT()), MOTH_E_JUMP);
    CHECK_EQ(LOADS(MOV64_K(1, 1), LOOP(1, 1, 0), NEXT(1)), MOTH_E_END);
    /* a jump enters a loop only at its LOOP, and goes back no more inside one than outside */
    CHECK_EQ(LOADS(MOV64_K(1, 1), JA(1), LOOP(1, 1, 1), MOV64_K(0, 0), NEXT(1), EXIT()), MOTH_E_JUMP);
    CHECK_EQ(LOADS(MOV64_K(1, 1), LOOP(1, 1, 1), JA(2), NEXT(1), LOOP(1, 1, 1), MOV64_K(0, 0), NEXT(1), EXIT()),
             MOTH_E_JUMP);
    CHECK_EQ(LOADS(MOV64_K(1, 1), LOOP(1, 1, 2), MOV64_K(0, 0), JA(-2), NEXT(1), EXIT()), MOTH_E_BACKWARD);

    /* a loop holds an entry as a call does: MOTH_MAX_CALLS open at once, and not one more */
    for (n = MOTH_MAX_CALLS; n <= MOTH_MAX_CALLS + 1; n++) {
        k = nest(code, n, ALU64_K(ISA_ADD, 9, 1));
        if (n == MOTH_MAX_CALLS) {
            CHECK_EQ(moth_load(&p, code, k, &env, &A, &e), MOTH_OK);
            memset(&x, 0, sizeof(x));
            x.prog = &p;
            CHECK_EQ(moth_run(&x, &r0), 0);
            CHECK_EQ(r0, 1);
            CHECK(x.steps <= p.cost);
            moth_unload(&p, &A);
        } else {
            CHECK_EQ(moth_load(&p, code, k, &env, &A, &e), MOTH_E_CALLS);
        }
    }
    /* calls inside loops, and a loop in the function they call, together */
    k = nest(code, MOTH_MAX_CALLS - 1, LCALL(MOTH_MAX_CALLS - 1 + 2));
    code[k] = MOV64_K(0, 0);
    code[k + 1] = EXIT();
    CHECK_EQ(moth_load(&p, code, k + 2, &env, &A, &e), MOTH_OK);
    moth_unload(&p, &A);
    code[k] = MOV64_K(1, 1);
    code[k + 1] = LOOP(1, 1, 1);
    code[k + 2] = ALU64_K(ISA_ADD, 0, 1);
    code[k + 3] = NEXT(1);
    code[k + 4] = EXIT();
    CHECK_EQ(moth_load(&p, code, k + 5, &env, &A, &e), MOTH_E_CALLS);
}


/* Everything a load writes into its copy, taken back: the program loads
   again, here against an env whose helpers are in another order, which the
   copy itself, a CALL's imm an index, would not. */
static void test_reads_back(void)
{
    static const moth_helper other[] = {
        { 9, 1, h_fail, "nine" }, { 2, 1, h_fail, "fail" }, { 1, 5, h_add3, "add3" },
    };
    static const moth_insn c[] = {
        LDX(ISA_DW, 6, 1, 0),                       /* proved: the context */
        STX(ISA_DW, 10, 6, -8),                     /* the stack */
        LDMAP(7, 0, 8),
        ATOM(ISA_DW, 7, 6, 0, ISA_ADD),           /* a map, by an atomic */
        LDXSX(ISA_W, 8, 10, -8),                    /* its sign extended */
        LD64(9, 0x9500000085ull),
        MOV64_K(3, 3),
        LOOP(3, 4, 5),
        MOV64_K(1, 1), MOV64_K(2, 2), MOV64_K(4, 0),
        CALL(1),
        LCALL(2),
        NEXT(3),
        EXIT(),
        MOV64_K(0, 0),
        EXIT(),
    };
    uint32_t n = sizeof(c) / sizeof(c[0]), i;
    moth_env env2 = env;
    moth_insn back[sizeof(c) / sizeof(c[0])];
    moth_prog p, q;
    moth_error e;

    if (moth_load(&p, c, n, &env, &A, &e) != MOTH_OK) {
        printf("%s:%d: load refused at %u: %s\n", __FILE__, __LINE__, e.pc, e.what);
        fails++;
        return;
    }
    reads_back(&p, c, __LINE__);
    for (i = 0; i < n; i++)
        back[i] = moth_prog_insn(&p, i);
    env2.helpers = other;
    env2.nhelpers = 3;
    CHECK_EQ(moth_load(&q, back, n, &env2, &A, &e), MOTH_OK);
    CHECK_EQ(q.cost, p.cost);
    CHECK_EQ(q.insns[13].imm, 2);
    CHECK_EQ(p.insns[13].imm, 0);
    reads_back(&q, c, __LINE__);
    moth_unload(&q, &A);
    moth_unload(&p, &A);
}

/* A map over the embedder's memory: what is in it stays, another map over it
   sees what this one's programs write, and it is not freed. */
static void test_map_over(void)
{
    static _Alignas(64) uint8_t mem[256 + 64];
    moth_map a, b;
    uint32_t lane;

    CHECK_EQ(moth_map_bytes(MOTH_MAP_PERCPU_ARRAY, 8, 3, 4), 256);
    CHECK_EQ(moth_map_bytes(MOTH_MAP_ARRAY, 72, 1, 4), 128);        /* one copy, whatever the lanes */
    CHECK_EQ(moth_map_bytes(MOTH_MAP_ARRAY, 0, 1, 1), 0);
    CHECK_EQ(moth_map_bytes(MOTH_MAP_ARRAY, 8, 0, 1), 0);
    CHECK_EQ(moth_map_bytes(MOTH_MAP_PERCPU_ARRAY, 8, 1, 0), 0);
    CHECK_EQ(moth_map_bytes((moth_map_type)3, 8, 1, 1), 0);
    CHECK_EQ(moth_map_bytes(MOTH_MAP_PERCPU_ARRAY, 1u << 30, 1, 2), 0);
    CHECK_EQ(moth_map_bytes(MOTH_MAP_PERCPU_ARRAY, UINT32_MAX, UINT32_MAX, UINT32_MAX), 0);

    memset(mem, 7, sizeof(mem));
    CHECK_EQ(moth_map_over(&a, MOTH_MAP_PERCPU_ARRAY, 8, 3, 4, mem + 8), -1);  /* not on a line */
    CHECK_EQ(moth_map_over(&a, MOTH_MAP_PERCPU_ARRAY, 8, 3, 4, 0), -1);
    CHECK_EQ(moth_map_over(&a, MOTH_MAP_PERCPU_ARRAY, 8, 3, 4, mem), 0);
    CHECK_EQ(moth_map_over(&b, MOTH_MAP_PERCPU_ARRAY, 8, 3, 4, mem), 0);
    for (lane = 0; lane < 4; lane++) {
        CHECK_EQ(*(uint64_t *)moth_map_value(&a, lane, 2), 0x0707070707070707ull);
        *(uint64_t *)moth_map_value(&a, lane, 2) = lane + 1;
        CHECK_EQ(*(uint64_t *)moth_map_value(&b, lane, 2), lane + 1);
    }
    CHECK_EQ(mem[256], 7);
    moth_map_fini(&a, &A);
    moth_map_fini(&b, &A);
    CHECK_EQ(mem[0], 7);
}

/* What a run took, counted as the load counts cost. */
static void test_steps(void)
{
    moth_exec x;
    uint64_t r0;

    /* the jump taken: MOV, JEQ, CALL and add3's 5, EXIT */
    CHECK_EQ(run_(PROG(MOV64_K(0, 0), JMP_K(ISA_JEQ, 0, 0, 2), MOV64_K(2, 0), MOV64_K(3, 0),
                       CALL(1), EXIT()), 0, &r0, &x, __LINE__), 0);
    CHECK_EQ(x.steps, 9);
    /* not taken: the longest path, all of the cost */
    CHECK_EQ(run_(PROG(MOV64_K(0, 1), JMP_K(ISA_JEQ, 0, 0, 2), MOV64_K(2, 0), MOV64_K(3, 0),
                       CALL(1), EXIT()), 0, &r0, &x, __LINE__), 0);
    CHECK_EQ(x.steps, 11);
    /* a wide immediate is one step, as it is one in the cost */
    CHECK_EQ(run_(PROG(LD64(0, 0x123456789ull), EXIT()), 0, &r0, &x, __LINE__), 0);
    CHECK_EQ(x.steps, 2);
    /* a fault counts what ran, the faulting instruction with it */
    CHECK_EQ(run_(PROG(MOV64_K(0, 0), CALL(2), EXIT()), 0, &r0, &x, __LINE__), -MOTH_FAULT_HELPER);
    CHECK_EQ(x.steps, 3);
    CHECK_EQ(run_(PROG(MOV64_K(2, 0), LDX(ISA_DW, 0, 2, 0), EXIT()), 0, &r0, &x, __LINE__),
             -MOTH_FAULT_ADDR);
    CHECK_EQ(x.steps, 2);
    /* a CPU past the per-CPU map's copies: nothing ran */
    CHECK_EQ(run_(PROG(MOV64_K(0, 0), EXIT()), 9, &r0, &x, __LINE__), -MOTH_FAULT_LANE);
    CHECK_EQ(x.steps, 0);
}

int main(void)
{
    if (moth_map_init(&arr, MOTH_MAP_ARRAY, 8, 4, 0, &A) != 0 ||
        moth_map_init(&pcpu, MOTH_MAP_PERCPU_ARRAY, 8, 1, 4, &A) != 0) {
        printf("map init failed\n");
        return 1;
    }
    test_alu64();
    test_alu32();
    test_jmp();
    test_mem();
    test_no_stack();
    test_registers();
    test_unaligned();
    test_maps();
    test_map_lines();
    test_atomic();
    test_call();
    test_refusals();
    test_cost();
    test_steps();
    test_prove();
    test_no_ctx();
    test_no_cap();
    test_insns_limit();
    test_local_calls();
    test_loops();
    test_reads_back();
    test_map_over();
    moth_map_fini(&arr, &A);
    moth_map_fini(&pcpu, &A);
    printf("%d checks, %d failed\n", checks, fails);
    return fails != 0;
}
