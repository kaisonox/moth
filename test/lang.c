/* The language's host tests: what compiles to what, what it refuses and where,
   and the functions a host keeps run against a record the way a host would. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "moth_lang.h"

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

#define NCPU 4

/* ---- a host ---------------------------------------------------------------- */

/* The record a function the host keeps is run with. */
typedef struct trec {
    uint64_t x;
    uint64_t v[6];
    int64_t s;
} trec;

typedef struct tuser {
    uint64_t kept[8][2];    /* tag, program */
    uint32_t nkept;
    uint64_t put[8];
    uint32_t nput;
} tuser;

/* host.later(tag, fn(e) { … }): keeps the program to run with a record. */
static uint64_t t_later(moth_exec *x, uint64_t tag, uint64_t prog, uint64_t a3, uint64_t a4, uint64_t a5)
{
    tuser *u = x->user;

    if (u->nkept == 8) {
        x->fault = MOTH_FAULT_HELPER;
        return 0;
    }
    u->kept[u->nkept][0] = tag;
    u->kept[u->nkept][1] = prog;
    return ++u->nkept;
}

/* host.idle(fn() { … }): keeps a program that takes nothing. */
static uint64_t t_idle(moth_exec *x, uint64_t prog, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5)
{
    return t_later(x, 0, prog, 0, 0, 0);
}

static uint64_t t_put(moth_exec *x, uint64_t v, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5)
{
    tuser *u = x->user;

    if (u != 0 && u->nput < 8)
        u->put[u->nput++] = v;
    return 0;
}

static uint64_t t_add3(moth_exec *x, uint64_t a, uint64_t b, uint64_t c, uint64_t a4, uint64_t a5)
{
    return a + b + c;
}

static const moth_field rec_fields[] = {
    { "x", 0, 0, MOTH_T_U64 },
    { "v", 8, 6, MOTH_T_U64 },
    { "s", 56, 0, MOTH_T_S64 },
};
static const moth_ctx_type rec = { rec_fields, 3, sizeof(trec) };

static const moth_libfn fns[] = {
    { "host.later", 100, 2, 0, { MOTH_T_U64, MOTH_T_FN }, MOTH_T_HANDLE, MOTH_AT_TOP, &rec },
    { "host.idle", 101, 1, 0, { MOTH_T_FN }, MOTH_T_HANDLE, MOTH_AT_TOP, 0 },
    { "host.put", 102, 1, 0, { MOTH_T_U64 }, MOTH_T_VOID, MOTH_AT_TOP | MOTH_AT_FN, 0 },
    { "host.add3", 103, 3, 0, { MOTH_T_U64, MOTH_T_U64, MOTH_T_U64 }, MOTH_T_U64,
      MOTH_AT_TOP | MOTH_AT_FN, 0 },
};
static const moth_helper helpers[] = {
    { 100, 10, t_later, "host.later" },
    { 101, 10, t_idle, "host.idle" },
    { 102, 5, t_put, "host.put" },
    { 103, 1, t_add3, "host.add3" },
};
static const moth_const consts[] = { { "K", 56 }, { "BIG", -5000000000LL } };
static const moth_provider pv = { fns, 4, helpers, 4, consts, 2 };
static const moth_lang_limits lim = { 0, NCPU, 0 };

/* ---- harness -------------------------------------------------------------- */

static moth_chunk *compile(const char *src, moth_lang_error *e)
{
    moth_chunk *c;

    if (moth_compile(&c, src, strlen(src), &pv, &lim, &A, e) != 0)
        return 0;
    return c;
}

/* Compiles and runs the top level; the answer, or fails the check. */
static uint64_t eval_at(const char *src, int line, int *rc)
{
    moth_lang_error e;
    moth_chunk *c = compile(src, &e);
    moth_exec x;
    uint64_t r = 0xdeadbeef;
    tuser u = { 0 };

    checks++;
    if (c == 0) {
        fails++;
        printf("%s:%d: compile: %u:%u %s %.*s\n", __FILE__, line, e.line, e.col, e.what,
               (int)e.namelen, e.name ? e.name : "");
        return r;
    }
    *rc = moth_chunk_run(c, &x, &u, &r);
    moth_chunk_free(c, &A);
    return r;
}

#define EVAL(src, want) do {                                            \
        int rc_ = 0;                                                    \
        uint64_t got_ = eval_at((src), __LINE__, &rc_);                 \
        CHECK_EQ(rc_, 0);                                               \
        CHECK_EQ(got_, (want));                                         \
    } while (0)

/* The compile fails at line:col, with `what` in its message. */
static void refuse_at(const char *src, uint32_t line, uint32_t col, const char *what, int at)
{
    moth_lang_error e;
    moth_chunk *c = compile(src, &e);

    checks++;
    if (c != 0) {
        fails++;
        printf("%s:%d: compiled, but should not have\n", __FILE__, at);
        moth_chunk_free(c, &A);
        return;
    }
    if (e.what == 0 || strstr(e.what, what) == 0 || (line && (e.line != line || e.col != col))) {
        fails++;
        printf("%s:%d: refused at %u:%u \"%s\", not %u:%u \"%s\"\n", __FILE__, at, e.line, e.col,
               e.what ? e.what : "(none)", line, col, what);
    }
}

#define REFUSE(src, line, col, what) refuse_at((src), (line), (col), (what), __LINE__)

static int run_fn(const moth_chunk *c, uint32_t idx, const trec *ctx, uint32_t cpu, uint64_t *r)
{
    moth_exec x;

    memset(&x, 0, sizeof(x));
    x.prog = moth_chunk_prog(c, idx);
    x.ctx = ctx;
    x.cpu = cpu;
    return moth_run(&x, r);
}

static uint64_t value_of(const moth_chunk *c, const char *want)
{
    const char *name;
    uint32_t i, len;
    int percpu;
    moth_type t;
    uint64_t v;

    for (i = 0; moth_chunk_name(c, i, &name, &len, &percpu, &t, &v) == 0; i++)
        if (len == strlen(want) && memcmp(name, want, len) == 0)
            return v;
    return 0xbad;
}

/* ---- tests ---------------------------------------------------------------- */

static void test_expressions(void)
{
    EVAL("return 6 * 7", 42);
    EVAL("6 * 7", 42);
    EVAL("\n  // a comment\n 6 * /* inline */ 7 \n", 42);
    EVAL("let x = 5\nif x > 3 { return 1 } else { return 2 }", 1);
    EVAL("let x = 2\nif x > 3 {\n return 1\n}\nelse if x == 2 {\n return 7\n}\nreturn 2", 7);
    EVAL("let x = 5; let y = x * 3 - 1; return y", 14);
    EVAL("0x10 + 'a'", 0x71);
    EVAL("~0", (uint64_t)-1);
    EVAL("let x = 9; return -x", (uint64_t)-9);
    EVAL("let x = 9; return ~x", (uint64_t)~9ull);
    EVAL("BIG", (uint64_t)-5000000000LL);
    EVAL("let x = 0; return x - BIG", 5000000000ull);
    EVAL("let x = 0; return x < 0x100000000", 1);
    EVAL("let x = 0x100000001; return x > 0x100000000", 1);
    EVAL("let x = 7; return 3 < x", 1);
    EVAL("let x = 7; return 9 <= x", 0);
}

static void test_arith(void)
{
    EVAL("-7 / 2", (uint64_t)-3);
    EVAL("let a = -7; return a / 2", (uint64_t)-3);
    EVAL("let a = -7; let b = 2; return a % b", (uint64_t)-1);
    EVAL("let a = u64(-7); return a / 2", 0x7ffffffffffffffcull);
    EVAL("let x = -16; return x >> 2", (uint64_t)-4);
    EVAL("let x = -16; return u64(x) >> 60", 15);
    EVAL("let x = 1; let s = 63; return x << s", 1ull << 63);
    EVAL("let x = 0x1ff; return u8(x)", 0xff);
    EVAL("let x = 0x1ffff; return u16(x)", 0xffff);
    EVAL("let y = 0xffffffff; return s32(y)", (uint64_t)-1);
    EVAL("let y = 0x80; return s8(y)", (uint64_t)-128);
    EVAL("let x = 0x1ff; return u32(x - 0x200)", 0xffffffffull);
    EVAL("s32(0xffffffff)", (uint64_t)-1);
    EVAL("u8(0x1ff)", 0xff);
    EVAL("u16(-1)", 0xffff);
    EVAL("let a = 6; let b = 3; return a & b | a ^ b", 7);
}

static void test_conditions(void)
{
    EVAL("let a = 1; let b = 2; return a == 1 && b == 2 || a == 5", 1);
    EVAL("let a = 1; let b = 2; return a == 2 && b == 2 || a == 5", 0);
    EVAL("let a = 1; return !(a == 1)", 0);
    EVAL("let a = 1; return a == 1 || 5 / (a - 1) == 0", 1);    /* short circuit */
    EVAL("let a = -1; return a < 0", 1);
    EVAL("let a = -1; return u64(a) < 0", 0);
    EVAL("let t = true; if t { return 3 }; return 4", 3);
    EVAL("let t = 1 > 2; if !t && true { return 3 }; return 4", 3);
    EVAL("true == false", 0);
}

static void test_calls(void)
{
    EVAL("host.add3(1, 2, 3)", 6);
    EVAL("let a = 1; return host.add3(a, a + 1, host.add3(a, a, a))", 6);
    /* five values live across a call: r0 is among them and is kept on the stack */
    EVAL("let a = 1; let b = 2; let c = 3; let d = 4; let e = 5\n"
         "return a + (b + (c + (d + (e + host.add3(10, 20, 30)))))", 75);
    EVAL("let a = 1; let b = 2; let c = 3; let d = 4; let e = 5; let f = 6\n"
         "return a + (b + (c + (d + (e + (f + host.add3(a, host.add3(b, c, d), e))))))", 36);
}

static void test_division_fault(void)
{
    moth_lang_error e;
    moth_chunk *c = compile("let z = 0\nreturn 5 / z", &e);
    moth_exec x;
    uint64_t r;

    CHECK(c != 0);
    if (c == 0)
        return;
    CHECK(moth_chunk_run(c, &x, 0, &r) < 0);
    CHECK_EQ(moth_lang_fault_of(&x), MOTH_LANG_DIV0);
    moth_chunk_free(c, &A);

    c = compile("let z = 0\nreturn 5 % z", &e);
    CHECK(c != 0 && moth_chunk_run(c, &x, 0, &r) < 0 && moth_lang_fault_of(&x) == MOTH_LANG_DIV0);
    moth_chunk_free(c, &A);
}

static void test_globals(void)
{
    moth_lang_error e;
    moth_chunk *c;
    moth_exec x;
    uint64_t r;

    EVAL("global n: u64\nn += 5\nn += 2\nn -= 1\nreturn n", 6);
    EVAL("global n = 3\nn = n * n\nreturn n", 9);
    EVAL("global a = 1\nglobal b = a + 1\nreturn b", 2);
    /* top level runs once: it may read a global and set it */
    EVAL("global n: u64 = 4\nlet t = n\nn = t * 3\nreturn n", 12);

    c = compile("global n: u64 = 4\nglobal m = 7\nm |= 8\n", &e);
    CHECK(c != 0);
    if (c == 0)
        return;
    CHECK_EQ(moth_chunk_run(c, &x, 0, &r), 0);
    CHECK_EQ(moth_chunk_result(c, 0), MOTH_T_VOID);
    CHECK_EQ(value_of(c, "n"), 4);
    CHECK_EQ(value_of(c, "m"), 15);
    moth_chunk_free(c, &A);
}

static void test_functions(void)
{
    const char *src =
        "global g: u64\n"
        "percpu n: u64\n"
        "percpu s: s64\n"
        "percpu low: u64\n"
        "global h = host.later(K, fn(e) {\n"
        "    if e.v(0) != 3 { return }\n"
        "    n += 1\n"
        "    s += e.v(1)\n"
        "    g += e.v(2)\n"
        "    if e.x == 56 { g ^= 0x100 }\n"
        "})\n"
        "global k = host.later(57, fn(r) {\n"
        "    if r.s < 0 { low += 1 } else { host.put(r.v(0)) }\n"
        "})\n"
        "global q = host.later(1, fn(e) => e.x > 3 && e.s != 0)\n"
        "host.idle(fn() { n -= 0 })\n";
    moth_lang_error e;
    moth_chunk *c = compile(src, &e);
    tuser u = { 0 };
    moth_exec x;
    trec ctx;
    uint64_t r;
    uint32_t cpu;

    CHECK(c != 0);
    if (c == 0) {
        printf("  %u:%u %s %.*s\n", e.line, e.col, e.what, (int)e.namelen, e.name ? e.name : "");
        return;
    }
    CHECK_EQ(moth_chunk_nprogs(c), 5);
    CHECK_EQ(moth_chunk_run(c, &x, &u, &r), 0);
    CHECK_EQ(u.nkept, 4);
    CHECK_EQ(u.kept[0][0], 56);
    CHECK_EQ(u.kept[0][1], 1);
    CHECK_EQ(u.kept[1][0], 57);
    CHECK_EQ(u.kept[1][1], 2);
    CHECK_EQ(u.kept[2][1], 3);
    CHECK_EQ(u.kept[3][1], 4);
    CHECK_EQ(value_of(c, "h"), 1);
    CHECK_EQ(value_of(c, "k"), 2);
    CHECK_EQ(moth_chunk_result(c, 1), MOTH_T_VOID);
    CHECK_EQ(moth_chunk_result(c, 3), MOTH_T_BOOL);

    memset(&ctx, 0, sizeof(ctx));
    ctx.x = 56;
    for (cpu = 0; cpu < NCPU; cpu++) {
        ctx.v[0] = 3;
        ctx.v[1] = 10 + cpu;
        ctx.v[2] = 1;
        CHECK_EQ(run_fn(c, 1, &ctx, cpu, &r), 0);
        ctx.v[0] = 4;               /* its first line returns */
        CHECK_EQ(run_fn(c, 1, &ctx, cpu, &r), 0);
    }
    CHECK_EQ(value_of(c, "n"), NCPU);
    CHECK_EQ(value_of(c, "s"), 10 + 11 + 12 + 13);
    CHECK_EQ(value_of(c, "g"), NCPU);      /* four ^= 0x100 cancel */
    CHECK(run_fn(c, 1, &ctx, NCPU, &r) < 0);   /* no copy for this CPU */

    ctx.s = -2;
    CHECK_EQ(run_fn(c, 2, &ctx, 0, &r), 0);
    CHECK_EQ(value_of(c, "low"), 1);

    /* a function that answers: the host reads r0 */
    CHECK_EQ(run_fn(c, 3, &ctx, 0, &r), 0);
    CHECK_EQ(r, 1);
    ctx.s = 0;
    CHECK_EQ(run_fn(c, 3, &ctx, 0, &r), 0);
    CHECK_EQ(r, 0);
    CHECK_EQ(run_fn(c, 4, 0, 0, &r), 0);
    moth_chunk_free(c, &A);
}

static void test_swap_cas(void)
{
    const char *src =
        "global owner: u64\n"
        "global wins: u64\n"
        "global n: u64\n"
        "global resets: u64\n"
        "host.later(1, fn(e) { if cas(owner, 0, e.x) { wins += 1 } })\n"
        "host.later(2, fn(e) {\n"
        "    n += 1\n"
        "    let t = n\n"
        "    if t >= 3 && cas(n, t, 0) { resets += 1 }\n"
        "})\n"
        "host.later(3, fn(e) => swap(owner, 0))\n";
    moth_lang_error e;
    moth_chunk *c;
    tuser u = { 0 };
    moth_exec x;
    trec ctx;
    uint64_t r;
    int i;

    EVAL("global g: u64 = 5\nlet o = swap(g, 9)\nreturn o * 100 + g", 509);
    EVAL("global g: u64 = 5\nif cas(g, 5, 7) { return g }\nreturn 0", 7);
    EVAL("global g: u64 = 5\nif cas(g, 4, 7) { return 0 }\nreturn g", 5);
    EVAL("global g: u64 = 5\nswap(g, 1)\nreturn g", 1);
    /* r0 holds a value the comparison still needs while cas runs */
    EVAL("global g: u64 = 5\nlet a = 1; let b = 2; let c = 3; let d = 4\n"
         "if (a == 1) == ((b == 2) == ((c == 3) == ((d == 4) == cas(g, 5, 6)))) { return g }\n"
         "return 99", 6);

    c = compile(src, &e);
    CHECK(c != 0);
    if (c == 0) {
        printf("  %u:%u %s %.*s\n", e.line, e.col, e.what, (int)e.namelen, e.name ? e.name : "");
        return;
    }
    CHECK_EQ(moth_chunk_run(c, &x, &u, &r), 0);
    memset(&ctx, 0, sizeof(ctx));
    for (i = 0; i < 3; i++) {
        ctx.x = 7 + i;
        CHECK_EQ(run_fn(c, 1, &ctx, 0, &r), 0);
    }
    CHECK_EQ(value_of(c, "owner"), 7);      /* the first write won */
    CHECK_EQ(value_of(c, "wins"), 1);
    for (i = 0; i < 7; i++)
        CHECK_EQ(run_fn(c, 2, &ctx, 0, &r), 0);
    CHECK_EQ(value_of(c, "n"), 1);          /* reset at 3 and at 6 */
    CHECK_EQ(value_of(c, "resets"), 2);
    CHECK_EQ(run_fn(c, 3, &ctx, 0, &r), 0);
    CHECK_EQ(r, 7);
    CHECK_EQ(value_of(c, "owner"), 0);
    moth_chunk_free(c, &A);

    REFUSE("percpu p: u64\nswap(p, 1)", 2, 6, "only adds");
    REFUSE("swap(1, 2)", 1, 6, "a global, by name");
    REFUSE("let l = 1\nswap(l, 2)", 2, 6, "a global, by name");
    REFUSE("global g: u64\ncas(g, 1)", 2, 1, "cas(g, old, new)");
    REFUSE("global g: u64\nswap(g)", 2, 1, "swap(g, v)");
    REFUSE("global g: u64\nswap(g, true)", 2, 9, "another type");
}

static void test_refusals(void)
{
    REFUSE("let x = 1\nlet x = 2", 2, 5, "already in scope");
    REFUSE("for i in x {}", 1, 1, "loop is not built");
    REFUSE("x = 1", 1, 1, "no such name");
    REFUSE("return \"s\"", 1, 8, "string is not built");
    REFUSE("/* open", 1, 1, "does not end");
    REFUSE("5 / 0", 1, 3, "constant 0");
    REFUSE("let x = 1\nx + 1\nreturn 1", 2, 1, "nothing uses");
    REFUSE("return 1\nreturn true", 2, 1, "another type");
    REFUSE("percpu n: u64\nn += 1", 2, 1, "inside a function");
    REFUSE("percpu n: u64\nreturn n", 2, 8, "not built");
    REFUSE("percpu n: u64\nhost.idle(fn() { n = 1 })", 2, 18, "only adds");
    REFUSE("percpu n: bool", 1, 15, "u64 or an s64");
    REFUSE("percpu n: u64 = 3", 1, 15, "starts at 0");
    REFUSE("percpu n: u64\nglobal n: u64", 2, 8, "twice");
    REFUSE("host.idle(fn() { percpu m: u64 })", 1, 18, "top level");
    REFUSE("global g: u64\nhost.idle(fn() { g = g + 1 })", 2, 18, "+=");
    REFUSE("let q = 1\nhost.idle(fn() { let y = q })", 2, 26, "capture");
    REFUSE("global g: u64\nhost.idle(fn() { let t = g; g = t * 2 })", 2, 29, "reads it, so = is not whole");
    REFUSE("global g: u64\nhost.idle(fn() { g = 1\n if g == 1 { host.put(0) } })", 3, 5, "reading it is not whole");
    REFUSE("global g: u64\nhost.later(1, fn(e) { if e.x == 0 { let t = g } else { g = 2 } })", 2, 56, "reads it");
    REFUSE("host.later(1, fn(e) { let y = e.z })", 1, 32, "no such field");
    REFUSE("host.later(1, fn(e) { let y = e.v(6) })", 1, 32, "inside the field");
    REFUSE("host.later(1, fn(e) { let y = e.v })", 1, 32, "takes an index");
    REFUSE("host.later(1, fn(e) { e.x = 1 })", 1, 24, "read only");
    REFUSE("host.idle(fn() { host.idle(fn() {}) })", 1, 18, "top level only");
    REFUSE("host.idle(fn(e) {})", 1, 11, "no parameter");
    REFUSE("host.later(1, fn() {})", 1, 15, "one parameter");
    REFUSE("host.later(1, 2)", 1, 15, "function literal");
    REFUSE("host.later(1, fn(e) { return 1\n return true })", 2, 2, "another type");
    REFUSE("host.later(1)", 1, 1, "number of arguments");
    REFUSE("host.nope(1)", 1, 1, "no such function");
    REFUSE("let f = fn() {}", 1, 9, "straight to a host function");
    REFUSE("let x = 1\nif x { return 1 }", 2, 4, "bool");
    REFUSE("let b = true; return b + 1", 1, 24, "not an integer");
    REFUSE("fn f() {}", 1, 4, "a name is not built");
    REFUSE("}", 1, 1, "none open");
    REFUSE("let x = (1", 1, 11, ")");
    REFUSE("global g = 1\nglobal g = 2", 2, 8, "twice");
    REFUSE("global K = 1", 1, 8, "constant");
    REFUSE("let x = 99999999999999999999", 1, 9, "64 bits");
    REFUSE("let x = 12ab", 1, 9, "runs into");
    REFUSE("let x = 1 # 2", 1, 11, "no token");
    REFUSE("let x = @y", 1, 9, "no part of an expression");
    REFUSE("if 1 > 0 { let y = 1 } else let", 1, 29, "{ or if");
}

static void test_limits(void)
{
    char buf[4096];
    int i, n = 0;

    /* parentheses past the limit */
    for (i = 0; i < 40; i++)
        buf[n++] = '(';
    buf[n++] = '1';
    for (i = 0; i < 40; i++)
        buf[n++] = ')';
    buf[n] = 0;
    REFUSE(buf, 0, 0, "too deep");

    /* a left-leaning chain past the limit */
    n = 0;
    buf[n++] = '1';
    for (i = 0; i < 40; i++) {
        buf[n++] = '+';
        buf[n++] = '1';
    }
    buf[n] = 0;
    REFUSE(buf, 0, 0, "too deep");

    /* within it */
    n = 0;
    buf[n++] = '1';
    for (i = 0; i < 20; i++) {
        buf[n++] = '+';
        buf[n++] = '1';
    }
    buf[n] = 0;
    EVAL(buf, 21);

    /* calls inside calls: each one level */
    n = 0;
    for (i = 0; i < 30; i++)
        n += sprintf(buf + n, "u64(");
    buf[n++] = '7';
    for (i = 0; i < 30; i++)
        buf[n++] = ')';
    buf[n] = 0;
    EVAL(buf, 7);
    n = 0;
    for (i = 0; i < 33; i++)
        n += sprintf(buf + n, "u64(");
    buf[n++] = '7';
    for (i = 0; i < 33; i++)
        buf[n++] = ')';
    buf[n] = 0;
    REFUSE(buf, 0, 0, "too deep");

    /* a.b.c... */
    n = sprintf(buf, "x");
    for (i = 0; i < 40; i++)
        n += sprintf(buf + n, ".y");
    REFUSE(buf, 0, 0, "too deep");

    /* blocks */
    n = 0;
    for (i = 0; i < 20; i++)
        n += sprintf(buf + n, "if true {");
    for (i = 0; i < 20; i++)
        buf[n++] = '}';
    buf[n] = 0;
    REFUSE(buf, 0, 0, "too deep");

    /* else if */
    n = sprintf(buf, "let x = 1\nif x == 0 {}");
    for (i = 0; i < 20; i++)
        n += sprintf(buf + n, " else if x == %d {}", i + 1);
    REFUSE(buf, 0, 0, "too deep");

    /* every register at once */
    n = sprintf(buf, "let a = 1\nreturn ");
    for (i = 0; i < 11; i++)
        n += sprintf(buf + n, "a + (");
    n += sprintf(buf + n, "a");
    for (i = 0; i < 11; i++)
        buf[n++] = ')';
    buf[n] = 0;
    REFUSE(buf, 0, 0, "registers");

    /* lets past the stack */
    n = 0;
    for (i = 0; i < 70; i++)
        n += sprintf(buf + n, "let v%d = %d\n", i, i);
    REFUSE(buf, 0, 0, "512-byte stack");

    /* the arena */
    {
        moth_lang_limits small = { 8192, 1, 0 };
        moth_lang_error e;
        moth_chunk *c;

        n = 0;
        for (i = 0; i < 60; i++)
            n += sprintf(buf + n, "let v%d = %d + %d * %d\n", i, i, i, i);
        CHECK(moth_compile(&c, buf, (size_t)n, &pv, &small, &A, &e) != 0);
        CHECK(e.what != 0 && strstr(e.what, "arena") != 0);
    }

    /* the stack: what the counts allow, a small budget refuses, and a larger one takes */
    {
        moth_lang_limits tight = { 0, 1, 1024 }, roomy = { 0, 1, 64 << 10 };
        moth_lang_error e;
        moth_chunk *c;

        n = 0;
        for (i = 0; i < 30; i++)
            buf[n++] = '(';
        buf[n++] = '1';
        for (i = 0; i < 30; i++)
            buf[n++] = ')';
        buf[n] = 0;
        CHECK(moth_compile(&c, buf, (size_t)n, &pv, &tight, &A, &e) != 0);
        CHECK(e.what != 0 && strstr(e.what, "compiler's stack") != 0);
        CHECK(moth_compile(&c, buf, (size_t)n, &pv, &roomy, &A, &e) == 0);
        moth_chunk_free(c, &A);
    }
}

int main(void)
{
    test_expressions();
    test_arith();
    test_conditions();
    test_calls();
    test_division_fault();
    test_globals();
    test_functions();
    test_swap_cas();
    test_refusals();
    test_limits();
    printf("lang: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
