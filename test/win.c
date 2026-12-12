/* Windows host test: the VM and its load, built for the MSVC ABI and linked
   against an embedder's own memset and memcpy, as a freestanding embedder
   does. It runs the paths a Windows embedder depends on and nothing else:
   test.c covers the ISA.

   Built by build-win.ps1, which also audits the objects for a symbol beyond
   memset and memcpy. Written in C89-compatible C so that MSVC compiles it as
   either C or C++, since an embedder may call moth from either. */
#include "moth.h"
#include "../src/isa.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- the instructions, written without a compound literal so that MSVC
   accepts this file as C++ too -------------------------------------------- */

static moth_insn I(unsigned op, unsigned d, unsigned s, int o, int k)
{
    moth_insn in;
    in.op = (uint8_t)op;
    in.regs = (uint8_t)((s << 4) | d);
    in.off = (int16_t)o;
    in.imm = (int32_t)k;
    return in;
}

#define MOV64_K(d, k)       I(ISA_ALU64 | ISA_K | ISA_MOV, d, 0, 0, k)
#define ALU64_K(c, d, k)    I(ISA_ALU64 | ISA_K | (c), d, 0, 0, k)
#define ALU64_X(c, d, s)    I(ISA_ALU64 | ISA_X | (c), d, s, 0, 0)
#define JMP_K(c, d, k, o)   I(ISA_JMP | ISA_K | (c), d, 0, o, k)
#define CALL(id)            I(ISA_JMP | ISA_CALL, 0, 0, 0, id)
#define EXIT()              I(ISA_JMP | ISA_EXIT, 0, 0, 0, 0)
#define LDX(sz, d, s, o)    I(ISA_LDX | ISA_MEM | (sz), d, s, o, 0)
#define STX(sz, d, s, o)    I(ISA_STX | ISA_MEM | (sz), d, s, o, 0)
#define ATOM(sz, d, s, o, a) I(ISA_STX | ISA_ATOMIC | (sz), d, s, o, a)
#define LDMAP(d, idx, o) \
    I(ISA_LD_IMM64, d, ISA_PSEUDO_MAP_VALUE, 0, idx), I(0, 0, 0, 0, o)

/* ---- the embedder's world ------------------------------------------------ */

/* What a callback reads: a trace event's own, as a host that hooks an API
   would lay it out. moth reads it where it lies. */
struct event {
    uint32_t api;
    uint32_t length;
    uint64_t buffer;
};

/* A helper that cannot fail: doubles its argument, to show a call's cost. */
static uint64_t h_twice(moth_exec *x, uint64_t a1, uint64_t a2, uint64_t a3,
                        uint64_t a4, uint64_t a5)
{
    (void)x; (void)a2; (void)a3; (void)a4; (void)a5;
    return a1 * 2;
}

/* A helper that can fail: reports through the register after its argument,
   as a read of another process's memory would. */
static uint64_t h_read(moth_exec *x, uint64_t addr, uint64_t err, uint64_t a3,
                       uint64_t a4, uint64_t a5)
{
    (void)x; (void)a3; (void)a4; (void)a5;
    if (addr == 0) {
        *(uint64_t *)(uintptr_t)err = 5;        /* the call's else runs */
        return 0;
    }
    return 0x4d5a;                              /* "MZ" */
}

/* One that ends the run, to show a fault an embedder must see. */
static uint64_t h_fail(moth_exec *x, uint64_t a1, uint64_t a2, uint64_t a3,
                       uint64_t a4, uint64_t a5)
{
    (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    x->fault = MOTH_FAULT_HELPER;
    return 0;
}

static const moth_helper helpers[] = {
    { 1, 4, h_twice, "twice" },
    { 2, 8, h_read,  "read" },
    { 3, 1, h_fail,  "fail" }
};

/* ---- the embedder's allocator -------------------------------------------- */

static size_t alloc_asked;

static void *w_alloc(void *ud, size_t n)
{
    (void)ud;
    alloc_asked += n;
    return malloc(n);
}

static void w_free(void *ud, void *p)
{
    (void)ud; (void)p;
    free(p);
}

static const moth_alloc alloc = { w_alloc, w_free, 0 };

/* ---- the harness --------------------------------------------------------- */

static int failures;

static void check(int ok, const char *what)
{
    printf("%-46s %s\n", what, ok ? "ok" : "FAILED");
    if (!ok)
        failures++;
}

static moth_load_err load(moth_prog *p, const moth_insn *insns, uint32_t n,
                          const moth_env *env)
{
    moth_error e;
    return moth_load(p, insns, n, env, &alloc, &e);
}

int main(void)
{
    moth_map counters;
    moth_map *maps[1];
    moth_env env;
    moth_prog prog;
    moth_exec x;
    struct event ev;
    uint64_t r;
    int rc;

    printf("moth on Windows: vm, load and map against the embedder's memset and memcpy\n\n");

    if (moth_map_init(&counters, MOTH_MAP_ARRAY, 8, 4, 1, &alloc) != 0) {
        printf("map_init FAILED\n");
        return 1;
    }
    maps[0] = &counters;

    memset(&env, 0, sizeof(env));
    env.helpers = helpers;
    env.nhelpers = 3;
    env.maps = maps;
    env.nmaps = 1;
    env.ctx_size = (uint32_t)sizeof(struct event);

    ev.api = 7;
    ev.length = 100;
    ev.buffer = 0x1000;

    /* 1. Arithmetic and EXIT: the dispatch itself, which on this toolchain is
          a computed goto MSVC cannot compile and clang can. */
    {
        moth_insn code[] = { MOV64_K(0, 40), ALU64_K(ISA_ADD, 0, 2), EXIT() };
        rc = load(&prog, code, 3, &env);
        check(rc == MOTH_OK, "arithmetic: loads");
        memset(&x, 0, sizeof(x));
        x.prog = &prog;
        check(moth_run(&x, &r) == 0 && r == 42, "arithmetic: 40 + 2 is 42");
        check(prog.cost >= 3 && x.steps <= prog.cost, "arithmetic: steps within the cost");
        moth_unload(&prog, &alloc);
    }

    /* 2. A read of the context at a constant offset, which the load proves. */
    {
        moth_insn code[] = {
            LDX(ISA_W, 0, 1, 4),                      /* r0 = ev.length */
            ALU64_K(ISA_ADD, 0, 1),
            EXIT()
        };
        rc = load(&prog, code, 3, &env);
        check(rc == MOTH_OK, "context: loads");
        memset(&x, 0, sizeof(x));
        x.prog = &prog;
        x.ctx = &ev;
        check(moth_run(&x, &r) == 0 && r == 101, "context: reads ev.length where it lies");
        check(prog.needs_ctx != 0, "context: the load proved a read of it");
        memset(&x, 0, sizeof(x));
        x.prog = &prog;                               /* and none given */
        check(moth_run(&x, &r) != 0 && x.fault == MOTH_FAULT_ADDR,
              "context: a run with none ends before it starts");
        moth_unload(&prog, &alloc);
    }

    /* 3. A helper, at the cost the env declared. */
    {
        moth_insn code[] = { MOV64_K(1, 21), CALL(1), EXIT() };
        rc = load(&prog, code, 3, &env);
        check(rc == MOTH_OK, "helper: loads");
        memset(&x, 0, sizeof(x));
        x.prog = &prog;
        check(moth_run(&x, &r) == 0 && r == 42, "helper: twice(21) is 42");
        check(prog.cost >= 4, "helper: counted at its declared cost");
        moth_unload(&prog, &alloc);
    }

    /* 4. A helper that reports failure through the stack, as `else` compiles. */
    {
        moth_insn code[] = {
            MOV64_K(1, 0),                            /* addr 0: it fails */
            I(ISA_ALU64 | ISA_X | ISA_MOV, 2, 10, 0, 0),
            ALU64_K(ISA_ADD, 2, -8),                  /* r2 = r10 - 8, for err */
            I(ISA_ST | ISA_MEM | ISA_DW, 2, 0, 0, 0), /* zero it */
            CALL(2),
            LDX(ISA_DW, 0, 2, 0),                     /* r0 = err */
            EXIT()
        };
        rc = load(&prog, code, 7, &env);
        check(rc == MOTH_OK, "fallible helper: loads");
        memset(&x, 0, sizeof(x));
        x.prog = &prog;
        check(moth_run(&x, &r) == 0 && r == 5, "fallible helper: reports its error");
        moth_unload(&prog, &alloc);
    }

    /* 5. A helper that ends the run: the embedder sees the fault and the pc. */
    {
        moth_insn code[] = { CALL(3), MOV64_K(0, 1), EXIT() };
        rc = load(&prog, code, 3, &env);
        check(rc == MOTH_OK, "helper fault: loads");
        memset(&x, 0, sizeof(x));
        x.prog = &prog;
        check(moth_run(&x, &r) != 0 && x.fault == MOTH_FAULT_HELPER,
              "helper fault: ends the run");
        check(x.fault_pc == 0, "helper fault: at the helper's pc");
        moth_unload(&prog, &alloc);
    }

    /* 6. An atomic into a shared map: the path that is __atomic_fetch_add on
          clang and must be an interlocked add on any Windows build. */
    {
        moth_insn code[] = {
            LDMAP(1, 0, 0),                           /* r1 = &counters[0] */
            MOV64_K(2, 5),
            ATOM(ISA_DW, 1, 2, 0, ISA_ADD),           /* *r1 += 5, atomically */
            MOV64_K(0, 0),
            EXIT()
        };
        uint64_t *slot;
        rc = load(&prog, code, 6, &env);
        check(rc == MOTH_OK, "atomic: loads");
        memset(&x, 0, sizeof(x));
        x.prog = &prog;
        check(moth_run(&x, &r) == 0, "atomic: runs");
        memset(&x, 0, sizeof(x));
        x.prog = &prog;
        check(moth_run(&x, &r) == 0, "atomic: runs again");
        slot = (uint64_t *)moth_map_value(&counters, 0, 0);
        check(slot != 0 && *slot == 10, "atomic: two runs added 5 each");
        moth_unload(&prog, &alloc);
    }

    /* 7. A store the load could not prove, to an address no region holds. */
    {
        moth_insn code[] = {
            MOV64_K(1, 0x1234),
            MOV64_K(2, 1),
            STX(ISA_DW, 1, 2, 0),
            MOV64_K(0, 0),
            EXIT()
        };
        rc = load(&prog, code, 5, &env);
        check(rc == MOTH_OK, "bad store: loads");
        memset(&x, 0, sizeof(x));
        x.prog = &prog;
        check(moth_run(&x, &r) != 0 && x.fault == MOTH_FAULT_ADDR,
              "bad store: faults instead of writing");
        check(x.fault_addr == 0x1234, "bad store: names the address");
        moth_unload(&prog, &alloc);
    }

    /* 8. What the load refuses, which is what bounds a run. */
    {
        moth_insn back[] = { MOV64_K(0, 0), JMP_K(ISA_JEQ, 0, 0, -2), EXIT() };
        moth_insn noend[] = { MOV64_K(0, 0) };
        moth_insn nohelp[] = { CALL(99), EXIT() };
        check(load(&prog, back, 3, &env) == MOTH_E_BACKWARD,
              "refuses: a jump that goes backward");
        check(load(&prog, noend, 1, &env) == MOTH_E_END,
              "refuses: a last instruction that is not EXIT");
        check(load(&prog, nohelp, 2, &env) == MOTH_E_HELPER,
              "refuses: a call to no helper in the env");
    }

    /* 9. A cost the env will not allow. */
    {
        moth_insn code[] = { MOV64_K(0, 0), EXIT() };
        moth_env tight = env;
        tight.max_cost = 1;
        check(load(&prog, code, 2, &tight) == MOTH_E_COST,
              "refuses: a longest run past the env's max_cost");
    }

    moth_map_fini(&counters, &alloc);

    /* What the loads asked the embedder for, which a host with an arena and
       no heap sizes that arena from. */
    printf("\nasked the embedder for %llu bytes across every load\n",
           (unsigned long long)alloc_asked);
    printf("%s\n", failures ? "FAILED" : "all ok");
    return failures ? 1 : 0;
}
