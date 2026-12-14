/* Windows host test: the library, built freestanding for the MSVC ABI, and
   run as a Windows embedder runs it. It runs the paths such an embedder
   depends on and nothing else: test/test.c covers the ISA and test/lang.c
   the language. Given the path of the DLL embed.c makes, it loads that DLL
   and calls its export, which runs with no C runtime under it.

   Built by build.ps1 on Windows and by make win-test on Linux, after both
   audit the objects for a symbol beyond memset and memcpy. Written in
   C89-compatible C so that MSVC compiles it as either C or C++, since an
   embedder may call moth from either. */
#include "moth.h"
#include "moth_lang.h"
#include "../../src/isa.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#endif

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


/* ---- the language: a chunk of text compiled where the host runs ---------- */

/* What the chunk's function reads: the trace event above, as fields. */
static const moth_field event_fields[] = {
    { "api", 0, 0, MOTH_T_U32 },
    { "length", 4, 0, MOTH_T_U32 },
    { "buffer", 8, 0, MOTH_T_U64 }
};
static const moth_ctx_type event_type = { event_fields, 3, (uint32_t)sizeof(struct event) };

/* host.on(fn(e) { ... }): keeps the function to run on each event, and no
   block: a function that captured is refused. */
static uint64_t kept;

static uint64_t h_on(moth_exec *x, uint64_t prog, uint64_t cap, uint64_t a3,
                     uint64_t a4, uint64_t a5)
{
    (void)a3; (void)a4; (void)a5;
    if (cap != 0) {
        x->fault = MOTH_FAULT_HELPER;
        return 0;
    }
    kept = prog;
    return 1;
}

static const moth_libfn lang_fns[] = {
    { "host.on", 10, 1, 0, { MOTH_T_FN }, MOTH_T_HANDLE, MOTH_AT_TOP, &event_type, 0 }
};
static const moth_helper lang_helpers[] = { { 10, 1, h_on, "host.on" } };
static const moth_provider provider = { lang_fns, 1, lang_helpers, 1, 0, 0 };

/* The value of element `elem` of the state's name `name`, summed over the
   lanes for a percpu one; 0xbad when it has no such name. */
static uint64_t state_value(const moth_state *s, const char *name, uint32_t elem)
{
    moth_name n;
    uint64_t v;
    uint32_t i;

    for (i = 0; moth_state_name(s, i, &n) == 0; i++)
        if (n.len == strlen(name) && memcmp(n.name, name, n.len) == 0)
            return moth_state_elem(s, i, elem, &v) == 0 ? v : 0xbad;
    return 0xbad;
}

static const char chunk_text[] =
    "global calls: u64\n"
    "global big: u64\n"
    "percpu bytes: u64[4]\n"
    "host.on(fn(e) {\n"
    "    calls += 1\n"
    "    bytes[e.api & 3] += e.length\n"
    "    if e.length > 64 { big += 10 / (e.api - 2) }\n"
    "})\n"
    "let s = 0\n"
    "for i in 0..10 max 10 { s += i }\n"
    "return s\n";

static const char refused_text[] = "host.on(fn(e) { calls = e.nope })";

static void test_lang(void)
{
    moth_state *s;
    moth_chunk *c;
    moth_lang_error e;
    moth_exec x;
    struct event ev;
    uint64_t r = 0;
    uint32_t line = 0, col = 0;
    int rc;

    if (moth_state_new(&s, &provider, 8, 8, 2, 0, &alloc) != 0) {
        check(0, "lang: a state");
        return;
    }
    rc = moth_compile(&c, s, 0, chunk_text, sizeof(chunk_text) - 1, 0, &alloc, &e);
    check(rc == 0, "lang: compiles a chunk");
    if (rc != 0) {
        printf("  %u:%u %s\n", e.line, e.col, e.what);
        moth_state_free(s, &alloc);
        return;
    }
    memset(&x, 0, sizeof(x));
    check(moth_chunk_run(c, &x, 0, &r) == 0 && r == 45, "lang: its top level answers 45");
    check(kept == 1 && moth_chunk_nprogs(c) == 2, "lang: host.on took its function");

    /* The function, run as a hook runs it: on an event, on a lane. */
    ev.api = 7;
    ev.length = 100;
    ev.buffer = 0;
    memset(&x, 0, sizeof(x));
    x.prog = moth_chunk_prog(c, 1);
    x.ctx = &ev;
    x.cpu = 0;
    check(moth_run(&x, &r) == 0, "lang: runs its function on an event");
    ev.api = 6;
    ev.length = 10;
    memset(&x, 0, sizeof(x));
    x.prog = moth_chunk_prog(c, 1);
    x.ctx = &ev;
    x.cpu = 1;
    check(moth_run(&x, &r) == 0 && x.steps <= x.prog->cost,
          "lang: and again on another lane, within its cost");
    check(state_value(s, "calls", 0) == 2, "lang: a global counts both runs");
    check(state_value(s, "big", 0) == 2, "lang: a global adds what one run computed");
    check(state_value(s, "bytes", 3) == 100 && state_value(s, "bytes", 2) == 10,
          "lang: a percpu array adds on each lane");

    /* A fault the language names, and where in the text it was. */
    ev.api = 2;
    ev.length = 100;
    memset(&x, 0, sizeof(x));
    x.prog = moth_chunk_prog(c, 1);
    x.ctx = &ev;
    check(moth_run(&x, &r) != 0 && moth_lang_fault_of(&x) == MOTH_LANG_DIV0,
          "lang: a division by 0 ends the run");
    check(moth_chunk_where(c, &x, &line, &col) == 1 && line == 7,
          "lang: at the line of the division");
    moth_chunk_free(c, &alloc);

    /* A chunk refused, at the place of what is wrong. */
    rc = moth_compile(&c, s, 0, refused_text, sizeof(refused_text) - 1, 0, &alloc, &e);
    check(rc != 0 && e.line == 1 && e.col == 26 && strstr(e.what, "no such field") != 0,
          "lang: refuses a field the event has not, at its dot");
    moth_state_free(s, &alloc);
}

/* Loads the DLL at `path` and calls its moth_embed_selftest: 0 when it ran. */
static int run_embed(const char *path)
{
#ifdef _WIN32
    HMODULE m = LoadLibraryA(path);
    FARPROC f;
    int (*selftest)(void);

    if (m == 0) {
        printf("LoadLibrary %s failed (%lu)\n", path, (unsigned long)GetLastError());
        return -1;
    }
    f = GetProcAddress(m, "moth_embed_selftest");
    if (f == 0) {
        printf("%s exports no moth_embed_selftest\n", path);
        return -1;
    }
    memcpy(&selftest, &f, sizeof(selftest));
    return selftest();
#else
    printf("%s: a DLL is loaded only on Windows\n", path);
    return -1;
#endif
}

int main(int argc, char **argv)
{
    moth_map counters;
    moth_map *maps[1];
    moth_env env;
    moth_prog prog;
    moth_exec x;
    struct event ev;
    uint64_t r;
    int rc;

    printf("moth on Windows: the library against the embedder's memset and memcpy\n\n");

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

    test_lang();

    if (argc > 1) {
        rc = run_embed(argv[1]);
        check(rc == 0, "a DLL with no C runtime: compiles and runs a chunk");
        if (rc != 0)
            printf("  moth_embed_selftest answered %d\n", rc);
    }

    /* What the loads asked the embedder for, which a host with an arena and
       no heap sizes that arena from. */
    printf("\nasked the embedder for %llu bytes across every load\n",
           (unsigned long long)alloc_asked);
    printf("%s\n", failures ? "FAILED" : "all ok");
    return failures ? 1 : 0;
}
