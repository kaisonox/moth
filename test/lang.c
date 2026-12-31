/* SPDX-License-Identifier: GPL-2.0-only */
/* The language's host tests: what compiles to what, what it refuses and where,
   and the functions a host keeps run against a record the way a host would. */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "moth.h"
#include "../src/isa.h"
#include "../src/chunk.h"
#include "../src/gen.h"           /* GEN_UNROLL_NODES */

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
    moth_fn *fn[8];         /* and the function, kept */
    uint32_t nkept;
    uint64_t put[8];
    uint32_t nput;
} tuser;

/* Every function the host keeps, with the chunk it came from, which frees
   it as the chunk is released. */
static struct { const void *c; moth_fn *fn; } every[256];
static uint32_t nevery;

/* host.later(tag, fn(e) { … }): keeps the function to run with a record. */
static uint64_t t_later(moth_exec *x, uint64_t tag, uint64_t prog, uint64_t cap, uint64_t a4, uint64_t a5)
{
    tuser *u = x->user;

    if (u->nkept == 8 || nevery == 256 || moth_fn_keep(&u->fn[u->nkept], x, prog, cap, &A) != 0) {
        x->fault = MOTH_FAULT_HELPER;
        return 0;
    }
    every[nevery].c = x->prog->env->owner;
    every[nevery++].fn = u->fn[u->nkept];
    u->kept[u->nkept][0] = tag;
    u->kept[u->nkept][1] = prog;
    return ++u->nkept;
}

/* host.idle(fn() { … }): keeps a program that takes nothing. */
static uint64_t t_idle(moth_exec *x, uint64_t prog, uint64_t cap, uint64_t a3, uint64_t a4, uint64_t a5)
{
    return t_later(x, 0, prog, cap, 0, 0);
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
    { "x", 0, 0, MOTH_W_U64 },
    { "v", 8, 6, MOTH_W_U64 },
    { "s", 56, 0, MOTH_W_S64 },
    /* bytes over the same record, as a name a host's record carries */
    { "name", 8, 16, MOTH_W_U8 },
    { "tag", 24, 5, MOTH_W_U8 },                /* fewer than a word */
    { "label", 44, 12, MOTH_W_U8 },             /* a word and a half */
    { "tail", 59, 5, MOTH_W_U8 },               /* its last byte the record's */
    { "x8", 0, 0, MOTH_W_U8 },                  /* one byte, no index */
};
static const moth_ctx_type rec = { rec_fields, 8, sizeof(trec) };

/* A record as a host's own struct lays it out, 40 bytes: narrow fields, at
   offsets no width divides, some big-endian. */
static const moth_field net_fields[] = {
    { "u8", 0, 0, MOTH_W_U8 },
    { "s8", 1, 0, MOTH_W_S8 },
    { "port", 2, 0, MOTH_W_U16 | MOTH_BE },
    { "s16", 4, 0, MOTH_W_S16 },
    { "w", 6, 3, MOTH_W_U16 },                  /* 6, 8, 10 */
    { "s32", 12, 0, MOTH_W_S32 },
    { "u32", 17, 0, MOTH_W_U32 },               /* at an odd offset */
    { "b32", 21, 0, MOTH_W_S32 | MOTH_BE },
    { "b64", 25, 0, MOTH_W_U64 | MOTH_BE },
    { "bs", 33, 3, MOTH_W_S8 | MOTH_BE },       /* a byte has no order: 33, 34, 35 */
    { "end", 36, 0, MOTH_W_U32 },               /* its last byte the record's */
    { "past", 38, 0, MOTH_W_U32 },              /* two bytes past the record */
    { "wpast", 36, 3, MOTH_W_U16 },             /* its last element past it */
    { "bad", 0, 0, MOTH_V_HANDLE },             /* a type no field has */
};
static const moth_ctx_type net = { net_fields, 14, 40 };

/* A record of more fields than a mask of 64 bits names one by one: f0 to
   f69, a byte each, which test_reads fills in before it compiles. */
#define MANY 70
static moth_field many_fields[MANY];
static char many_names[MANY][4];
static const moth_ctx_type many = { many_fields, MANY, MANY };

/* host.read(a): mem[a] for a below 8; past it, no answer, and the error 14. */
static const uint64_t mem[8] = { 10, 11, 12, 13, 14, 15, 16, 17 };

static uint64_t t_read(moth_exec *x, uint64_t a, uint64_t err, uint64_t a3, uint64_t a4, uint64_t a5)
{
    if (a >= 8) {
        moth_fail(err, 14);
        return 0;
    }
    return mem[a];
}

/* host.check(v [, bad]): no answer, and the error v, when v is odd or bad. */
static uint64_t t_check(moth_exec *x, uint64_t v, uint64_t bad, uint64_t err, uint64_t a4, uint64_t a5)
{
    if ((v & 1) || bad)
        moth_fail(err, v | 0x100);
    return 0;
}

/* host.cstr(i, b): string i of a table into b, a 0 after it if there is
   room; how many bytes of it. Past the table, no answer, and the error 2. */
static const char *const strs[] = { "/system/bin/sh", "/data/local/tmp/x", "" };

static uint64_t t_cstr(moth_exec *x, uint64_t i, uint64_t at, uint64_t n, uint64_t err, uint64_t a5)
{
    uint8_t *b = (uint8_t *)(uintptr_t)at;
    size_t len;

    if (i >= 3) {
        moth_fail(err, 2);
        return 0;
    }
    len = strlen(strs[i]);
    if (len > n)
        len = n;
    memcpy(b, strs[i], len);
    if (len < n)
        b[len] = 0;
    return len;
}

/* host.call(o, m [, a]): method m of an object o, with the numbers of `a`:
   0 answers how many it was given; 1 their digits, the first the highest; 2
   puts o, o + 1 and on in their place, and answers their sum. No answer for
   any other, and the error m. */
static uint64_t t_call(moth_exec *x, uint64_t o, uint64_t m, uint64_t at, uint64_t n, uint64_t err)
{
    int64_t *a = (int64_t *)(uintptr_t)at;
    uint64_t t = 0, i;

    CHECK(at % 8 == 0 && (at == 0) == (n == 0) && n <= 32);     /* left out, or an array */
    if (m > 2) {
        moth_fail(err, m);
        return 0;
    }
    if (m == 0)
        return n;
    for (i = 0; i < n; i++) {
        if (m == 2)
            a[i] = (int64_t)(o + i);
        t = (m == 1 ? t * 10 : t) + (uint64_t)a[i];
    }
    return t;
}

#define ANYWHERE (MOTH_AT_TOP | MOTH_AT_FN)
#define CALL                                                                                    \
    { .name = "host.call", .fn = t_call, .cost = 32, .nopt = 1,                                 \
      .params = { MOTH_V_S64, MOTH_V_U64, MOTH_P_S64_ARRAY }, .result = MOTH_V_S64,             \
      .flags = ANYWHERE | MOTH_FAILS }

static const moth_hostfn fns[] = {
    { .name = "host.later", .fn = t_later, .cost = 10, .params = { MOTH_V_U64, MOTH_P_FN },
      .result = MOTH_V_HANDLE, .flags = MOTH_AT_TOP, .ctx = &rec },
    { .name = "host.idle", .fn = t_idle, .cost = 10, .params = { MOTH_P_FN },
      .result = MOTH_V_HANDLE, .flags = MOTH_AT_TOP },
    { .name = "host.put", .fn = t_put, .cost = 5, .params = { MOTH_V_U64 }, .flags = ANYWHERE },
    { .name = "host.add3", .fn = t_add3, .cost = 1, .params = { MOTH_V_U64, MOTH_V_U64, MOTH_V_U64 },
      .result = MOTH_V_U64, .flags = ANYWHERE },
    { .name = "host.read", .fn = t_read, .cost = 2, .params = { MOTH_V_U64 },
      .result = MOTH_V_U64, .flags = ANYWHERE | MOTH_FAILS },
    { .name = "host.check", .fn = t_check, .cost = 1, .params = { MOTH_V_U64, MOTH_V_U64 }, .nopt = 1,
      .flags = ANYWHERE | MOTH_FAILS },
    { .name = "host.cstr", .fn = t_cstr, .cost = 4, .params = { MOTH_V_U64, MOTH_P_U8_ARRAY },
      .result = MOTH_V_U64, .flags = ANYWHERE | MOTH_FAILS },
    { .name = "host.two", .fn = t_cstr, .cost = 4, .params = { MOTH_P_U8_ARRAY, MOTH_P_U8_ARRAY, MOTH_V_U64 },
      .result = MOTH_V_U64, .flags = MOTH_AT_TOP | MOTH_FAILS },
    { .name = "host.wide", .fn = t_add3, .cost = 1,
      .params = { MOTH_V_U64, MOTH_V_U64, MOTH_V_U64, MOTH_V_U64, MOTH_V_U64 },
      .result = MOTH_V_U64, .flags = MOTH_AT_TOP | MOTH_FAILS },
    { .name = "host.net", .fn = t_later, .cost = 10, .params = { MOTH_V_U64, MOTH_P_FN },
      .result = MOTH_V_HANDLE, .flags = MOTH_AT_TOP, .ctx = &net },
    { .name = "host.many", .fn = t_later, .cost = 10, .params = { MOTH_V_U64, MOTH_P_FN },
      .result = MOTH_V_HANDLE, .flags = MOTH_AT_TOP, .ctx = &many },
    CALL,
};
static const moth_const consts[] = { { "K", 56 }, { "BIG", -5000000000LL } };
static const moth_provider pv = { fns, 12, consts, 2 };
static const moth_lang_limits lim = { 0, 0, 0, 0 };

/* ---- harness -------------------------------------------------------------- */

/* A state against `pv`, in memory of the allocator's. */
static int new_state(moth_state **s, uint32_t globals, uint32_t percpu, uint32_t lanes, uint32_t flags)
{
    moth_state_config cfg = { .provider = &pv, .globals = globals, .percpu = percpu,
                              .lanes = lanes, .flags = flags };

    return moth_state_new(s, &cfg, &A);
}

/* One state for the chunks a test holds at once, made for the first and
   freed with the last, so each test starts from an empty one. */
static moth_state *S;
static int live;

static moth_chunk *compile(const char *src, moth_lang_error *e)
{
    moth_chunk *c;

    if (S == 0 && new_state(&S, 32, 32, NCPU, 0) != 0) {
        printf("%s:%d: no state\n", __FILE__, __LINE__);
        exit(1);
    }
    if (moth_compile(&c, S, 0, src, strlen(src), &lim, &A, e) != 0)
        c = 0;
    else
        live++;
    if (live == 0) {
        moth_state_free(S, &A);
        S = 0;
    }
    return c;
}

/* Frees `c`, and the functions of it the host kept. */
static void chunk_done(moth_chunk *c)
{
    uint32_t i, n = 0;

    for (i = 0; i < nevery; i++) {
        if (every[i].c == c)
            moth_fn_free(every[i].fn, &A);
        else
            every[n++] = every[i];
    }
    nevery = n;
    moth_chunk_free(c, &A);
}

/* The same for one compiled against S, which goes with the last. */
static void release(moth_chunk *c)
{
    if (c == 0)
        return;
    chunk_done(c);
    if (--live == 0) {
        moth_state_free(S, &A);
        S = 0;
    }
}

/* How the last top level top_run ran ended. */
static moth_result last;

/* Runs the top level with `user`: 0 and its answer, or -fault; how it
   ended into `last`. */
static int top_run(moth_chunk *c, void *user, uint64_t *answer)
{
    int rc = moth_chunk_run(c, user, &last);

    *answer = last.answer;
    return rc;
}

/* Compiles and runs the top level; the answer, or fails the check. */
static uint64_t eval_at(const char *src, int line, int *rc)
{
    moth_lang_error e;
    moth_chunk *c = compile(src, &e);
    moth_result r;
    tuser u = { 0 };

    checks++;
    if (c == 0) {
        fails++;
        printf("%s:%d: compile: %u:%u %s %.*s\n", __FILE__, line, e.line, e.col, e.what,
               (int)e.namelen, e.name ? e.name : "");
        return 0xdeadbeef;
    }
    *rc = moth_chunk_run(c, &u, &r);
    CHECK(r.steps <= moth_chunk_prog(c, 0)->cost);
    release(c);
    return *rc == 0 ? r.answer : 0xdeadbeef;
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
        release(c);
        return;
    }
    if (e.what == 0 || strstr(e.what, what) == 0 || (line && (e.line != line || e.col != col))) {
        fails++;
        printf("%s:%d: refused at %u:%u \"%s\", not %u:%u \"%s\"\n", __FILE__, at, e.line, e.col,
               e.what ? e.what : "(none)", line, col, what);
    }
}

#define REFUSE(src, line, col, what) refuse_at((src), (line), (col), (what), __LINE__)

/* It compiles, and its top level ends with the language's fault `want`,
   which the run's result places at line:col, or anywhere for a line of 0. */
static void fault_at(const char *src, moth_lang_fault want, uint32_t line, uint32_t col, int at)
{
    moth_lang_error e;
    moth_chunk *c = compile(src, &e);
    moth_result r;
    int rc;

    checks++;
    if (c == 0) {
        fails++;
        printf("%s:%d: refused at %u:%u \"%s\", but should have compiled\n", __FILE__, at,
               e.line, e.col, e.what ? e.what : "(none)");
        return;
    }
    rc = moth_chunk_run(c, 0, &r);
    if (rc >= 0 || r.lang != want) {
        fails++;
        printf("%s:%d: ran to %d with fault %d, not fault %d\n", __FILE__, at, rc, (int)r.lang, (int)want);
    } else if (r.line == 0 || (line != 0 && (r.line != line || r.col != col))) {
        fails++;
        printf("%s:%d: the fault is placed at %u:%u, not %u:%u\n", __FILE__, at, r.line, r.col, line, col);
    }
    release(c);
}

#define FAULTS(src, want) fault_at((src), (want), 0, 0, __LINE__)
#define FAULTS_AT(src, want, line, col) fault_at((src), (want), (line), (col), __LINE__)

static int run_fn(const moth_chunk *c, uint32_t idx, const trec *ctx, uint32_t cpu, uint64_t *r)
{
    moth_exec x;
    int rc;

    memset(&x, 0, sizeof(x));
    x.prog = moth_chunk_prog(c, idx);
    x.ctx = ctx;
    x.lane = cpu;
    rc = moth_run(&x, r);
    CHECK(x.steps <= x.prog->cost);
    return rc;
}

/* The value of `want` in `space`, or 0xbad. */
static uint64_t space_value(const moth_state *s, uint32_t space, const char *want)
{
    moth_name nm;

    return moth_state_find(s, space, want, (uint32_t)strlen(want), &nm) >= 0 ? nm.value : 0xbad;
}

#define state_value(s, want) space_value((s), 0, (want))
#define value_of(c, want) state_value(S, (want))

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

/* log2: the place of the highest 1 bit, read as unsigned, and 0 for 0; the
   same folded and computed, at each bit and on each side of it. */
static void test_log2(void)
{
    char k[96], v[96];
    uint64_t x, want;
    int b, d, rc;

    for (b = 0; b < 64; b++)
        for (d = -1; d <= 1; d++) {
            x = (1ull << b) + (uint64_t)(int64_t)d;
            for (want = 0; (x >> want) > 1; want++)
                ;
            snprintf(k, sizeof(k), "log2(%llu)", (unsigned long long)x);
            snprintf(v, sizeof(v), "let x = %llu; return log2(x)", (unsigned long long)x);
            CHECK_EQ(eval_at(k, __LINE__, &rc), want);
            CHECK_EQ(eval_at(v, __LINE__, &rc), want);
            CHECK_EQ(rc, 0);
        }
    EVAL("log2(0)", 0);
    EVAL("let x = 0; return log2(x)", 0);
    EVAL("let x = -1; return log2(x)", 63);
    EVAL("let x = 5; return log2(x) + log2(x * 4)", 6);

    /* a histogram's buckets, the loop's name a constant in each unrolled
       copy and a value where the VM repeats it */
    EVAL("global lgh1: u64[8]\nfor i in 0..9 max 9 { lgh1[log2(i)] += 1 }\n"
         "return lgh1[0] * 1000 + lgh1[1] * 100 + lgh1[2] * 10 + lgh1[3]", 2241);
    EVAL("global lgh2: u64[8]\nlet n = 9\nfor i in 0..n max 300 { lgh2[log2(i)] += 1 }\n"
         "return lgh2[0] * 1000 + lgh2[1] * 100 + lgh2[2] * 10 + lgh2[3]", 2241);

    REFUSE("log2(true)", 1, 1, "log2 takes an integer");
    REFUSE("log2(1, 2)", 1, 1, "log2 takes one value");
    REFUSE("fn log2(x: u64) -> u64 { return x }", 0, 0, "one of the language's own functions");
}

/* `a op b` folded, both constants, against the same through two lets, which
   the instructions compute: the two must answer alike. `w` is "" for s64 or
   "u64" for unsigned. */
static void fold_same(const char *a, const char *op, const char *b, const char *w, int line)
{
    char k[192], v[192];
    uint64_t rk, rv;
    int ck = 0, cv = 0, before = fails;

    snprintf(k, sizeof(k), "return %s(%s) %s %s(%s)", w, a, op, w, b);
    snprintf(v, sizeof(v), "let a = %s(%s)\nlet b = %s(%s)\nreturn a %s b", w, a, w, b, op);
    rk = eval_at(k, line, &ck);
    rv = eval_at(v, line, &cv);
    CHECK_EQ(ck, 0);
    CHECK_EQ(cv, 0);
    CHECK_EQ(rk, rv);
    if (fails != before)
        printf("  folded: %s\n  run:    %s\n", k, v);
}

static void test_fold(void)
{
    static const char *const vals[] = {
        "0", "1", "2", "7", "-1", "-7", "63", "64", "65",
        "0x7fffffffffffffff", "-0x7fffffffffffffff - 1", "0x8000000000000001",
    };
    static const char *const ops[] = {
        "+", "-", "*", "/", "%", "&", "|", "^", "<<", ">>",
        "==", "!=", "<", "<=", ">", ">=",
    };
    static const char *const widths[] = { "", "u64" };
    size_t i, j, o, w;

    for (w = 0; w < sizeof(widths) / sizeof(widths[0]); w++)
        for (o = 0; o < sizeof(ops) / sizeof(ops[0]); o++)
            for (i = 0; i < sizeof(vals) / sizeof(vals[0]); i++)
                for (j = 0; j < sizeof(vals) / sizeof(vals[0]); j++) {
                    if ((ops[o][0] == '/' || ops[o][0] == '%') && strcmp(vals[j], "0") == 0)
                        continue;   /* a constant 0 is refused; a run's faults */
                    fold_same(vals[i], ops[o], vals[j], widths[w], __LINE__);
                }

    REFUSE("return 1 / 0", 1, 10, "a constant 0");
    REFUSE("return 1 % (2 - 2)", 1, 10, "a constant 0");
    REFUSE("let t = 0\nfor i in 0..2 max 2 { t += i / 0 }", 2, 30, "a constant 0");

    /* a divisor that is 0 only in a copy of an unrolled loop is what it is
       where the VM repeats the loop: a test steps over it, and a copy that
       reaches it faults */
    EVAL("let t = 0\nfor i in 0..4 max 4 { if i != 0 { t += 100 / i } }\nreturn t", 100 + 50 + 33);
    EVAL("let t = 0\nfor i in 0..4 max 4 { if i != 0 { t += 100 % i } }\nreturn t", 0 + 0 + 1);
    EVAL("global g: u64\ng = 7\nlet t = 0\nfor i in 0..3 max 3 { if i > 0 { t += g / i } }\nreturn t", 7 + 3);
    FAULTS("let t = 0\nfor i in 0..4 max 4 { t += 100 / i }\nreturn t", MOTH_LANG_DIV0);
    FAULTS("let t = 0\nfor i in 0..4 max 4 { t += 100 % (i * 2) }\nreturn t", MOTH_LANG_DIV0);
    FAULTS("global g: u64\ng = 7\nlet t = 0\nfor i in 0..4 max 4 { t += g / i }\nreturn t", MOTH_LANG_DIV0);
    FAULTS("let t = 0\nfor i in 0..4 max 300 { t += 100 / i }\nreturn t", MOTH_LANG_DIV0);
}

/* A host that allows more instructions than the default gets a program the
   default refuses, up to MOTH_INSNS_LIMIT and no further. */
static void test_insns_limit(void)
{
    moth_lang_limits dflt = { 1 << 20, 0, 0, 0 }, big = { 1 << 20, 0, MOTH_INSNS_LIMIT, 0 },
                     over = { 1 << 20, 0, MOTH_INSNS_LIMIT + 1, 0 };
    static char src[1500 * 8 + 64];
    size_t len = 0;
    moth_state *s;
    moth_chunk *c;
    moth_lang_error e;
    uint64_t r = 0;
    int i;

    /* a let, read and written 1500 times: three instructions each */
    len += (size_t)sprintf(src + len, "let s = 0\n");
    for (i = 0; i < 1500; i++)
        len += (size_t)sprintf(src + len, "s += 1\n");
    len += (size_t)sprintf(src + len, "return s");
    if (new_state(&s, 4, 0, 1, 0) != 0)
        return;
    CHECK(moth_compile(&c, s, 0, src, len, &dflt, &A, &e) != 0);
    CHECK(e.what != 0 && strstr(e.what, "past the instructions it may have") != 0);
    CHECK_EQ(moth_compile(&c, s, 0, src, len, &big, &A, &e), 0);
    if (c != 0) {
        CHECK(moth_chunk_insns(c) > MOTH_MAX_INSNS);
        CHECK_EQ(top_run(c, 0, &r), 0);
        CHECK_EQ(r, 1500);
        CHECK(last.steps != 0 && last.steps <= moth_chunk_prog(c, 0)->cost);
        moth_chunk_free(c, &A);
    } else {
        printf("  %s\n", e.what);
    }
    CHECK(moth_compile(&c, s, 0, src, len, &over, &A, &e) != 0);
    CHECK(e.what != 0 && strstr(e.what, "at most MOTH_INSNS_LIMIT") != 0);
    moth_state_free(s, &A);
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
    uint64_t r;

    CHECK(c != 0);
    if (c == 0)
        return;
    CHECK(top_run(c, 0, &r) < 0);
    CHECK_EQ(last.lang, MOTH_LANG_DIV0);
    release(c);

    c = compile("let z = 0\nreturn 5 % z", &e);
    CHECK(c != 0 && top_run(c, 0, &r) < 0 && last.lang == MOTH_LANG_DIV0);
    release(c);
}

static void test_globals(void)
{
    moth_lang_error e;
    moth_chunk *c;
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
    CHECK_EQ(top_run(c, 0, &r), 0);
    CHECK_EQ(moth_chunk_result(c, 0), MOTH_V_VOID);
    CHECK_EQ(value_of(c, "n"), 4);
    CHECK_EQ(value_of(c, "m"), 15);
    release(c);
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
        "global q = host.later(1, fn(e) { return e.x > 3 && e.s != 0 })\n"
        "host.idle(fn() { n -= 0 })\n";
    moth_lang_error e;
    moth_chunk *c = compile(src, &e);
    tuser u = { 0 };
    trec ctx;
    uint64_t r;
    uint32_t cpu;

    CHECK(c != 0);
    if (c == 0) {
        printf("  %u:%u %s %.*s\n", e.line, e.col, e.what, (int)e.namelen, e.name ? e.name : "");
        return;
    }
    CHECK_EQ(moth_chunk_nprogs(c), 5);
    CHECK_EQ(top_run(c, &u, &r), 0);
    CHECK_EQ(u.nkept, 4);
    CHECK_EQ(u.kept[0][0], 56);
    CHECK_EQ(u.kept[0][1], 1);
    CHECK_EQ(u.kept[1][0], 57);
    CHECK_EQ(u.kept[1][1], 2);
    CHECK_EQ(u.kept[2][1], 3);
    CHECK_EQ(u.kept[3][1], 4);
    CHECK_EQ(value_of(c, "h"), 1);
    CHECK_EQ(value_of(c, "k"), 2);
    CHECK_EQ(moth_chunk_result(c, 1), MOTH_V_VOID);
    CHECK_EQ(moth_chunk_result(c, 3), MOTH_V_BOOL);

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
    /* a later chunk reads them summed over every CPU, in an expression */
    EVAL("return n * 100 + s", NCPU * 100 + 10 + 11 + 12 + 13);
    EVAL("let a = 1\nreturn a + (low + host.add3(n, s, 1))", 1 + 1 + NCPU + 46 + 1);
    release(c);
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
        "host.later(3, fn(e) { return swap(owner, 0) })\n";
    moth_lang_error e;
    moth_chunk *c;
    tuser u = { 0 };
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
    CHECK_EQ(top_run(c, &u, &r), 0);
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
    release(c);

    REFUSE("percpu p: u64\nswap(p, 1)", 2, 6, "only adds");
    REFUSE("swap(1, 2)", 1, 6, "a global, by name");
    REFUSE("let l = 1\nswap(l, 2)", 2, 6, "a global, by name");
    REFUSE("global g: u64\ncas(g, 1)", 2, 1, "cas(g, old, new)");
    REFUSE("global g: u64\nswap(g)", 2, 1, "swap(g, v)");
    REFUSE("global g: u64\nswap(g, true)", 2, 9, "another type");
}

/* An array of any width, on one run's stack, read and written by index. */
static void test_index(void)
{
    moth_lang_error e;
    moth_chunk *c;
    uint64_t r;

    /* zeros where it is declared, and a constant index */
    EVAL("let a: u64[4]\nreturn a[0] + a[3]", 0);
    EVAL("let a: u64[4]\na[0] = 7\na[3] = 11\nreturn a[0] * 100 + a[3]", 711);
    EVAL("let a: u64[4]\na[2] = 5\na[2] += 3\na[2] -= 1\nreturn a[2]", 7);
    EVAL("let a: u64[4]\na[1] = 6\na[1] |= 9\nreturn a[1]", 15);
    /* an index that is a value, and one worked out */
    EVAL("let a: u64[4]\nlet i = 2\na[i] = 9\nreturn a[i]", 9);
    EVAL("let a: u64[4]\nlet i = 1\na[i + 1] = 4\nreturn a[2]", 4);
    EVAL("let a: u64[4]\nlet i = 0\nwhile i < 4 max 4 { a[i] = i * i; i += 1 }\nreturn a[3]", 9);
    /* each width stores its own bytes, and a load widens as declared */
    EVAL("let a: u8[4]\na[0] = 0x1ff\nreturn a[0]", 0xff);
    EVAL("let a: u16[4]\na[0] = 0x1ffff\nreturn a[0]", 0xffff);
    EVAL("let a: u32[4]\na[0] = 0x1ffffffff\nreturn a[0]", 0xffffffffull);
    EVAL("let a: u64[2]\na[0] = 0 - 1\nreturn a[0]", (uint64_t)-1);
    EVAL("let a: s8[4]\na[0] = 0x80\nreturn a[0]", (uint64_t)-128);
    EVAL("let a: s16[4]\na[1] = 0xffff\nreturn a[1]", (uint64_t)-1);
    EVAL("let a: s32[4]\na[2] = 0xffffffff\nreturn a[2]", (uint64_t)-1);
    EVAL("let a: s8[4]\nlet i = 0\na[i] = 0 - 5\nreturn a[i]", (uint64_t)-5);
    /* a signed element compares as one; an unsigned one does not */
    EVAL("let a: s8[2]\na[0] = 0 - 1\nreturn a[0] < 0", 1);
    EVAL("let a: u8[2]\na[0] = 0 - 1\nreturn a[0] < 0", 0);
    /* its elements do not run into each other, whatever the width */
    EVAL("let a: u8[8]\nlet i = 0\nwhile i < 8 max 8 { a[i] = i + 1; i += 1 }\n"
         "return a[0] + a[7] * 10", 81);
    EVAL("let a: u16[4]\na[0] = 0xffff\na[1] = 1\nreturn a[0] + a[1]", 0x10000);
    EVAL("let a: u32[4]\na[3] = 0xffffffff\na[2] = 0\nreturn a[3]", 0xffffffffull);
    /* a loop over one: a histogram, then its sum */
    EVAL("let h: u64[4]\nlet s = 0\n"
         "for v in 0..12 max 12 { h[v % 4] += v }\n"
         "for i in 0..4 max 4 { s = s * 100 + h[i] }\nreturn s", 12*1000000 + 15*10000 + 18*100 + 21);
    /* and one a host function fills, by index */
    EVAL("let b: u8[16]\nlet n = host.cstr(0, b) else 0\nreturn b[0] * 1000 + b[1] + n", 47*1000 + 115 + 14);
    /* two arrays, and one next to other lets */
    EVAL("let x = 1\nlet a: u64[2]\nlet b: u8[8]\nlet y = 2\n"
         "a[1] = 5\nb[7] = 9\nreturn x + y + a[1] + b[7] + a[0] + b[0]", 1+2+5+9);
    /* the whole of the 256 bytes an array may take */
    EVAL("let a: u64[32]\na[31] = 4\nreturn a[31]", 4);
    EVAL("let a: s16[128]\na[127] = 0 - 2\nreturn a[127]", (uint64_t)-2);

    /* an index past the end ends the run */
    c = compile("let a: u64[4]\nlet i = 4\nreturn a[i]", &e);
    CHECK(c != 0);
    if (c != 0) {
        CHECK(top_run(c, 0, &r) < 0);
        CHECK_EQ(last.lang, MOTH_LANG_RANGE);
        release(c);
    }
    c = compile("let a: u64[4]\nlet i = 0 - 1\nreturn a[i]", &e);
    CHECK(c != 0);
    if (c != 0) {
        CHECK(top_run(c, 0, &r) < 0);
        CHECK_EQ(last.lang, MOTH_LANG_RANGE);     /* read as unsigned */
        release(c);
    }
    c = compile("let a: u64[4]\nlet i = 3\na[i] = 1\nreturn a[3]", &e);
    CHECK(c != 0);
    if (c != 0) {
        CHECK_EQ(top_run(c, 0, &r), 0);
        CHECK_EQ(last.lang, MOTH_LANG_NONE);
        release(c);
    }

    /* what a loop's body takes is one copy's: the copies share the bytes,
       and a name of one is out of scope in the next, so nothing carries */
    EVAL("let s = 0\nfor i in 0..64 max 64 { let y: u64[8]\ny[7] = i\ns += y[7] }\nreturn s", 2016);
    EVAL("let keep: u64[4]\nkeep[0] = 11\nkeep[3] = 22\nlet s = 0\n"
         "for i in 0..16 max 16 { let y: u64[8]\nlet j = 0\n"
         "while j < 8 max 8 { y[j] = 99; j += 1 }\ns += y[0] }\n"
         "return keep[0] * 1000 + keep[3] * 10 + s / 99", 11*1000 + 220 + 16);
    EVAL("let s = 0\nfor i in 0..8 max 8 { let y: u64[4]\ns += y[0] + y[3]\ny[0] = 5 }\nreturn s", 0);
    EVAL("let s = 0\nwhile s < 40 max 8 { let b: u8[64]\nb[63] = 5\ns += b[63] }\nreturn s", 40);
    /* a block gives its bytes back, so blocks one after another cost the
       largest and not the sum: twenty of 64 bytes is 1280 of a 512 stack */
    EVAL("let c = 1\nlet s = 0\n" "if c == 1 { let a1: u64[8]\na1[0] = 1\ns += a1[0] }\nif c == 2 { let a2: u64[8]\na2[0] = 2\ns += a2[0] }\nif c == 3 { let a3: u64[8]\na3[0] = 3\ns += a3[0] }\nif c == 4 { let a4: u64[8]\na4[0] = 4\ns += a4[0] }\nif c == 5 { let a5: u64[8]\na5[0] = 5\ns += a5[0] }\nif c == 6 { let a6: u64[8]\na6[0] = 6\ns += a6[0] }\nif c == 7 { let a7: u64[8]\na7[0] = 7\ns += a7[0] }\nif c == 8 { let a8: u64[8]\na8[0] = 8\ns += a8[0] }\nif c == 9 { let a9: u64[8]\na9[0] = 9\ns += a9[0] }\nif c == 10 { let a10: u64[8]\na10[0] = 10\ns += a10[0] }\nif c == 11 { let a11: u64[8]\na11[0] = 11\ns += a11[0] }\nif c == 12 { let a12: u64[8]\na12[0] = 12\ns += a12[0] }\nif c == 13 { let a13: u64[8]\na13[0] = 13\ns += a13[0] }\nif c == 14 { let a14: u64[8]\na14[0] = 14\ns += a14[0] }\nif c == 15 { let a15: u64[8]\na15[0] = 15\ns += a15[0] }\nif c == 16 { let a16: u64[8]\na16[0] = 16\ns += a16[0] }\nif c == 17 { let a17: u64[8]\na17[0] = 17\ns += a17[0] }\nif c == 18 { let a18: u64[8]\na18[0] = 18\ns += a18[0] }\nif c == 19 { let a19: u64[8]\na19[0] = 19\ns += a19[0] }\nif c == 20 { let a20: u64[8]\na20[0] = 20\ns += a20[0] }\n" "return s", 1);
    /* and the two arms of an `if` cost the larger, not both */
    EVAL("let c = 1\nlet s = 0\n"
         "if c == 1 { let a: u64[32]\na[31] = 7\ns = a[31] } "
         "else { let b: u64[32]\nb[0] = 1\ns = b[0] }\nreturn s", 7);
    /* what a block shares is only what is out of scope: a name around it,
       and an array it is nested in, keep their own bytes */
    EVAL("let keep: u64[8]\nkeep[0] = 5\nkeep[7] = 6\nlet c = 1\n"
         "if c == 1 { let a: u64[32]\na[0] = 9\na[31] = 9 }\n"
         "if c == 1 { let b: u64[32]\nb[0] = 1\nb[31] = 1 }\n"
         "return keep[0] * 10 + keep[7]", 56);
    /* each block's array still starts as zeros, bytes shared or not */
    EVAL("let c = 1\nlet s = 0\n"
         "if c == 1 { let a: u64[4]\na[0] = 7 }\n"
         "if c == 1 { let b: u64[4]\ns = b[0] + b[3] }\nreturn s", 0);
    /* a call that can fail keeps its own bytes while its else holds an
       array; the else must leave, so it is compiled and not taken here */
    EVAL("let b: u8[16]\n"
         "let n = host.cstr(0, b) else { let z: u64[16]\nz[0] = 1\nreturn z[0] }\n"
         "return n + b[0]", 14 + 47);

    /* a function's own array, inlined into a loop whose body has one too:
       three arrays at once, and none of them the others' bytes */
    EVAL("let keep: u64[4]\nkeep[0] = 7\nkeep[3] = 9\n"
         "fn weigh(v: u64) -> u64 { let t: u64[4]\nt[0] = v\nt[1] = v * 2\n"
         "t[3] = t[0] + t[1]\nreturn t[3] }\n"
         "let s = 0\nfor i in 1..9 max 8 { let local: u64[4]\nlocal[2] = weigh(i)\n"
         "s += local[2] + local[0] }\nreturn s * 100 + keep[0] * 10 + keep[3]", 108*100 + 79);

    /* and the loop's own count is not the body's to reuse */
    EVAL("let a: u64[16]\nlet n = 16\nlet i = 0\n"
         "while i < n max 16 { let t: u64[8]\nt[0] = i\na[i] = t[0] * 2\ni += 1 }\n"
         "return a[0] + a[15] + i", 0 + 30 + 16);

    /* a constant index past the end is refused instead */
    REFUSE("let a: u64[4]\nreturn a[4]", 2, 9, "outside the array");
    REFUSE("let a: u64[4]\na[9] = 1", 2, 2, "outside the array");
    REFUSE("let a: u64[4]\nreturn a[0 - 1]", 2, 9, "outside the array");
    REFUSE("let a: u64[4]\nfor i in 0..2 max 2 { a[4] = i }", 2, 24, "outside the array");

    /* but an index that is a constant only in a copy of an unrolled loop is
       what it is where the VM repeats the loop: a test steps over it, and a
       copy that reaches it faults */
    EVAL("global n: u64\nn = 3\nlet a: u64[4]\n"
         "for i in 0..n max 8 { if i < 4 { a[i] = 1 } }\nreturn a[0] + a[2]", 2);
    EVAL("global n: u64\nn = 9\nlet a: u64[4]\n"
         "for i in 0..n max 8 { if i >= 4 { break }\na[i] = i }\nreturn a[3]", 3);
    EVAL("let a: u64[4]\nfor i in 0..8 max 8 { if i < 4 { a[i] = i } }\nreturn a[3]", 3);
    EVAL("let a: u64[4]\nfor i in 0..8 max 8 { if i < 4 { a[i * 2 - i] = i } }\nreturn a[3]", 3);
    EVAL("let a: u64[4]\nlet s = 0\nfor i in 0..8 max 8 { if i < 4 { s += a[i] } }\nreturn s", 0);
    EVAL("global n: u64\nn = 4\nlet a: u64[4]\nfor i in 0..n max 8 { a[i] = 1 }\nreturn a[3]", 1);
    FAULTS("global n: u64\nn = 9\nlet a: u64[4]\nfor i in 0..n max 8 { a[i] = 1 }\nreturn 0",
           MOTH_LANG_RANGE);
    FAULTS("global n: u64\nn = 9\nlet a: u64[4]\nfor i in 0..n max 300 { a[i] = 1 }\nreturn 0",
           MOTH_LANG_RANGE);
    FAULTS("let a: u64[4]\nfor i in 0..8 max 8 { a[i] = 1 }\nreturn 0", MOTH_LANG_RANGE);
    FAULTS("let a: u64[4]\nfor i in 0..8 max 8 { return a[i + 4] }\nreturn 0", MOTH_LANG_RANGE);
    /* what is indexed, and with what */
    REFUSE("let x = 1\nreturn x[0]", 2, 9, "an array of a let is indexed");
    REFUSE("global g: u64\nreturn g[0]", 2, 9, "an array of a let is indexed");
    REFUSE("let a: u64[4]\nreturn a[true]", 2, 10, "an index is an integer");
    REFUSE("let a: u64[4]\nlet b: u64[4]\nreturn a[b]", 3, 10, "an array is indexed");
    REFUSE("let a: u64[4]\na[0] = true", 2, 6, "an array holds integers");
    /* 256 bytes of elements, whatever the width */
    REFUSE("let a: u64[33]", 1, 12, "no more than 256 bytes");
    REFUSE("let a: u16[129]", 1, 12, "no more than 256 bytes");
    REFUSE("let a: u64[32]\nlet b: u64[32]\nlet c = 1", 3, 5, "512-byte stack");
    /* a string and a host function are a u8 array's */
    REFUSE("let a: u64[4]\nreturn a == \"hi\"", 2, 13, "an array of u8");
    REFUSE("let a: u16[4]\nreturn starts(a, \"hi\")", 2, 18, "an array of u8");
    REFUSE("let a: u32[4]\nlet n = host.cstr(0, a) else 0", 2, 22, "an array of u8");
}

/* Compiles `src`, runs its top level, and then its first function on `ctx`,
   with the block the host kept for it: that run's rc, the language's fault it
   ended with, and then the value of the global `name`, read before the
   chunk, and maybe the state, is freed. */
static int ctx_run(const char *src, const void *ctx, const char *name, uint64_t *value,
                   moth_lang_fault *lf, int line)
{
    moth_lang_error e;
    moth_chunk *c = compile(src, &e);
    tuser u = { 0 };
    moth_input in = { ctx, 0, 0 };
    moth_result res;
    uint64_t r;
    int rc;

    *lf = MOTH_LANG_NONE;
    *value = 0xbad;
    checks++;
    if (c == 0) {
        fails++;
        printf("%s:%d: compile: %u:%u %s\n", __FILE__, line, e.line, e.col, e.what);
        return -1000;
    }
    CHECK_EQ(top_run(c, &u, &r), 0);
    CHECK_EQ(u.nkept, 1);
    if (u.nkept == 0) {
        release(c);
        return -1000;
    }
    rc = moth_fn_run(u.fn[0], &in, &res);
    CHECK(res.steps <= moth_chunk_prog(c, 1)->cost);
    *lf = res.lang;
    *value = value_of(c, name);
    release(c);
    return rc;
}

/* Compiles `src`, runs its top level, and then each function the host kept,
   in the order it took them, each with the block it kept for it, on `ctx`:
   the value of the global `name` after, and the programs the chunk made and
   the size of the first function's block. */
static uint64_t takes_run(const char *src, const trec *ctx, const char *name, uint32_t *nprogs,
                          uint32_t *cap, int line)
{
    moth_lang_error e;
    moth_chunk *c = compile(src, &e);
    tuser u = { 0 };
    moth_input in = { ctx, 0, 0 };
    moth_result res;
    uint64_t r, v;
    uint32_t k;

    checks++;
    if (c == 0) {
        fails++;
        printf("%s:%d: compile: %u:%u %s\n", __FILE__, line, e.line, e.col, e.what);
        return 0xbad;
    }
    if (top_run(c, &u, &r) != 0) {
        fails++;
        printf("%s:%d: top level faulted\n", __FILE__, line);
    }
    for (k = 0; k < u.nkept; k++) {
        if (moth_fn_run(u.fn[k], &in, &res) != 0) {
            fails++;
            printf("%s:%d: function %u faulted\n", __FILE__, line, k);
        }
    }
    *nprogs = moth_chunk_nprogs(c);
    *cap = moth_chunk_cap_size(c, 1);
    v = value_of(c, name);
    release(c);
    return v;
}

/* A literal reads a let of the code around it as the host function took it
   (L6): a constant where that code knows one, the name of a loop in an
   unrolled copy; else from the block the host keeps for it. */
static void test_capture(void)
{
    static const char nine[] =
        "global cp9: u64\nlet a = 1\nlet b = 2\nlet c = 3\nlet d = 4\nlet f = 5\nlet g = 6\n"
        "let h = 7\nlet i = 8\nlet j = 9\n"
        "host.later(1, fn(e) { cp9 = a + b + c + d + f + g + h + i + j })";
    trec ctx = { 0 };
    moth_lang_fault lf;
    moth_lang_error e;
    moth_chunk *c;
    moth_exec x;
    tuser u = { 0 };
    uint32_t np, cap;
    uint64_t v, r;

    ctx.x = 2;
    /* read as a let is, and with the context */
    CHECK_EQ(ctx_run("global cp1: u64\nlet a = 5\nhost.later(1, fn(e) { cp1 = a + e.x })",
                     &ctx, "cp1", &v, &lf, __LINE__), 0);
    CHECK_EQ(v, 7);
    /* the value when the host function took it, not one written after */
    CHECK_EQ(ctx_run("global cp2: u64\nlet a = 1\nhost.later(1, fn(e) { cp2 = a })\na = 9",
                     &ctx, "cp2", &v, &lf, __LINE__), 0);
    CHECK_EQ(v, 1);

    /* a loop of three: each function its own value, however the loop compiles.
       Unrolled, the name is a constant in each of three programs, and no block */
    CHECK_EQ(takes_run("global cp3: u64\nfor i in 0..3 max 3 { host.later(i, fn(e) { cp3 += 1 << (8 * i) }) }",
                       &ctx, "cp3", &np, &cap, __LINE__), 0x010101);
    CHECK_EQ(np, 4);
    CHECK_EQ(cap, 0);
    /* repeated by the VM: one program, three blocks */
    CHECK_EQ(takes_run("global cp4: u64\nlet n = 3\n"
                       "for i in 0..n max 100 { host.later(i, fn(e) { cp4 += 1 << (8 * i) }) }",
                       &ctx, "cp4", &np, &cap, __LINE__), 0x010101);
    CHECK_EQ(np, 2);
    CHECK_EQ(cap, 8);
    /* a let inside the loop is in the block either way */
    CHECK_EQ(takes_run("global cp5: u64\nfor i in 0..3 max 3 { let j = i + 1\n host.later(i, fn(e) { cp5 += j }) }",
                       &ctx, "cp5", &np, &cap, __LINE__), 6);
    CHECK_EQ(cap, 8);
    CHECK_EQ(takes_run("global cp6: u64\nlet n = 3\n"
                       "for i in 0..n max 100 { let j = i + 1\n host.later(i, fn(e) { cp6 += j }) }",
                       &ctx, "cp6", &np, &cap, __LINE__), 6);

    /* each type it takes; a name read twice is one value of the block */
    CHECK_EQ(takes_run("global cp7: u64\nlet h = host.idle(fn() { })\nlet h2 = h\nlet s = -3\nlet b = true\n"
                       "host.later(1, fn(e) { if b && s < 0 && h == h2 && s + s == -6 { cp7 = 5 } })",
                       &ctx, "cp7", &np, &cap, __LINE__), 5);
    /* a let of the function's own hides one around it */
    CHECK_EQ(takes_run("global cp8: u64\nlet a = 1\nhost.later(1, fn(e) { let a = 2\n cp8 = a })",
                       &ctx, "cp8", &np, &cap, __LINE__), 2);
    CHECK_EQ(cap, 0);
    /* eight names fit, and a ninth does not, however the loop around compiles */
    CHECK_EQ(takes_run("global cp10: u64\nlet a = 1\nlet b = 2\nlet c = 3\nlet d = 4\nlet f = 5\n"
                       "let g = 6\nlet h = 7\nlet i = 8\n"
                       "host.later(1, fn(e) { cp10 = a + b + c + d + f + g + h + i })",
                       &ctx, "cp10", &np, &cap, __LINE__), 36);
    CHECK_EQ(cap, 64);
    REFUSE(nine, 11, 61, "at most 8 names");
    REFUSE("let a = 1\nlet b = 2\nlet c = 3\nlet d = 4\nlet f = 5\nlet g = 6\nlet h = 7\nlet j = 8\n"
           "for i in 0..2 max 2 { host.later(1, fn(e) { let t = a + b + c + d + f + g + h + j + i }) }",
           9, 85, "at most 8 names");
    CHECK_EQ(takes_run("global cp12: u64\nlet a = 1\nlet b = 2\nlet c = 3\nlet d = 4\nlet f = 5\n"
                       "let g = 6\nlet h = 7\n"
                       "for i in 0..2 max 2 { host.later(1, fn(e) { cp12 += a + b + c + d + f + g + h + i }) }",
                       &ctx, "cp12", &np, &cap, __LINE__), 2 * 28 + 1);
    CHECK_EQ(np, 3);
    CHECK_EQ(cap, 56);
    /* the block is on the function's stack with its lets: one value fills the
       512 bytes, and a second is past them, refused at the function */
    CHECK_EQ(takes_run("global cp13: u64\nlet a = 5\n"
                       "host.later(1, fn(e) { let s: u64[32]\nlet t: u64[31]\nt[30] = a\ncp13 = t[30] + s[0] })",
                       &ctx, "cp13", &np, &cap, __LINE__), 5);
    CHECK_EQ(cap, 8);
    REFUSE("global cp14: u64\nlet a = 5\nlet b = 6\n"
           "host.later(1, fn(e) { let s: u64[32]\nlet t: u64[31]\nt[30] = a\ncp14 = t[30] + b })",
           4, 15, "512-byte stack");

    /* run with no block, a function that has one ends before its first
       step; kept, it runs with the copy moth_fn_keep made */
    c = compile("global cp11: u64\nlet a = 1\nhost.later(1, fn(e) { cp11 = a })", &e);
    CHECK(c != 0);
    if (c != 0) {
        moth_input in = { &ctx, 0, 0 };
        moth_result res;

        CHECK_EQ(top_run(c, &u, &r), 0);
        memset(&x, 0, sizeof(x));
        x.prog = moth_chunk_prog(c, 1);
        x.ctx = &ctx;
        CHECK_EQ(moth_run(&x, &r), -MOTH_FAULT_ADDR);
        CHECK_EQ(x.steps, 0);
        CHECK_EQ(moth_fn_run(u.fn[0], &in, &res), 0);
        CHECK_EQ(value_of(c, "cp11"), 1);
        release(c);
    }

    REFUSE("let a = 1\nhost.later(1, fn(e) { a = 2 })", 2, 23, "cannot write a let");
    REFUSE("let a: u64[2]\nhost.later(1, fn(e) { let t = a[0] })", 2, 31, "not an array");
}

/* What a name means is the first scope that has it, as they nest: the
   context, this code's lets, the lets of the code around it, the state, the
   provider's constants; and last a context out of sight. Read, written, given
   to swap or cas or starts, or with a dot, a name means the same. */
static void test_names(void)
{
    /* a let of the code around a host's function hides the state's name there:
       read as what the function captured, not written, not swapped */
    REFUSE("global nm1: u64\nlet nm1 = 1\nhost.idle(fn() { nm1 += 1 })", 3, 18, "cannot write a let");
    REFUSE("global nm1: u64\nlet nm1 = 1\nhost.idle(fn() { nm1 = 2 })", 3, 18, "cannot write a let");
    REFUSE("global nm1: u64\nlet nm1 = 1\nhost.idle(fn() { let t = swap(nm1, 2) })", 3, 31, "cannot write a let");
    REFUSE("global nm1: u64\nhost.idle(fn() { let nm1 = 1\nlet t = cas(nm1, 1, 2) })", 3, 13,
           "the first argument is a global");

    /* the context of the function it is called inside, out of sight however named */
    REFUSE("fn f() -> u64 { return e }\nhost.later(1, fn(e) { let t = f() })", 1, 24, "does not see the context");
    REFUSE("fn f() { e = 1 }\nhost.later(1, fn(e) { f() })", 1, 10, "does not see the context");
    REFUSE("fn f() { e += 1 }\nhost.later(1, fn(e) { f() })", 1, 10, "does not see the context");
    REFUSE("fn f() { e.x = 1 }\nhost.later(1, fn(e) { f() })", 1, 10, "does not see the context");
    REFUSE("fn f() -> u64 { return e.v(0) }\nhost.later(1, fn(e) { let t = f() })", 1, 24, "does not see the context");
    REFUSE("fn f() -> bool { return starts(e, \"a\") }\nhost.later(1, fn(e) { let t = f() })", 1, 32,
           "does not see the context");
}

/* A named function sees no let around its call, however deep: called
   inside a host's function, it reads the state's name as at top level. */
static void test_named_scope(void)
{
    trec ctx;
    moth_lang_fault lf;
    uint64_t v;

    memset(&ctx, 0, sizeof(ctx));
    CHECK_EQ(ctx_run("global nm2 = 7\nglobal nm3: u64\nlet nm2 = 1\nfn f() -> u64 { return nm2 }\n"
                     "host.later(1, fn(e) { nm3 += f() })", &ctx, "nm3", &v, &lf, __LINE__), 0);
    CHECK_EQ(v, 7);
    CHECK_EQ(ctx_run("global nm4 = 7\nglobal nm5: u64\nlet nm4 = 1\n"
                     "fn f() -> u64 { let s = 0\nfor i in 0..2 max 2 { s += nm4 }\nreturn s }\n"
                     "host.later(1, fn(e) { nm5 += f() })", &ctx, "nm5", &v, &lf, __LINE__), 0);
    CHECK_EQ(v, 14);                            /* not inlined: compiled for the program, the same */
    REFUSE("let z = 1\nfn f() -> u64 { return z }\nhost.idle(fn() { let t = f() })", 2, 24, "no such name");
}

/* An indexed field of the context: a constant index is an offset, one that is
   a value is tested against the count when it runs, as a[i] is. */
static void test_ctx_index(void)
{
    trec ctx;
    moth_lang_fault lf;
    uint64_t v;

    memset(&ctx, 0, sizeof(ctx));
    ctx.v[0] = 5; ctx.v[1] = 6; ctx.v[2] = 7; ctx.v[3] = 8; ctx.v[4] = 9; ctx.v[5] = 10;

    /* a value: the field's element, or past the count, a fault; negative is past it */
    ctx.x = 2;
    CHECK_EQ(ctx_run("global cx1: u64\nhost.later(1, fn(e) { cx1 = e.v(e.x) })", &ctx, "cx1", &v, &lf, __LINE__), 0);
    CHECK_EQ(v, 7);
    ctx.x = 6;
    CHECK(ctx_run("global cx1: u64\nhost.later(1, fn(e) { cx1 = e.v(e.x) })", &ctx, "cx1", &v, &lf, __LINE__) < 0);
    CHECK_EQ(lf, MOTH_LANG_RANGE);
    ctx.x = (uint64_t)-1;
    CHECK(ctx_run("global cx1: u64\nhost.later(1, fn(e) { cx1 = e.v(e.x) })", &ctx, "cx1", &v, &lf, __LINE__) < 0);
    CHECK_EQ(lf, MOTH_LANG_RANGE);

    /* a loop the VM repeats, its name a value */
    ctx.x = 4;
    CHECK_EQ(ctx_run("global cx2: u64\nhost.later(1, fn(e) {\nfor i in 0..e.x max 300 { cx2 += e.v(i) } })",
                     &ctx, "cx2", &v, &lf, __LINE__), 0);
    CHECK_EQ(v, 5 + 6 + 7 + 8);
    ctx.x = 9;
    CHECK(ctx_run("global cx3: u64\nhost.later(1, fn(e) {\nfor i in 0..e.x max 300 { cx3 += e.v(i) } })",
                  &ctx, "cx3", &v, &lf, __LINE__) < 0);
    CHECK_EQ(lf, MOTH_LANG_RANGE);
    CHECK_EQ(v, 5 + 6 + 7 + 8 + 9 + 10);   /* what it added before stays */

    /* unrolled, a copy's constant past the count: stepped over, or a fault where it runs */
    CHECK_EQ(ctx_run("global cx4: u64\nhost.later(1, fn(e) {\nfor i in 0..8 max 8 { if i < 6 { cx4 += e.v(i) } } })",
                     &ctx, "cx4", &v, &lf, __LINE__), 0);
    CHECK_EQ(v, 5 + 6 + 7 + 8 + 9 + 10);
    CHECK(ctx_run("global cx5: u64\nhost.later(1, fn(e) {\nfor i in 0..8 max 8 { cx5 += e.v(i) } })",
                  &ctx, "cx5", &v, &lf, __LINE__) < 0);
    CHECK_EQ(lf, MOTH_LANG_RANGE);
    CHECK_EQ(v, 5 + 6 + 7 + 8 + 9 + 10);

    /* a constant written past the count, and an index that is no integer */
    REFUSE("host.later(1, fn(e) { let y = e.v(0 - 1) })", 1, 32, "outside the field's count");
    REFUSE("host.later(1, fn(e) { let y = e.v(true) })", 1, 35, "an index is an integer");
}

/* A loop, unrolled: `max` bounds it, `else` catches the bound. */
/* A field is read as the host's record holds it: its width at its offset,
   at any alignment, widened as its sign says, and turned from big-endian
   when it is stored so. One that does not lie inside the record is refused
   where it is read. */
static void net_rec(uint8_t r[40])
{
    int32_t s32 = -100000;
    uint32_t u32 = 0xdeadbeef, end = 0x01020304;
    int16_t s16 = -300;
    uint16_t w[3] = { 7, 0xfffe, 9 };

    memset(r, 0, 40);
    r[0] = 0xf0;
    r[1] = 0x80;                                /* -128 */
    r[2] = 0x1f; r[3] = 0x90;                   /* 8080, in network order */
    memcpy(r + 4, &s16, 2);
    memcpy(r + 6, w, 6);
    memcpy(r + 12, &s32, 4);
    memcpy(r + 17, &u32, 4);
    r[21] = 0xff; r[22] = 0xff; r[23] = 0xff; r[24] = 0xfe;    /* -2, big-endian */
    r[25] = 0x01; r[26] = 0x02; r[32] = 0x08;   /* 0x0102000000000008 */
    r[33] = 0xff; r[34] = 0x01; r[35] = 0x80;
    memcpy(r + 36, &end, 4);
}

static void test_ctx_widths(void)
{
    uint8_t r[40];
    moth_lang_fault lf;
    uint64_t v;

    net_rec(r);

#define NET(f) "global " f "\nhost.net(1, fn(p) { "
    CHECK_EQ(ctx_run(NET("nw1: u64") "nw1 = p.u8 })", r, "nw1", &v, &lf, __LINE__), 0);
    CHECK_EQ(v, 0xf0);
    CHECK_EQ(ctx_run(NET("nw2: s64") "nw2 = p.s8 })", r, "nw2", &v, &lf, __LINE__), 0);
    CHECK_EQ(v, (uint64_t)-128);
    CHECK_EQ(ctx_run(NET("nw3: u64") "nw3 = p.port })", r, "nw3", &v, &lf, __LINE__), 0);
    CHECK_EQ(v, 8080);
    CHECK_EQ(ctx_run(NET("nw4: s64") "nw4 = p.s16 })", r, "nw4", &v, &lf, __LINE__), 0);
    CHECK_EQ(v, (uint64_t)-300);
    CHECK_EQ(ctx_run(NET("nw5: s64") "nw5 = p.s32 })", r, "nw5", &v, &lf, __LINE__), 0);
    CHECK_EQ(v, (uint64_t)-100000);
    CHECK_EQ(ctx_run(NET("nw6: u64") "nw6 = p.u32 })", r, "nw6", &v, &lf, __LINE__), 0);
    CHECK_EQ(v, 0xdeadbeef);
    CHECK_EQ(ctx_run(NET("nw7: s64") "nw7 = p.b32 })", r, "nw7", &v, &lf, __LINE__), 0);
    CHECK_EQ(v, (uint64_t)-2);
    CHECK_EQ(ctx_run(NET("nw8: u64") "nw8 = p.b64 })", r, "nw8", &v, &lf, __LINE__), 0);
    CHECK_EQ(v, 0x0102000000000008ULL);
    CHECK_EQ(ctx_run(NET("nw9: u64") "nw9 = p.end })", r, "nw9", &v, &lf, __LINE__), 0);
    CHECK_EQ(v, 0x01020304);

    /* the sign is the field's: an s* field compares below 0, a u* one does not */
    CHECK_EQ(ctx_run(NET("nwa: u64") "if p.s8 < 0 && p.b32 < 0 && p.u8 > 0 { nwa = 1 } })", r, "nwa", &v, &lf, __LINE__), 0);
    CHECK_EQ(v, 1);

    /* indexed: a width apart, by a constant and by a value, past the count a fault */
    CHECK_EQ(ctx_run(NET("nwb: u64") "nwb = p.w(0) + p.w(1) + p.w(2) })", r, "nwb", &v, &lf, __LINE__), 0);
    CHECK_EQ(v, 7 + 0xfffe + 9);
    CHECK(ctx_run(NET("nwc: u64") "for i in 0..p.u8 max 4 { nwc += p.w(i) } })", r, "nwc", &v, &lf, __LINE__) < 0);
    CHECK_EQ(lf, MOTH_LANG_RANGE);
    CHECK_EQ(v, 7 + 0xfffe + 9);                /* what it added before stays */
    CHECK_EQ(ctx_run(NET("nwd: s64") "for i in 0..u64(p.bs(1)) + 2 max 3 { nwd += p.bs(i) } })", r, "nwd", &v, &lf, __LINE__), 0);
    CHECK_EQ(v, (uint64_t)(-1 + 1 - 128));
    CHECK_EQ(ctx_run(NET("nwe: s64") "for i in 0..3 max 3 { nwe += p.bs(i) } })", r, "nwe", &v, &lf, __LINE__), 0);
    CHECK_EQ(v, (uint64_t)(-1 + 1 - 128));
#undef NET

    /* a field the host laid past its record, or gave a type no field has */
    REFUSE("host.net(1, fn(p) { let y = p.past })", 1, 30, "past its context's size");
    REFUSE("host.net(1, fn(p) { let y = p.wpast(0) })", 1, 30, "past its context's size");
    REFUSE("host.net(1, fn(p) { let y = p.bad })", 1, 30, "a type no field has");
}

/* Compiles `src`, runs its top level and then program 1 on `ctx`, with the
   block the host kept for it: its answer into *answer, and into *pass whether
   `ctx` passes the program's `when`, as moth_when_pass tests it bound to that
   block. A run the tests would skip answers 0, faults nowhere and leaves the
   global `name` as it was (L14); the tests not bound pass whatever they do. */
static int when_run(const char *src, const void *ctx, const char *name, uint64_t *answer, int *pass,
                    int line)
{
    moth_lang_error e;
    moth_chunk *c = compile(src, &e);
    const moth_test *t, *bt;
    tuser u = { 0 };
    moth_input in = { ctx, 0, 0 };
    moth_result res;
    uint64_t before = 0;
    uint32_t n, bn;
    int rc;

    *answer = 0xbad;
    *pass = -1;
    checks++;
    if (c == 0) {
        fails++;
        printf("%s:%d: compile: %u:%u %s\n", __FILE__, line, e.line, e.col, e.what);
        return -1000;
    }
    CHECK_EQ(top_run(c, &u, answer), 0);
    CHECK_EQ(u.nkept, 1);
    if (u.nkept == 0) {
        release(c);
        return -1000;
    }
    t = moth_chunk_when(c, 1, &n);
    CHECK(n <= 16);
    bt = moth_fn_when(u.fn[0], &bn);
    CHECK_EQ(bn, n);
    *pass = moth_when_pass(bt, n, ctx);
    if (*pass && !moth_when_pass(t, n, ctx)) {
        fails++;
        printf("%s:%d: the tests not bound fail where bound they pass\n", __FILE__, line);
    }
    if (name != 0)
        before = value_of(c, name);
    rc = moth_fn_run(u.fn[0], &in, &res);
    *answer = res.answer;
    CHECK(res.steps <= moth_chunk_prog(c, 1)->cost);
    if (!*pass && (rc != 0 || *answer != 0 || (name != 0 && value_of(c, name) != before))) {
        fails++;
        printf("%s:%d: a run its when skips ran to %d, answered %llu, or changed %s\n", __FILE__, line,
               rc, (unsigned long long)*answer, name ? name : "nothing");
    }
    release(c);
    return rc;
}

/* A function that answers 1 when it runs past its `when`: it answers `want`,
   and the host's test agrees. */
#define WHEN(src, ctx, want) do {                                       \
        uint64_t wans_;                                                 \
        int wpass_;                                                     \
        CHECK_EQ(when_run((src), (ctx), 0, &wans_, &wpass_, __LINE__), 0); \
        CHECK_EQ(wans_, (want));                                        \
        CHECK_EQ(wpass_, (want) != 0);                                  \
    } while (0)

/* The same, for a when whose clauses do not all fit the host's 16 tests:
   it answers `want`, and the host's test passes it when it does, and may
   when it does not. `host` is what the host's test says, or -1 for either. */
#define WHEN_SOME(src, ctx, want, host) do {                            \
        uint64_t wans_;                                                 \
        int wpass_;                                                     \
        CHECK_EQ(when_run((src), (ctx), 0, &wans_, &wpass_, __LINE__), 0); \
        CHECK_EQ(wans_, (want));                                        \
        if ((want) != 0 || (host) >= 0)                                 \
            CHECK_EQ(wpass_, (want) != 0 ? 1 : (host));                 \
    } while (0)

/* A literal's `when`: the program's first test, and the same test as data
   the host may run before it. A run that fails it answers 0 and changes
   nothing, so the two agree; what may be in it is what a host can test. */
static void test_when(void)
{
    trec t, t9;
    uint8_t r[40];
    moth_lang_error e;
    moth_lang_fault lf;
    moth_chunk *c;
    const moth_test *w;
    uint64_t v, a;
    uint32_t n;
    int p;
    char many[1024];

    memset(&t, 0, sizeof(t));
    t.x = 3;
    t.v[0] = 0xffffff9c;                        /* a 32-bit -100 in the low half */
    t.v[1] = 20;
    t.v[2] = 7;
    t.s = -5;
    t9 = t;
    t9.x = 9;
    t9.s = -5000000000LL;
    net_rec(r);

#define L(cond) "host.later(1, fn(e) when " cond " { return 1 })"
    /* a field and a constant, either way round, signed as a body compares */
    WHEN(L("e.x == 3"), &t, 1);
    WHEN(L("e.x == 3"), &t9, 0);
    WHEN(L("3 == e.x"), &t, 1);
    WHEN(L("e.x != 3"), &t, 0);
    WHEN(L("e.s < 0"), &t, 1);
    WHEN(L("0 > e.s"), &t, 1);
    WHEN(L("e.x > -1"), &t, 0);                 /* unsigned: -1 is the largest */
    WHEN(L("e.s > -6 && e.s <= -5"), &t, 1);
    WHEN(L("e.s >= -4"), &t, 0);
    WHEN(L("e.s == BIG"), &t9, 1);              /* a constant of 64 bits */
    WHEN(L("e.s == BIG"), &t, 0);
    WHEN(L("e.x == K - 53"), &t, 1);            /* an expression of constants folds */
    WHEN(L("e.x == 1 + 2"), &t, 1);

    /* clauses, and tests joined by || in one */
    WHEN(L("(e.x == 1 || e.x == 3) && e.v(1) > 10"), &t, 1);
    WHEN(L("(e.x == 1 || e.x == 2) && e.v(1) > 10"), &t, 0);
    WHEN(L("(e.x == 1 || e.x == 3) && e.v(1) > 30"), &t, 0);
    WHEN(L("e.x == 1 || e.v(2) == 7"), &t, 1);
    WHEN(L("e.x == 1 || e.v(2) == 8"), &t, 0);
    WHEN(L("(e.x == 3 || e.x == 9) && (e.s == -5 || e.s == BIG)"), &t9, 1);

    /* in any nesting: || around &&, and ! over a test or a group, which
       turns each test it reaches to its opposite */
    WHEN(L("e.x == 1 || e.x == 3 && e.s == -5"), &t, 1);
    WHEN(L("e.x == 1 || e.x == 3 && e.s == 4"), &t, 0);
    WHEN(L("e.x == 3 && e.s == 4 || e.v(2) == 7"), &t, 1);
    WHEN(L("(e.x == 1 && e.s < 0) || (e.x == 3 && e.v(1) > 30)"), &t, 0);
    WHEN(L("(e.x == 1 && e.s < 0) || (e.x == 3 && (e.v(1) > 30 || e.v(2) == 7))"), &t, 1);
    WHEN(L("!(e.x == 1)"), &t, 1);
    WHEN(L("!(e.x == 3)"), &t, 0);
    WHEN(L("!(e.x == 1 || e.s < 0)"), &t, 0);
    WHEN(L("!(e.x > 5 && e.s < 0)"), &t, 1);
    WHEN(L("!!(e.s <= -5)"), &t, 1);
    WHEN(L("!(e.x & 2 != 0) || !(s32(e.v(0)) >= -100)"), &t, 0);
    WHEN(L("e.x == 3 || !(e.x == 3)"), &t, 1);  /* always: the host is given no test */
    WHEN(L("e.x == 3 || !(e.x == 3)"), &t9, 1);
    /* one field and one constant, other comparisons: other tests, and only
       the opposite is one test turned */
    WHEN(L("e.x == 7 || e.x <= 7"), &t, 1);
    WHEN(L("e.x == 7 || e.x > 7"), &t9, 1);
    WHEN(L("e.x == 7 || e.x != 7"), &t, 1);
    WHEN(L("e.x <= 7 || e.x > 7"), &t9, 1);
    WHEN(L("e.x < 3 || e.x == 3"), &t, 1);
    WHEN(L("e.x <= 3 && e.x >= 3 && e.x != 3"), &t, 0);
    c = compile(L("(e.x == 7 || e.x != 7) && (e.x <= 7 || e.x > 7) && e.x >= 7 && e.s < 0"), &e);
    CHECK(c != 0);
    if (c != 0) {
        w = moth_chunk_when(c, 1, &n);
        CHECK_EQ(n, 2);                         /* the two clauses that always hold, dropped */
        if (w != 0 && n == 2) {
            CHECK_EQ(w[0].cmp, MOTH_GE);
            CHECK_EQ(w[1].cmp, MOTH_LT | MOTH_SIGNED);
        }
        release(c);
    }

    /* more clauses than 16 tests hold: the host is given the fewest tests
       that fit, which every context that passes the when passes too */
    {
        static const char *dnf = L("(e.x == 1 && e.v(1) == 1 && e.v(2) == 1 && e.s == 1) || "
                                   "(e.x == 2 && e.v(1) == 2 && e.v(2) == 2 && e.s == 2) || "
                                   "(e.x == 3 && e.v(1) == 20 && e.v(2) == 7 && e.s == -5) || "
                                   "(e.x == 4 && e.v(1) == 4 && e.v(2) == 4 && e.s == 4)");
        trec t2 = t, t7 = t;

        t2.v[2] = 8;
        t7.x = 7;
        WHEN_SOME(dnf, &t, 1, 1);
        WHEN_SOME(dnf, &t2, 0, -1);
        WHEN_SOME(dnf, &t7, 0, 0);              /* no e.x of the four */
        c = compile(dnf, &e);
        CHECK(c != 0);
        if (c != 0) {
            w = moth_chunk_when(c, 1, &n);
            CHECK_EQ(n, 16);
            if (w != 0 && n == 16) {            /* first, the clause of the four e.x */
                for (v = 0; v < 4; v++) {
                    CHECK_EQ(w[v].off, 0);
                    CHECK_EQ(w[v].k, v + 1);
                    CHECK_EQ(w[v].cmp, v < 3 ? MOTH_EQ | MOTH_OR : MOTH_EQ);
                }
            }
            release(c);
        }
    }

    /* through a conversion, and masked */
    WHEN(L("s32(e.v(0)) == -100"), &t, 1);
    WHEN(L("e.v(0) == -100"), &t, 0);
    WHEN(L("u8(e.v(0)) == 0x9c"), &t, 1);
    WHEN(L("s8(e.v(0)) < 0"), &t, 1);
    WHEN(L("(e.x & 2) != 0"), &t, 1);
    WHEN(L("(e.x & 4) != 0"), &t, 0);
    WHEN(L("(4 & e.x) == 0"), &t, 1);
    WHEN(L("e.x & 2 != 0"), &t, 1);             /* & binds tighter than != */
    WHEN(L("e.x & 4 != 0"), &t, 0);
    WHEN(L("s8(e.v(0)) & 0xff == 0x9c && e.x & 3 == 3"), &t, 1);
    WHEN(L("(s8(e.v(0)) & 0xff) == 0x9c"), &t, 1);
    WHEN(L("(e.s & BIG) == BIG"), &t9, 1);      /* a mask of 64 bits */

    /* a field as the host's record holds it: narrow, signed, big-endian */
#define N(cond) "host.net(1, fn(p) when " cond " { return 1 })"
    WHEN(N("p.port == 8080 && p.s8 < 0"), r, 1);
    WHEN(N("p.port == 0x901f"), r, 0);
    WHEN(N("p.w(1) == 0xfffe && p.b32 == -2"), r, 1);
    WHEN(N("p.bs(2) == -128 && p.bs(0) < 0"), r, 1);
    WHEN(N("p.b64 == 0x0102000000000008"), r, 1);
    WHEN(N("s16(p.u32) == -16657"), r, 1);      /* 0xbeef */
    WHEN(N("p.s16 == -300 || p.u8 == 0"), r, 1);
#undef N

    /* a skipped run changes nothing; one that passes runs the body */
    CHECK_EQ(when_run("global wh1: u64\nhost.later(1, fn(e) when e.x == 9 { wh1 += 1 })", &t, "wh1",
                      &a, &p, __LINE__), 0);
    CHECK_EQ(p, 0);
    CHECK_EQ(ctx_run("global wh2: u64\nhost.later(1, fn(e) when e.x == 9 { wh2 += 1 })", &t9, "wh2",
                     &v, &lf, __LINE__), 0);
    CHECK_EQ(v, 1);

    /* the tests as the host reads them */
    c = compile(L("(e.x == 1 || e.v(2) < 7) && s32(e.s) >= -3 && (u16(e.v(1)) & 0xf0) == 0x20"), &e);
    CHECK(c != 0);
    if (c != 0) {
        w = moth_chunk_when(c, 1, &n);
        CHECK_EQ(n, 4);
        if (w != 0 && n == 4) {
            CHECK_EQ(w[0].off, 0);
            CHECK_EQ(w[0].type, MOTH_V_U64);
            CHECK_EQ(w[0].conv, 0);
            CHECK_EQ(w[0].cmp, MOTH_EQ | MOTH_OR);
            CHECK_EQ(w[0].mask, ~0ULL);
            CHECK_EQ(w[0].k, 1);
            CHECK_EQ(w[1].off, 24);
            CHECK_EQ(w[1].cmp, MOTH_LT);
            CHECK_EQ(w[1].k, 7);
            CHECK_EQ(w[2].off, 56);
            CHECK_EQ(w[2].type, MOTH_V_S64);
            CHECK_EQ(w[2].conv, MOTH_W_S32);
            CHECK_EQ(w[2].cmp, MOTH_GE | MOTH_SIGNED);
            CHECK_EQ(w[2].k, (uint64_t)-3);
            CHECK_EQ(w[3].off, 16);
            CHECK_EQ(w[3].conv, MOTH_W_U16);
            CHECK_EQ(w[3].cmp, MOTH_EQ);
            CHECK_EQ(w[3].mask, 0xf0);
            CHECK_EQ(w[3].k, 0x20);
        }
        CHECK(moth_chunk_when(c, 0, &n) == 0);
        CHECK_EQ(n, 0);
        CHECK(moth_chunk_when(c, 99, &n) == 0);
        CHECK_EQ(n, 0);
        release(c);
    }
    c = compile("host.later(1, fn(e) { return 1 })", &e);
    CHECK(c != 0);
    if (c != 0) {
        CHECK(moth_chunk_when(c, 1, &n) == 0);
        CHECK_EQ(n, 0);
        release(c);
    }
    CHECK_EQ(moth_when_pass(0, 0, &t), 1);      /* no tests: every context passes */

    /* the host's tests of a nesting: its clauses, a test under ! turned to
       its opposite, none that another implies, and none that always holds */
    c = compile(L("e.x == 1 || e.x == 3 && !(s32(e.s) < -3)"), &e);
    CHECK(c != 0);
    if (c != 0) {
        w = moth_chunk_when(c, 1, &n);
        CHECK_EQ(n, 4);
        if (w != 0 && n == 4) {
            CHECK_EQ(w[0].k, 1);
            CHECK_EQ(w[0].cmp, MOTH_EQ | MOTH_OR);
            CHECK_EQ(w[1].k, 3);
            CHECK_EQ(w[1].cmp, MOTH_EQ);
            CHECK_EQ(w[2].k, 1);
            CHECK_EQ(w[2].cmp, MOTH_EQ | MOTH_OR);
            CHECK_EQ(w[3].conv, MOTH_W_S32);
            CHECK_EQ(w[3].cmp, MOTH_GE | MOTH_SIGNED);
            CHECK_EQ(w[3].k, (uint64_t)-3);
        }
        release(c);
    }
    c = compile(L("e.x == 1 && (e.x == 1 || e.s == 2) && (e.s == 2 || !(e.s == 2))"), &e);
    CHECK(c != 0);
    if (c != 0) {
        w = moth_chunk_when(c, 1, &n);
        CHECK_EQ(n, 1);
        if (w != 0 && n == 1)
            CHECK_EQ(w[0].cmp, MOTH_EQ);
        release(c);
    }

    /* what a when may not be, and where it is said */
    REFUSE("fn wf(a: u64) when a > 1 { return 1 }", 1, 15, "a function with a name has no when");
    REFUSE("host.idle(fn() when 1 == 1 { })", 1, 21, "no context");
    REFUSE(L("e.x"), 1, 26, "compares a field of the context with a constant");
    REFUSE(L("!(e.x == 1 || e.x)"), 1, 40, "compares a field of the context with a constant");
    REFUSE("global wg1: u64\n" L("e.x == wg1"), 2, 33, "a constant");
    REFUSE(L("e.x == host.add3(1, 2, 3)"), 1, 33, "a constant");
    REFUSE(L("e.x == e.s"), 1, 33, "a constant");
    REFUSE("let wl1 = 3\n" L("e.x == wl1 + 1"), 2, 33, "not an expression of one: a let around");
    REFUSE("let wl1 = 3\n" L("e.x == -wl1"), 2, 33, "not an expression of one");
    REFUSE("let wl1 = 3\n" L("e.x & wl1 == 1"), 2, 32, "a constant");
    REFUSE("let wl1 = 3\n" L("e.v(wl1) == 1"), 2, 30, "by a constant index");
    REFUSE("let wl1 = true\n" L("e.x == wl1"), 2, 33, "not a bool or a handle");
    REFUSE("let wl1: u64[2]\n" L("e.x == wl1"), 2, 33, "not an array");
    REFUSE(L("e.v(9) == 1"), 1, 27, "outside the field's count");
    REFUSE(L("s32(e.v(0) & 0xff) == 1"), 1, 26, "compares a field of the context with a constant");
    REFUSE(L("e.x + 1 == 2"), 1, 26, "compares a field of the context with a constant");
    REFUSE(L("(e.x == 1) == true"), 1, 27, "compares a field of the context with a constant");
    REFUSE("let when = 1", 1, 5, "");
    strcpy(many, "host.later(1, fn(e) when e.x == 0");
    for (n = 1; n < 17; n++)
        sprintf(many + strlen(many), " || e.x == %u", n);
    strcat(many, " { return 1 })");
    REFUSE(many, 0, 0, "at most 16 tests");
#undef L
}

/* A field of u8 that takes an index, read whole: compared with a string by
   == and starts, in a body and in a when, where it is tests of words under
   a mask, none past the field. */
static void test_ctx_bytes(void)
{
    trec t;
    uint8_t *b = (uint8_t *)&t;
    moth_lang_error e;
    moth_chunk *c;
    const moth_test *w;
    uint64_t a;
    uint32_t n;
    int p;

    memset(&t, 0, sizeof(t));
    t.x = 3;
    memcpy(b + 8, "bash", 4);                   /* name, then zeros */
    memcpy(b + 24, "ab", 2);                    /* tag */
    memcpy(b + 44, "hello world!", 12);         /* label, whole */
    memcpy(b + 59, "abcde", 5);                 /* tail, whole */

#define L(cond) "host.later(1, fn(e) when " cond " { return 1 })"
    WHEN(L("e.name == \"bash\""), &t, 1);
    WHEN(L("e.name == \"bas\""), &t, 0);         /* a 0 follows it, and h is not one */
    WHEN(L("e.name == \"bashx\""), &t, 0);
    WHEN(L("\"bash\" == e.name"), &t, 1);
    WHEN(L("e.name != \"bash\""), &t, 0);
    WHEN(L("e.name != \"zsh\""), &t, 1);
    WHEN(L("starts(e.name, \"bas\")"), &t, 1);
    WHEN(L("starts(e.name, \"bat\")"), &t, 0);
    WHEN(L("starts(e.name, \"\")"), &t, 1);
    WHEN(L("!starts(e.name, \"ba\")"), &t, 0);
    WHEN(L("!(e.name == \"bash\") || e.x == 3"), &t, 1);
    WHEN(L("(e.name == \"sh\" || e.name == \"bash\") && e.x == 3"), &t, 1);
    WHEN(L("e.label == \"hello world!\""), &t, 1);   /* fills it: no 0 after */
    WHEN(L("e.label == \"hello world?\""), &t, 0);
    WHEN(L("starts(e.label, \"hello wo\")"), &t, 1);
    WHEN(L("starts(e.label, \"hello wox\")"), &t, 0);
    WHEN(L("e.tag == \"ab\""), &t, 1);
    WHEN(L("starts(e.tag, \"abc\")"), &t, 0);
    WHEN(L("e.tail == \"abcde\""), &t, 1);
    WHEN(L("e.tail == \"abcdf\""), &t, 0);
    WHEN(L("starts(e.tail, \"abc\")"), &t, 1);

    /* in a body, the same */
#define B(body) "host.later(1, fn(e) { " body " })"
    CHECK_EQ(when_run(B("if e.name == \"bash\" { return 1 }\nreturn 2"), &t, 0, &a, &p, __LINE__), 0);
    CHECK_EQ(a, 1);
    CHECK_EQ(when_run(B("if starts(e.label, \"hello\") && e.tail != \"abcdx\" { return 1 }\nreturn 2"),
                      &t, 0, &a, &p, __LINE__), 0);
    CHECK_EQ(a, 1);
    CHECK_EQ(when_run(B("if e.label == \"hello world\" { return 1 }\nreturn 2"), &t, 0, &a, &p, __LINE__), 0);
    CHECK_EQ(a, 2);
    CHECK_EQ(when_run(B("if starts(e.tag, \"a\") { return 1 }\nreturn 2"), &t, 0, &a, &p, __LINE__), 0);
    CHECK_EQ(a, 1);
#undef B

    /* the host's tests: a word under a mask, and the last word of a field
       that ends inside one, read where the field ends */
    c = compile(L("e.label == \"hello world!\" && e.name == \"bash\""), &e);
    CHECK(c != 0);
    if (c != 0) {
        w = moth_chunk_when(c, 1, &n);
        CHECK_EQ(n, 3);
        if (w != 0 && n == 3) {
            CHECK_EQ(w[0].off, 44);
            CHECK_EQ(w[0].type, MOTH_V_U64);
            CHECK_EQ(w[0].mask, ~0ULL);
            CHECK_EQ(w[0].k, 0x6f77206f6c6c6568ULL);     /* "hello wo" */
            CHECK_EQ(w[1].off, 48);
            CHECK_EQ(w[1].mask, 0xffffffff00000000ULL);
            CHECK_EQ(w[1].k, 0x21646c7200000000ULL);     /* "rld!" in the top half */
            CHECK_EQ(w[2].off, 8);
            CHECK_EQ(w[2].mask, 0xffffffffffULL);        /* "bash" and its 0 */
            CHECK_EQ(w[2].k, 0x68736162ULL);
            CHECK_EQ(w[2].cmp, MOTH_EQ);
        }
        release(c);
    }
    c = compile(L("e.tail != \"abcde\""), &e);         /* one clause: some piece differs */
    CHECK(c != 0);
    if (c != 0) {
        w = moth_chunk_when(c, 1, &n);
        CHECK_EQ(n, 2);
        if (w != 0 && n == 2) {
            CHECK_EQ(w[0].off, 59);
            CHECK_EQ(w[0].type, MOTH_W_U32);
            CHECK_EQ(w[0].cmp, MOTH_NE | MOTH_OR);
            CHECK_EQ(w[1].off, 63);
            CHECK_EQ(w[1].type, MOTH_W_U8);
            CHECK_EQ(w[1].cmp, MOTH_NE);
        }
        release(c);
    }

    /* what is not one */
    REFUSE(L("e.x8 == \"a\""), 1, 27, "a field of u8 that takes an index");
    REFUSE(L("e.v == \"a\""), 1, 27, "a field of u8 that takes an index");
    REFUSE(L("e.tag == \"abcdef\""), 1, 35, "a string longer than the array");
    REFUSE(("let lb: u8[4] = \"abc\"\nhost.later(1, fn(e) when lb == \"abc\" { return 1 })"),
           2, 26, "a when compares a string with a field of the context");
    REFUSE("host.later(1, fn(e) { return e.name })", 1, 31, "this field takes an index");
#undef L
}

/* A test of a u64 field of trec: off, cmp, k, and MOTH_OR when it is not
   its clause's last. */
static moth_test hook_t(uint16_t off, uint8_t cmp, uint64_t k)
{
    moth_test t;

    memset(&t, 0, sizeof(t));
    t.off = off;
    t.type = (cmp & MOTH_SIGNED) ? MOTH_V_S64 : MOTH_V_U64;
    t.cmp = cmp;
    t.mask = ~0ULL;
    t.k = k;
    return t;
}

/* The functions on one event, indexed by a clause of == on one field: an
   event finds just the entries moth_when_pass passes, in their order. */
/* A when that compares a field with a name the literal captured: a constant
   in an unrolled copy that knows it, else a test of MOTH_CAP that passes
   every context until moth_when_bind gives it the value the host function
   took; a host index tests it on every event until then. */
static uint32_t insns_of(const char *src, int line);

/* `e in [a, b, c]`: e == a || e == b || e == c, with e worked out once,
   the values tested in order until one is e; in a when, the host's tests
   are those of the ||s. */
static void test_in(void)
{
    trec t, t9;
    moth_lang_error e;
    moth_chunk *c;
    const moth_test *w;
    uint32_t n;

    EVAL("let x = 3\nreturn x in [1, 3, 5]", 1);
    EVAL("let x = 4\nreturn x in [1, 3, 5]", 0);
    EVAL("let x = 4\nreturn !(x in [1, 3, 5])", 1);
    EVAL("return 3 in [1, 3]", 1);
    EVAL("let t = 0\nfor i in 0..8 max 8 { if i in [1, 2, 6] { t += 1 } }\nreturn t", 3);
    EVAL("let t = 0\nlet u = 0\nfor i in 0..8 max 8 { if i in [1, 2, 6] { t += 1 }\n"
         "u += u * 3 + u * 5 + u * 7 + u * 11 + u * 13 + u * 17 + u * 19 + u * 23\n"
         "u += u * 3 + u * 5 + u * 7 + u * 11 + u * 13 + u * 17 + u * 19 + u * 23\n"
         "u += u * 3 + u * 5 + u * 7 + u * 11 + u * 13 + u * 17 + u * 19 + u * 23\n"
         "u += u * 3 + u * 5 + u * 7 + u * 11 + u * 13 + u * 17 + u * 19 + u * 23\n}\nreturn t", 3);
    /* a string's array, compared as == compares it */
    EVAL("let b: u8[4] = \"PUT\"\nreturn b in [\"GET\", \"PUT\"]", 1);
    EVAL("let b: u8[4] = \"PUX\"\nreturn b in [\"GET\", \"PUT\"]", 0);
    /* the same as == in a comparison, below & and above && */
    EVAL("let x = 6\nreturn x & 3 in [2] && x in [5, 6]", 1);
    EVAL("let x = 6\nreturn x in [6] == true", 1);
    /* e worked out once: a function that counts its calls is called once */
    EVAL("global ic1: u64\nfn bump() -> u64 { ic1 += 1\nreturn ic1 + 10 }\nlet r = 0\nif bump() in [1, 2, 11] { r = 1 }\n"
         "return ic1 * 10 + r", 11);
    EVAL("global ic2: u64\nfn bump2() -> u64 { ic2 += 1\nreturn ic2 }\nlet r = 0\nif bump2() in [5, 6, 7] { r = 1 }\n"
         "return ic2 * 10 + r", 10);
    /* the values in order, until one is e: one past it is not worked out */
    EVAL("global ic3: u64\nfn bump3() -> u64 { ic3 += 1\nreturn ic3 }\nlet x = 2\nlet r = x in [2, bump3()]\n"
         "return ic3", 0);
    /* the state's value, read once */
    EVAL("global ig1: u64\nig1 = 5\nreturn ig1 in [4, 5]", 1);
    /* a list as long as one may be, the ||s balanced */
    {
        char src[2048], *p = src;
        uint32_t i;

        p += sprintf(p, "let x = 255\nreturn x in [");
        for (i = 0; i < 256; i++)
            p += sprintf(p, "%s%u", i ? ", " : "", i);
        sprintf(p, "]");
        EVAL(src, 1);
    }

    /* where e reads the same each time, the code is that of the ||s */
    CHECK_EQ(insns_of("let x = 2\nlet t = 0\nif x in [1, 5, 9] { t = 1 }\nreturn t", __LINE__),
             insns_of("let x = 2\nlet t = 0\nif x == 1 || x == 5 || x == 9 { t = 1 }\nreturn t", __LINE__));
    CHECK_EQ(insns_of("let x = 2\nlet t = 0\nif !(x in [1, 5, 9]) { t = 1 }\nreturn t", __LINE__),
             insns_of("let x = 2\nlet t = 0\nif !(x == 1 || x == 5 || x == 9) { t = 1 }\nreturn t", __LINE__));
    CHECK_EQ(insns_of("let x = 2\nreturn x in [1, 5, 9, 11]", __LINE__),
             insns_of("let x = 2\nreturn x == 1 || x == 5 || x == 9 || x == 11", __LINE__));
    /* and where it does not, no more than the ||s that work it out again */
    CHECK(insns_of("let x = 2\nreturn x * 3 in [1, 5, 7, 9, 11]", __LINE__) <
          insns_of("let x = 2\nreturn x * 3 == 1 || x * 3 == 5 || x * 3 == 7 || x * 3 == 9 || x * 3 == 11", __LINE__));
    REFUSE("let x = 2\nreturn x in 2", 2, 13, "in takes a list: x in [a, b]");
    REFUSE("let x = 2\nlet a = [2]\nreturn x in a", 3, 13, "in takes a list");
    REFUSE("let x = 2\nreturn x in [1, true]", 2, 17, "do not compare");

    /* in a when: the host's tests are those of the ||s */
    memset(&t, 0, sizeof(t));
    t.x = 3;
    t.s = -5;
    t9 = t;
    t9.x = 9;
#define L(cond) "host.later(1, fn(e) when " cond " { return 1 })"
    WHEN(L("e.x in [1, 3, 5]"), &t, 1);
    WHEN(L("e.x in [1, 3, 5]"), &t9, 0);
    WHEN(L("!(e.x in [1, 3, 5])"), &t9, 1);
    WHEN(L("e.x in [9] && e.s in [-5, 5]"), &t9, 1);
    c = compile(L("e.x in [1, 3, 5]"), &e);
    CHECK(c != 0);
    if (c != 0) {
        w = moth_chunk_when(c, 1, &n);
        CHECK_EQ(n, 3);
        if (w != 0 && n == 3) {
            CHECK_EQ(w[0].k, 1);
            CHECK_EQ(w[1].k, 3);
            CHECK_EQ(w[2].k, 5);
        }
        release(c);
    }
#undef L
}

static void test_when_capture(void)
{
    static const char two[] = "let a = -1\nlet p = 3\n"
                              "host.later(1, fn(e) when e.s < a && e.x == p { return 1 })";
    trec t, t9;
    moth_test b[2], ht[2];
    moth_hook_entry ent[2];
    void *got[2];
    moth_hook *h;
    moth_lang_error e;
    moth_chunk *c;
    const moth_test *w;
    uint64_t blk[2] = { (uint64_t)-6, 9 };
    uint32_t n, np, cap, i;

    memset(&t, 0, sizeof(t));
    t.x = 3;
    t.s = -5;
    t9 = t;
    t9.x = 9;
    t9.s = -7;

#define L(cond) "host.later(1, fn(e) when " cond " { return 1 })"
    WHEN("let wp1 = 3\n" L("e.x == wp1"), &t, 1);
    WHEN("let wp1 = 3\n" L("e.x == wp1"), &t9, 0);
    WHEN("let wp1 = 3\n" L("wp1 == e.x"), &t, 1);
    WHEN("let wp1 = -1\n" L("e.s < wp1"), &t, 1);         /* signed as the let is */
    WHEN("let wp1 = -6\n" L("e.s < wp1"), &t, 0);
    WHEN("let wp1 = 9\n" L("e.x == wp1 || e.x == 3"), &t, 1);
    WHEN("let wp1 = 9\n" L("!(e.x == wp1) && e.x != 9"), &t, 1);
    WHEN("let wp1 = 9\n" L("!(e.x == wp1)"), &t9, 0);
    /* the value the host function took, not one written after */
    WHEN("let wp1 = 3\n" L("e.x == wp1") "\nwp1 = 9", &t, 1);
    WHEN("let wp1 = 3\n" L("e.x == wp1") "\nwp1 = 9", &t9, 0);

    /* the tests as the host reads them: each where its value lies */
    c = compile(two, &e);
    CHECK(c != 0);
    if (c != 0) {
        w = moth_chunk_when(c, 1, &n);
        CHECK_EQ(n, 2);
        CHECK_EQ(moth_chunk_cap_size(c, 1), 16);
        if (w != 0 && n == 2) {
            CHECK_EQ(w[0].cmp, MOTH_LT | MOTH_SIGNED | MOTH_CAP);
            CHECK_EQ(w[0].k, 0);
            CHECK_EQ(w[1].cmp, MOTH_EQ | MOTH_CAP);
            CHECK_EQ(w[1].k, 8);
            /* not bound, they pass every context */
            CHECK_EQ(moth_when_pass(w, n, &t), 1);
            CHECK_EQ(moth_when_pass(w, n, &t9), 1);
            moth_when_bind(w, n, blk, b);
            CHECK_EQ(b[0].cmp, MOTH_LT | MOTH_SIGNED);
            CHECK_EQ(b[0].k, (uint64_t)-6);
            CHECK_EQ(b[1].cmp, MOTH_EQ);
            CHECK_EQ(b[1].k, 9);
            CHECK_EQ(moth_when_pass(b, n, &t9), 1);
            CHECK_EQ(moth_when_pass(b, n, &t), 0);
            moth_when_bind(w, n, 0, b);        /* no block: as they are */
            CHECK_EQ(b[1].cmp, MOTH_EQ | MOTH_CAP);
            memcpy(b, w, sizeof(b));            /* in place */
            moth_when_bind(b, n, blk, b);
            CHECK_EQ(b[1].k, 9);
            CHECK_EQ(b[1].cmp, MOTH_EQ);
        }
        release(c);
    }

    /* a loop's name: a constant in each unrolled copy, a captured value where
       the VM repeats it; each function runs once on e.x == 1 either way */
    t.x = 1;
    CHECK_EQ(takes_run("global wc1: u64\nfor i in 0..3 max 3 { host.later(i, fn(e) when e.x == i { wc1 += 1 }) }",
                       &t, "wc1", &np, &cap, __LINE__), 1);
    CHECK_EQ(np, 4);
    CHECK_EQ(takes_run("global wc2: u64\nlet n = 3\n"
                       "for i in 0..n max 100 { host.later(i, fn(e) when e.x == i { wc2 += 1 }) }",
                       &t, "wc2", &np, &cap, __LINE__), 1);
    CHECK_EQ(np, 2);
    CHECK_EQ(cap, 8);
    c = compile("for i in 0..3 max 3 { host.later(i, fn(e) when e.x == i { }) }", &e);
    CHECK(c != 0);
    for (i = 1; c != 0 && i < 4; i++) {
        w = moth_chunk_when(c, i, &n);
        CHECK(n == 1 && w[0].cmp == MOTH_EQ && w[0].k == i - 1);
    }
    release(c);

    /* an index: a test not bound is no key, and is tested on every event */
    ht[0] = hook_t(0, MOTH_EQ | MOTH_CAP, 0);
    ht[1] = hook_t(0, MOTH_EQ, 0);
    for (i = 0; i < 2; i++) {
        ent[i].t = &ht[i];
        ent[i].nt = 1;
        ent[i].user = &ht[i];
    }
    CHECK_EQ(moth_hook_build(&h, ent, 2, &A), 0);
    t.x = 5;
    CHECK_EQ(moth_hook_match(h, &t, got, 2), 1);
    CHECK(got[0] == &ht[0]);
    t.x = 0;
    CHECK_EQ(moth_hook_match(h, &t, got, 2), 2);
    moth_hook_free(h, &A);
    moth_when_bind(&ht[0], 1, &blk[1], &ht[0]);        /* bound to 9: a key */
    CHECK_EQ(moth_hook_build(&h, ent, 2, &A), 0);
    t.x = 5;
    CHECK_EQ(moth_hook_match(h, &t, got, 2), 0);
    t.x = 9;
    CHECK_EQ(moth_hook_match(h, &t, got, 2), 1);
    CHECK(got[0] == &ht[0]);
    moth_hook_free(h, &A);
#undef L
}

static void test_hook(void)
{
    enum { NE = 48 };
    moth_test t[NE][3];
    moth_hook_entry ent[NE];
    void *got[NE], *want[NE];
    moth_hook *h;
    trec r;
    uint32_t i, n, nw, x;
    int s;

    memset(&r, 0, sizeof(r));
    for (i = 0; i < NE; i++) {
        ent[i].t = t[i];
        ent[i].user = &t[i];
        switch (i % 6) {
        case 0:                         /* e.x == i % 10 */
            t[i][0] = hook_t(0, MOTH_EQ, i % 10);
            ent[i].nt = 1;
            break;
        case 1:                         /* (e.x == a || e.x == b) && e.s < 0 */
            t[i][0] = hook_t(0, MOTH_EQ | MOTH_OR, i % 7);
            t[i][1] = hook_t(0, MOTH_EQ, (i + 3) % 11);
            t[i][2] = hook_t(56, MOTH_LT | MOTH_SIGNED, 0);
            ent[i].nt = 3;
            break;
        case 2:                         /* no when: every event */
            ent[i].nt = 0;
            ent[i].t = 0;
            break;
        case 3:                         /* e.s >= 0 && e.x == i % 4: the key's clause second */
            t[i][0] = hook_t(56, MOTH_GE | MOTH_SIGNED, 0);
            t[i][1] = hook_t(0, MOTH_EQ, i % 4);
            ent[i].nt = 2;
            break;
        case 4:                         /* e.x != 5 || e.s == 1: no clause of == on the key */
            t[i][0] = hook_t(0, MOTH_NE | MOTH_OR, 5);
            t[i][1] = hook_t(56, MOTH_EQ | MOTH_SIGNED, 1);
            ent[i].nt = 2;
            break;
        default:                        /* e.x == 2 || e.x == 2: one value twice */
            t[i][0] = hook_t(0, MOTH_EQ | MOTH_OR, 2);
            t[i][1] = hook_t(0, MOTH_EQ, 2);
            ent[i].nt = 2;
            break;
        }
    }
    CHECK_EQ(moth_hook_build(&h, ent, NE, &A), 0);
    if (h == 0)
        return;
    for (x = 0; x < 13; x++)
        for (s = -1; s <= 1; s++) {
            r.x = x;
            r.s = s;
            for (i = nw = 0; i < NE; i++)
                if (moth_when_pass(ent[i].t, ent[i].nt, &r))
                    want[nw++] = ent[i].user;
            n = moth_hook_match(h, &r, got, NE);
            CHECK_EQ(n, nw);
            CHECK(n == nw && memcmp(got, want, n * sizeof(got[0])) == 0);
            /* fewer places than entries that pass: the first, and the count */
            memset(got, 0, sizeof(got));
            CHECK_EQ(moth_hook_match(h, &r, got, 2), nw);
            CHECK(memcmp(got, want, (nw < 2 ? nw : 2) * sizeof(got[0])) == 0);
            CHECK(nw >= 2 || got[nw] == 0);
        }
    moth_hook_free(h, &A);

    /* none, and none with a when: every entry on every event */
    CHECK_EQ(moth_hook_build(&h, ent, 0, &A), 0);
    if (h != 0) {
        CHECK_EQ(moth_hook_match(h, &r, got, NE), 0);
        moth_hook_free(h, &A);
    }
    CHECK_EQ(moth_hook_build(&h, ent + 2, 1, &A), 0);
    if (h != 0) {
        CHECK_EQ(moth_hook_match(h, &r, got, NE), 1);
        moth_hook_free(h, &A);
    }
    /* tests it would have to read from nowhere */
    ent[0].t = 0;
    CHECK(moth_hook_build(&h, ent, 1, &A) != 0);
    CHECK(h == 0);
}

/* The order operators bind in: C's, but for & ^ |, which bind tighter than
   the comparisons. C's reading of a mix puts a bool under & ^ |, which is
   refused, so no chunk that compiled means another thing. */
static void test_precedence(void)
{
    trec t;
    uint64_t v;
    moth_lang_fault lf;

    /* a mask compared, constant and not */
    EVAL("return 6 & 3 == 2", 1);
    EVAL("let x = 6; return x & 3 == 2", 1);
    EVAL("let x = 6; return x & 1 == 1", 0);
    EVAL("let x = 1; return x | 2 == 3", 1);
    EVAL("let x = 5; return x ^ 1 == 4", 1);
    EVAL("let x = 6; return x & 3 < 3", 1);
    EVAL("let x = 6; return 2 == x & 3", 1);
    EVAL("let x = 6; return x & 3 != 0 && x | 1 == 7", 1);
    EVAL("let x = 6; if x & 4 != 0 { return 1 }\nreturn 0", 1);

    /* among themselves, and against shifts and sums, as in C */
    EVAL("let x = 1; return x | 2 ^ 3 & 1", 3);         /* 1 | (2 ^ (3 & 1)) */
    EVAL("let x = 1; return x << 2 & 4", 4);            /* (1 << 2) & 4 */
    EVAL("let x = 1; return x & 2 + 1", 1);             /* 1 & 3 */
    EVAL("let x = 6; return x & 3 == 2 == true", 1);    /* ((x & 3) == 2) == true */

    /* the language's example: an odd field */
    memset(&t, 0, sizeof(t));
    t.x = 7;
    CHECK_EQ(ctx_run("global pr1: u64\nhost.later(1, fn(e) { if e.x & 1 == 1 { pr1 = 1 } })", &t, "pr1",
                     &v, &lf, __LINE__), 0);
    CHECK_EQ(v, 1);

    /* a bool under & ^ | is still refused */
    REFUSE("let x = 1; return x == 1 & x == 1", 1, 30, "a comparison of two things that do not compare");
    REFUSE("let x = 1; let b = x == 1; return b & true", 1, 37, "not an integer");
}

static void test_loop(void)
{
    const char *src =
        "global sum: u64\n"
        "global cut: u64\n"
        "host.later(1, fn(e) {\n"
        "    for i in 0..e.x max 4 {\n"
        "        sum += e.v(i)\n"
        "    } else { cut += 1 }\n"
        "})\n";
    moth_lang_error e;
    moth_chunk *c;
    tuser u = { 0 };
    trec ctx;
    uint64_t r;

    /* a range of constants: the name folds into the body */
    EVAL("let s = 0\nfor i in 0..5 max 8 { s += i }\nreturn s", 10);
    EVAL("let s = 0\nfor i in 1..4 max 8 { s = s * 10 + i }\nreturn s", 123);
    EVAL("let s = 0\nfor i in 0..0 max 8 { s += 1 }\nreturn s", 0);
    EVAL("let s = 0\nfor i in 5..0 max 8 { s += 1 }\nreturn s", 0);
    /* a range of no copies: its body is checked all the same, as where the VM repeats it */
    REFUSE("let s = 0\nfor i in 5..0 max 8 { if 3 { s += 1 } }", 2, 26, "a condition is a bool");
    REFUSE("let s = 0\nfor i in 0..2 max 2 { for j in 5..i max 100 { s += j < !6 } }", 2, 57, "a condition is a bool");
    EVAL("let a: u64[2]\nlet s = 7\nfor i in 5..0 max 8 { s += a[i] } else { s = 99 }\nreturn s", 7);
    EVAL("let s = 0\nfor i in -2..2 max 8 { s += 1 }\nreturn s", 4);
    /* max cuts the range short, and the else says it did */
    EVAL("let s = 0\nfor i in 0..100 max 3 { s += 1 }\nreturn s", 3);
    EVAL("let s = 0\nfor i in 0..100 max 3 { s += 1 } else { s += 100 }\nreturn s", 103);
    EVAL("let s = 0\nfor i in 0..2 max 3 { s += 1 } else { s += 100 }\nreturn s", 2);
    /* a limit that is a value: the test runs each copy */
    EVAL("let n = 3\nlet s = 0\nfor i in 0..n max 8 { s += i }\nreturn s", 3);
    EVAL("let n = 9\nlet s = 0\nfor i in 0..n max 4 { s += 1 } else { s += 100 }\nreturn s", 104);
    EVAL("let n = 2\nlet s = 0\nfor i in 0..n max 4 { s += 1 } else { s += 100 }\nreturn s", 2);
    EVAL("let n = 0\nlet s = 7\nfor i in 0..n max 4 { s += 1 }\nreturn s", 7);
    /* a start that is a value: the name lives in a slot and counts up */
    EVAL("let a = 2\nlet b = 6\nlet s = 0\nfor i in a..b max 8 { s += i }\nreturn s", 2+3+4+5);
    EVAL("let a = 2\nlet s = 0\nfor i in a..9 max 3 { s += i } else { s += 100 }\nreturn s", 2+3+4+100);
    /* break and continue */
    EVAL("let s = 0\nfor i in 0..10 max 10 { if i == 4 { break }\n s += 1 }\nreturn s", 4);
    EVAL("let s = 0\nfor i in 0..6 max 8 { if i == 2 { continue }\n s += i }\nreturn s", 0+1+3+4+5);
    /* break steps over the else; running out of max falls into it */
    EVAL("let s = 0\nfor i in 0..9 max 4 { break } else { s = 1 }\nreturn s", 0);
    EVAL("let s = 0\nfor i in 0..9 max 4 { s += 1 } else { s = 99 }\nreturn s", 99);
    /* while */
    EVAL("let n = 0\nwhile n < 5 max 8 { n += 1 }\nreturn n", 5);
    EVAL("let n = 0\nwhile n < 100 max 3 { n += 1 }\nreturn n", 3);
    EVAL("let n = 0\nlet c = 0\nwhile n < 100 max 3 { n += 1 } else { c = 1 }\nreturn c", 1);
    EVAL("let n = 0\nwhile false max 3 { n += 1 }\nreturn n", 0);
    EVAL("let n = 7\nwhile n > 0 max 8 { n -= 1; if n == 3 { break } }\nreturn n", 3);
    /* a loop inside a loop, and a return out of both */
    EVAL("let s = 0\nfor i in 0..3 max 4 { for j in 0..3 max 4 { s += 1 } }\nreturn s", 9);
    EVAL("for i in 0..4 max 4 { for j in 0..4 max 4 { if i * j == 6 { return 6 } } }\nreturn 0", 6);
    /* a loop in a function the chunk declares, and one around a call */
    EVAL("fn tri(n: u64) -> u64 { let s = 0\nfor i in 0..n max 8 { s += i }\nreturn s }\n"
         "return tri(4) + tri(3)", 6 + 3);
    EVAL("fn one() -> u64 { return 1 }\nlet s = 0\nfor i in 0..4 max 4 { s += one() }\nreturn s", 4);
    /* a fallible call in a loop, with else */
    EVAL("let s = 0\nfor i in 0..4 max 4 { s += host.read(i) else 0 }\nreturn s", 10+11+12+13);
    EVAL("let s = 0\nfor i in 6..12 max 8 { s += host.read(i) else break }\nreturn s", 16+17);
    EVAL("let s = 0\nfor i in 0..12 max 16 { let v = host.read(i) else continue\n s += 1 }\nreturn s", 8);
    /* the loop's name, in a function the host runs, over a context field */
    c = compile(src, &e);
    CHECK(c != 0);
    if (c == 0) {
        printf("  %u:%u %s %.*s\n", e.line, e.col, e.what, (int)e.namelen, e.name ? e.name : "");
        return;
    }
    CHECK_EQ(top_run(c, &u, &r), 0);
    memset(&ctx, 0, sizeof(ctx));
    ctx.v[0] = 5; ctx.v[1] = 6; ctx.v[2] = 7; ctx.v[3] = 8;
    ctx.x = 3;
    CHECK_EQ(run_fn(c, 1, &ctx, 0, &r), 0);
    CHECK_EQ(value_of(c, "sum"), 18);           /* three of them */
    CHECK_EQ(value_of(c, "cut"), 0);
    ctx.x = 9;
    CHECK_EQ(run_fn(c, 1, &ctx, 0, &r), 0);
    CHECK_EQ(value_of(c, "sum"), 18 + 5 + 6 + 7 + 8);
    CHECK_EQ(value_of(c, "cut"), 1);            /* it ran out of max */
    release(c);

    /* max is required, and bounded */
    REFUSE("for i in 0..4 { }", 1, 15, "max N after a loop");
    REFUSE("while true { }", 1, 12, "max N after a loop");
    REFUSE("for i in 0..4 max 0 { }", 1, 19, "max is from 1 to 32767");
    REFUSE("for i in 0..4 max 32768 { }", 1, 19, "max is from 1 to 32767");
    REFUSE("for i in 0..4 max n { }", 1, 19, "max takes a number");
    /* a long loop is the VM's to repeat, and fits; a short one whose copies
       would not, because what it calls is inlined into each, does not */
    EVAL("global g: u64\nfor i in 0..4000 max 4000 { g += 1\ng += 2\ng += 3 }\nreturn g", 4000 * 6);
    REFUSE("fn f6(x: u64) -> u64 { return x * 3 }\nfn f5(x: u64) -> u64 { return f6(x) + f6(x) }\n"
           "fn f4(x: u64) -> u64 { return f5(x) + f5(x) }\nfn f3(x: u64) -> u64 { return f4(x) + f4(x) }\n"
           "fn f2(x: u64) -> u64 { return f3(x) + f3(x) }\nfn f1(x: u64) -> u64 { return f2(x) + f2(x) }\n"
           "let s = 0\nfor i in 0..40 max 40 { s += f1(i) }\nreturn s", 8, 1,
           "unrolls past the instructions");
    /* what is not built */
    REFUSE("for k, v in m max 4 { }", 1, 6, "walk a table");
    REFUSE("for x in m max 4 { }", 1, 12, "its count bounds it, with no max");
    /* break and continue need a loop */
    REFUSE("break", 1, 1, "break is inside a loop");
    REFUSE("continue", 1, 1, "continue is inside a loop");
    REFUSE("for i in 0..2 max 2 { }\nbreak", 2, 1, "break is inside a loop");
    REFUSE("fn f() { break }\nfor i in 0..2 max 2 { f() }", 1, 10, "break is inside a loop");
    /* the loop's own name */
    REFUSE("for i in 0..4 max 4 { i = 1 }", 1, 23, "read, not assigned");
    REFUSE("for i in 0..4 max 4 { i += 1 }", 1, 23, "read, not assigned");
    REFUSE("let i = 1\nfor i in 0..4 max 4 { }", 2, 1, "already in scope");
    REFUSE("for i in 0..4 max 4 { }\nreturn i", 2, 8, "no such name");
    /* a range of integers */
    REFUSE("for i in true..4 max 4 { }", 1, 1, "between two integers");
    REFUSE("let b: u8[4]\nfor i in 0..b max 4 { }", 2, 13, "an array is indexed");
    REFUSE("while 1 max 4 { }", 1, 7, "a condition is a bool");
}

/* A function the chunk declares: its body compiled where it is called. */
static void test_named_fn(void)
{
    const char *src =
        "global g: u64\n"
        "percpu n: u64\n"
        "fn large(v: u64) -> bool { return v > 4096 }\n"
        "global seen: u64\n"
        "fn note(v: u64) { seen += v }\n"
        "host.later(1, fn(e) {\n"
        "    if large(e.x) { g += 1 }\n"
        "    n += 1\n"
        "    note(e.x)\n"
        "})\n";
    moth_lang_error e;
    moth_chunk *c;
    tuser u = { 0 };
    trec ctx;
    uint64_t r;

    /* a call, a block body and an arrow body */
    EVAL("fn add(a: u64, b: u64) -> u64 { return a + b }\nreturn add(2, 3)", 5);
    EVAL("fn dbl(x: u64) -> u64 { return x * 2 }\nreturn dbl(21)", 42);
    EVAL("fn add(a: u64, b: u64) -> u64 { return a + b }\nreturn add(add(1, 2), add(3, 4))", 10);
    EVAL("fn one() -> u64 { return 1 }\nreturn one() + one()", 2);
    /* the result type inferred from what it returns, and a bool answer */
    EVAL("fn inc(x: u64) { return x + 1 }\nreturn inc(41)", 42);
    EVAL("fn big(x: u64) -> bool { return x > 10 }\nif big(11) { return 7 }\nreturn 0", 7);
    EVAL("fn neg(x: s64) -> s64 { return -x }\nreturn neg(5)", (uint64_t)-5);
    /* a body that can fall off its end answers 0 */
    EVAL("fn f(x: u64) -> u64 { if x > 0 { return 9 } }\nreturn f(0)", 0);
    EVAL("fn f(x: u64) -> u64 { if x > 0 { return 9 } }\nreturn f(1)", 9);
    /* a call that answers nothing is a statement */
    EVAL("global g: u64\nfn bump() { g += 1 }\nbump()\nbump()\nreturn g", 2);
    /* the body reads a global and a constant, not a let of the caller */
    EVAL("global g: u64 = 5\nfn get() -> u64 { return g }\nreturn get()", 5);
    EVAL("fn k() -> s64 { return BIG }\nreturn k() == BIG", 1);
    /* its own lets, and a let of the caller by the same name, are two things */
    EVAL("fn f(x: u64) -> u64 { let t = x * 2; return t }\nlet t = 100\nreturn f(3) + t", 106);
    /* an argument read where the call is, and a call inside an argument */
    EVAL("fn add(a: u64, b: u64) -> u64 { return a + b }\nlet q = 4\nreturn add(q, add(q, 1))", 9);
    /* r0 live across a call: the body leaves its answer there */
    EVAL("fn dbl(x: u64) -> u64 { return x * 2 }\nreturn host.add3(1, 2, 3) + dbl(10)", 26);
    EVAL("fn dbl(x: u64) -> u64 { return x * 2 }\nreturn dbl(host.add3(1, 2, 3))", 12);
    /* a fallible call inside a body, with its else */
    EVAL("fn rd(a: u64) -> u64 { return host.read(a) else 0 }\nreturn rd(3) + rd(9)", 13);
    /* nesting to the limit, and past it */
    EVAL("fn a(x: u64) -> u64 { return x + 1 }\nfn b(x: u64) -> u64 { return a(x) + 1 }\n"
         "fn c(x: u64) -> u64 { return b(x) + 1 }\nreturn c(0)", 3);

    /* the same function, checked against each place it is called */
    EVAL("percpu n: u64\nfn total() -> u64 { return n }\nreturn total()", 0);
    REFUSE("percpu n: u64\nfn total() -> u64 { return n }\nhost.idle(fn() { let t = total() })",
           2, 28, "summed at top level");
    EVAL("global g: u64\nfn rd() -> u64 { return g }\nfn wr() { g = 1 }\nwr()\nreturn rd()", 1);
    REFUSE("global g: u64\nfn rd() -> u64 { return g }\nfn wr() { g = 1 }\n"
           "host.later(1, fn(e) { let t = rd(); wr() })", 3, 11, "is not whole");

    /* in a function the host runs: checked for where it is called */
    c = compile(src, &e);
    CHECK(c != 0);
    if (c == 0) {
        printf("  %u:%u %s %.*s\n", e.line, e.col, e.what, (int)e.namelen, e.name ? e.name : "");
        return;
    }
    CHECK_EQ(moth_chunk_nprogs(c), 2);          /* no program of its own */
    CHECK_EQ(top_run(c, &u, &r), 0);
    memset(&ctx, 0, sizeof(ctx));
    ctx.x = 5000;
    CHECK_EQ(run_fn(c, 1, &ctx, 0, &r), 0);
    ctx.x = 3;
    CHECK_EQ(run_fn(c, 1, &ctx, 1, &r), 0);
    CHECK_EQ(value_of(c, "g"), 1);              /* one over 4096 */
    CHECK_EQ(value_of(c, "n"), 2);
    CHECK_EQ(value_of(c, "seen"), 5003);        /* the void function ran, twice */
    release(c);

    /* a cycle: a function reached from inside itself */
    REFUSE("fn f(x: u64) -> u64 { return f(x) }\nreturn f(1)", 1, 30, "a cycle");
    REFUSE("fn f(x: u64) -> u64 { let t = f(x); return t }\nreturn f(1)", 1, 31, "a cycle");
    /* a name is visible from its declaration on, so a call before it is none */
    REFUSE("return f(1)\nfn f(x: u64) -> u64 { return x }", 1, 8, "no such function");
    /* the caller's lets and context stay the caller's */
    REFUSE("let z = 1\nfn f() -> u64 { return z }\nreturn f()", 2, 24, "no such name");
    REFUSE("fn f() -> u64 { return e.x }\nhost.later(1, fn(e) { f() })", 1, 24,
           "does not see the context");
    /* declared at top level, with typed parameters and one word each */
    REFUSE("host.idle(fn() { fn f() -> u64 { return 1 } })", 1, 45, "declared at top level");
    REFUSE("fn f() -> u64 => 1", 1, 15, "{ after a parameter list");
    REFUSE("host.later(1, fn(e) => 1)", 1, 21, "{ after a parameter list");
    REFUSE("host.later(1, fn(e) when e.x == 1 => 1)", 1, 35, "{ after a parameter list");
    REFUSE("fn f() -> u64 return 1", 1, 15, "{ after a parameter list");
    REFUSE("host.later(1, fn(e: u64) { return 1 })", 1, 19, "write fn(e)");
    REFUSE("host.later(1, fn(e) -> u64 { return 1 })", 1, 21, "write no -> type");
    REFUSE("fn f(a) -> u64 { return 1 }", 1, 7, "says its type");
    REFUSE("fn f(b: u8[4]) -> u64 { return 1 }", 1, 14, "a parameter is one word");
    REFUSE("fn f() -> u8[4] { return 1 }", 1, 17, "answers one word");
    REFUSE("fn f(a: u64, a: u64) -> u64 { return a }", 1, 14, "two parameters by one name");
    /* a name one thing already has */
    REFUSE("fn f() -> u64 { return 1 }\nfn f() -> u64 { return 2 }", 2, 1, "already in the chunk");
    /* or one of the language's own, which a call by the name would reach first */
    REFUSE("fn swap(a: u64, b: u64) -> u64 { return a + b }\nreturn swap(1, 2)", 1, 1, "the language's own");
    REFUSE("fn cas(x: u64) -> u64 { return x }", 1, 1, "the language's own");
    REFUSE("fn starts(x: u64) -> u64 { return x }", 1, 1, "the language's own");
    REFUSE("fn u8(x: u64) -> u64 { return x + 1 }\nreturn u8(300)", 1, 1, "the language's own");
    REFUSE("fn s64(x: u64) -> u64 { return x }", 1, 1, "the language's own");
    REFUSE("fn K() -> u64 { return 1 }", 1, 1, "name of a constant");
    REFUSE("global v: u64\nfn v() -> u64 { return 1 }", 2, 1, "name of a value in the state");
    /* the arguments */
    REFUSE("fn f(a: u64) -> u64 { return a }\nreturn f(1, 2)", 2, 8, "number of arguments");
    REFUSE("fn f(a: u64, b: u64) -> u64 { return a }\nreturn f(1)", 2, 8, "number of arguments");
    REFUSE("fn f(a: bool) -> u64 { return 1 }\nreturn f(1)", 2, 10, "another type than the parameter");
    REFUSE("fn f(a: u64) -> u64 { return a }\nreturn f(host.check(2) else return 0)", 2, 10,
           "this call answers nothing");
    /* its returns answer one type, and its declared one */
    REFUSE("fn f(x: u64) -> bool { return x }\nreturn f(1)", 1, 24, "another type");
    REFUSE("fn f(x: u64) { if x > 0 { return 1 }\nreturn true }\nreturn f(1)", 2, 1, "another type");
    /* a value nothing answers */
    REFUSE("fn f() { host.put(1) }\nreturn f()", 2, 8, "answers nothing");
    /* a function is not a value */
    REFUSE("fn f() -> u64 { return 1 }\nreturn f", 2, 8, "no such name");
    REFUSE("fn f() -> u64 { return 1 }\nlet g = f\nreturn g()", 2, 9, "no such name");
    REFUSE("fn f() -> u64 { return 1 }\nhost.later(1, f)", 2, 15, "a function literal goes here");
}

/* The calls of a program's own in program `idx`: CALL with src_reg 1. */
static uint32_t own_calls(const moth_chunk *c, uint32_t idx)
{
    const moth_prog *p = moth_chunk_prog(c, idx);
    uint32_t i, k = 0;

    for (i = 0; i < p->n; i++)
        if (p->insns[i].op == 0x85 && (p->insns[i].regs >> 4) == 1)
            k++;
    return k;
}

/* Compiles `src`: the calls of its own in program 0, and its answer. */
static uint32_t own_calls_of(const char *src, uint64_t *r, int line)
{
    moth_lang_error e;
    moth_chunk *c = compile(src, &e);
    tuser u = { 0 };
    uint32_t k;

    checks++;
    if (c == 0) {
        fails++;
        printf("%s:%d: compile: %u:%u %s\n", __FILE__, line, e.line, e.col, e.what);
        return 0xffffffffu;
    }
    k = own_calls(c, 0);
    CHECK_EQ(top_run(c, &u, r), 0);
    CHECK(last.steps != 0 && last.steps <= moth_chunk_prog(c, 0)->cost);
    release(c);
    return k;
}

#define SUM_FN "fn sum(n: u64) -> u64 { let s = 0\nfor i in 0..n max 8 { s += i }\nreturn s }\n"
#define CHAIN(a, b) "fn " a "(x: u64) -> u64 { let s = 0\nfor i in 0..2 max 2 { s += " b "(x) }\nreturn s }\n"

/* A function too large to inline: compiled once for each program that calls
   it, after the program's body, and called. */
static void test_own_calls(void)
{
    const char *in_host =
        "global g: u64\n"
        SUM_FN
        "host.later(1, fn(e) {\n"
        "    g += sum(e.x)\n"
        "    g += e.x * 100\n"
        "})\n";
    moth_lang_error e;
    moth_chunk *c;
    tuser u = { 0 };
    trec ctx;
    uint64_t r = 0;

    /* small and of no loop: inlined; a loop, or past GEN_INLINE_NODES: called */
    CHECK_EQ(own_calls_of("fn add(a: u64, b: u64) -> u64 { return a + b }\nreturn add(2, 3)", &r, __LINE__), 0);
    CHECK_EQ(r, 5);
    CHECK_EQ(own_calls_of(SUM_FN "return sum(4)", &r, __LINE__), 1);
    CHECK_EQ(r, 6);
    CHECK_EQ(own_calls_of("fn f(a: u64, b: u64, c: u64) -> u64 { let t = a * b + c\n"
                          "if t > 10 { t = t - 10 } else { t = t + 1 }\nreturn t * a + b }\n"
                          "return f(3, 4, 5) + f(1, 2, 3)", &r, __LINE__), 2);
    CHECK_EQ(r, (7 * 3 + 4) + (6 * 1 + 2));
    /* one copy, called from each place, with what each place holds kept */
    CHECK_EQ(own_calls_of(SUM_FN "let a = 7\nlet b = sum(3) + a\nreturn b * 100 + sum(5) + a", &r, __LINE__), 2);
    CHECK_EQ(r, (3 + 7) * 100 + 10 + 7);
    EVAL(SUM_FN "return host.add3(1, 2, 3) + sum(4)", 12);
    EVAL(SUM_FN "return sum(host.add3(1, 2, 3))", 15);
    EVAL(SUM_FN "return host.add3(sum(2), sum(3), sum(4))", 1 + 3 + 6);
    /* five arguments, the most a function takes */
    EVAL("fn f(a: u64, b: u64, c: u64, d: u64, e: u64) -> u64 { let s = 0\n"
         "for i in 0..2 max 2 { s += a + b * 2 + c * 3 + d * 4 + e * 5 }\nreturn s }\n"
         "return f(1, 2, 3, 4, 5)", 2 * (1 + 4 + 9 + 16 + 25));
    /* falls off its end, answers nothing, sets a global, returns early */
    EVAL("fn f(x: u64) -> u64 { for i in 0..2 max 2 { if x > 0 { return 9 } } }\nreturn f(0) + f(1)", 9);
    EVAL("global g: u64\nfn bump(n: u64) { for i in 0..n max 4 { g += 1 } }\nbump(2)\nbump(3)\nreturn g", 5);
    EVAL("fn f(x: s64) -> s64 { for i in 0..2 max 2 { x = x - 1 }\nreturn x }\nreturn f(1)", (uint64_t)-1);
    /* its own array: zeroed at each call, as the declaration says */
    EVAL("fn f(v: u64) -> u64 { let t: u8[8]\nlet s = t[v & 7]\nfor i in 0..8 max 8 { t[i] = 1 }\n"
         "return s + t[0] }\nreturn f(1) + f(2) * 10", 11);
    /* a caller's array, indexed by a value, is not the callee's frame */
    EVAL(SUM_FN "let t: u8[16]\nlet k = 3\nt[k] = 200\nt[15] = 9\nlet s = sum(8)\n"
         "return t[k] + t[15] + s", 200 + 9 + 28);
    /* calls inside calls: each after every one that calls it, and shared */
    CHECK_EQ(own_calls_of(SUM_FN CHAIN("c", "sum") CHAIN("b", "c") CHAIN("a", "b") "return a(3) + b(3)", &r, __LINE__), 2 + 2 + 2 + 2);
    CHECK_EQ(r, 8 * 3 + 4 * 3);
    EVAL(SUM_FN CHAIN("l", "sum") CHAIN("m", "sum") "return l(2) + m(3)", 2 + 6);
    /* an inlined function calling one that is not, and the other way */
    EVAL(SUM_FN "fn twice(n: u64) -> u64 { return sum(n) * 2 }\nreturn twice(4)", 12);
    EVAL("fn dbl(x: u64) -> u64 { return x * 2 }\n"
         "fn f(n: u64) -> u64 { let s = 0\nfor i in 0..n max 4 { s += dbl(i) }\nreturn s }\n"
         "return f(3)", 6);

    /* in a function the host runs: the context is r6 again after the call */
    c = compile(in_host, &e);
    CHECK(c != 0);
    if (c != 0) {
        CHECK_EQ(own_calls(c, 1), 1);
        CHECK_EQ(top_run(c, &u, &r), 0);
        memset(&ctx, 0, sizeof(ctx));
        ctx.x = 4;
        CHECK_EQ(run_fn(c, 1, &ctx, 0, &r), 0);
        CHECK_EQ(value_of(c, "g"), 6 + 400);
        release(c);
    }

    /* each place it is called from checks it, once for each program */
    REFUSE("percpu n: u64\nfn total() -> u64 { let s = 0\nfor i in 0..2 max 2 { s += n }\nreturn s }\n"
           "host.idle(fn() { let t = total() })", 3, 28, "summed at top level");
    REFUSE("global g: u64\nfn rd() -> u64 { let s = 0\nfor i in 0..2 max 2 { s += g }\nreturn s }\n"
           "fn wr() { for i in 0..2 max 2 { g = i } }\n"
           "host.later(1, fn(e) { let t = rd(); wr() })", 5, 33, "is not whole");
    REFUSE("fn f(x: u64) -> u64 { let s = 0\nfor i in 0..2 max 2 { s += f(x) }\nreturn s }\nreturn f(1)",
           2, 28, "a cycle");
    /* calls open at once: 8 deep, here past it by a function compiled first
       for a shallower call */
    REFUSE(SUM_FN CHAIN("c4", "sum") CHAIN("c3", "c4") CHAIN("c2", "c3") CHAIN("c1", "c2")
           CHAIN("b4", "c1") CHAIN("b3", "b4") CHAIN("b2", "b3") CHAIN("b1", "b2")
           "let t = c1(1)\nreturn b1(1)", 1, 1, "past 8 deep");
    EVAL(SUM_FN CHAIN("c4", "sum") CHAIN("c3", "c4") CHAIN("c2", "c3") CHAIN("c1", "c2")
         CHAIN("b3", "c1") CHAIN("b2", "b3") CHAIN("b1", "b2")
         "let t = c1(2)\nreturn b1(2) + t", 128 + 16);
    /* frames on the way in share the stack */
    REFUSE("fn g(x: u64) -> u64 { let t: u8[256]\nfor i in 0..2 max 2 { t[i] = 1 }\nreturn t[0] + x }\n"
           "fn f(x: u64) -> u64 { let t: u8[256]\nfor i in 0..2 max 2 { t[i] = 1 }\nreturn g(t[1]) }\n"
           "return f(1)", 1, 1, "past the 512-byte stack");
}

/* The loops the VM runs in program `idx`: its LOOPs. */
static uint32_t repeats(const moth_chunk *c, uint32_t idx)
{
    const moth_prog *p = moth_chunk_prog(c, idx);
    uint32_t i, k = 0;

    for (i = 0; i < p->n; i++)
        if (p->insns[i].op == 0xe5)
            k++;
    return k;
}

/* Compiles `src`: the loops the VM runs in program 0, and its answer. */
static uint32_t repeats_of(const char *src, uint64_t *r, int line)
{
    moth_lang_error e;
    moth_chunk *c = compile(src, &e);
    tuser u = { 0 };
    uint32_t k;

    checks++;
    if (c == 0) {
        fails++;
        printf("%s:%d: compile: %u:%u %s\n", __FILE__, line, e.line, e.col, e.what);
        return 0xffffffffu;
    }
    k = repeats(c, 0);
    CHECK_EQ(top_run(c, &u, r), 0);
    CHECK(last.steps != 0 && last.steps <= moth_chunk_prog(c, 0)->cost);
    release(c);
    return k;
}

/* A loop past a few copies: its body once, between a LOOP and a NEXT, which
   the VM repeats. Each answer is what the unrolled loop gives. */
/* The instructions `src` compiles to, over every program; 0 if refused. */
static uint32_t insns_of(const char *src, int line)
{
    moth_lang_error e;
    moth_chunk *c = compile(src, &e);
    uint32_t n;

    checks++;
    if (c == 0) {
        fails++;
        printf("%s:%d: refused at %u:%u %s\n", __FILE__, line, e.line, e.col, e.what);
        return 0;
    }
    n = moth_chunk_insns(c);
    release(c);
    return n;
}

/* An index that is a loop's own name, where every pass's name is inside the
   array, needs no test as it runs: from a constant start of 0 or more, each
   pass's name is less than the start plus the passes. u64(i) is the same
   value, but not the name, and is tested: three instructions more. */
static void test_index_below(void)
{
    /* a body past what unrolls in 6 or 8 copies, so the VM repeats the loop */
#define HEAVY "t += t * 3 + t * 5 + t * 7 + t * 11 + t * 13 + t * 17 + t * 19 + t * 23\n" \
              "t += t * 3 + t * 5 + t * 7 + t * 11 + t * 13 + t * 17 + t * 19 + t * 23\n"
    static const char *const fmt[] = {
        "let a: u8[256]\nlet t = 0\nfor i in 0..256 max 256 { t += a[%s] }\nreturn t",
        "global ib1: u64[8]\nlet t = 0\nlet n = 8\nfor i in 0..n max 8 { t += ib1[%s]\n" HEAVY "}\nreturn t",
        "global ib2: u64\nhost.later(1, fn(e) { let t = 0\nfor i in 0..300 max 6 { ib2 += e.v(%s)\n" HEAVY "} })",
        "let a: u8[256]\nlet t = 0\nfor i in 10..300 max 246 { t += a[%s] }\nreturn t",
    };
    static const char *const kept[] = {
        /* a start below 0, or one that is a value: tested */
        "let a: u8[256]\nlet t = 0\nfor i in -1..255 max 256 { t += a[%s] }\nreturn t",
        "let a: u8[256]\nlet t = 0\nlet f = 0\nfor i in f..256 max 256 { t += a[%s] }\nreturn t",
        /* passes past the array: tested, and the run that reaches it ends */
        "let a: u8[256]\nlet t = 0\nfor i in 0..300 max 300 { t += a[%s] }\nreturn t",
        "let a: u8[256]\nlet t = 0\nfor i in 11..300 max 246 { t += a[%s] }\nreturn t",
    };
    char name[256], conv[256];
    uint32_t i;

    for (i = 0; i < sizeof(fmt) / sizeof(fmt[0]); i++) {
        snprintf(name, sizeof(name), fmt[i], "i");
        snprintf(conv, sizeof(conv), fmt[i], "u64(i)");
        CHECK_EQ(insns_of(conv, __LINE__) - insns_of(name, __LINE__), 3);
    }
    for (i = 0; i < sizeof(kept) / sizeof(kept[0]); i++) {
        snprintf(name, sizeof(name), kept[i], "i");
        snprintf(conv, sizeof(conv), kept[i], "u64(i)");
        CHECK_EQ(insns_of(conv, __LINE__), insns_of(name, __LINE__));
    }
    EVAL("let a: u8[4]\na[3] = 7\nlet t = 0\nfor i in 0..4 max 300 { t += a[i] }\nreturn t", 7);
    FAULTS_AT("let a: u8[4]\nlet t = 0\nfor i in 0..5 max 300 { t += a[i] }\nreturn t", MOTH_LANG_RANGE, 3, 31);
#undef HEAVY
}

/* An array filled from a list: each element the list's value kept to the
   array's width, and zeros past the list, for every width, every count to
   13, and values that are constants, values only a run knows, or both. */
static void test_list_fill(void)
{
    static const char *const width[] = { "u8", "s8", "u16", "s16", "u32", "s32", "u64", "s64" };
    static const uint32_t bytes[] = { 1, 1, 2, 2, 4, 4, 8, 8 };
    static const uint32_t runs[] = { 0, 0x1fff, 0x0aaa, 0x1249 };    /* which values a run knows */
    char src[2048], *p;
    uint32_t w, n, len, r, i;
    uint64_t want, el, mask;
    int64_t k;

    for (w = 0; w < 8; w++)
        for (n = 1; n <= 13; n++) {
            if (n * bytes[w] > 256)
                continue;
            mask = bytes[w] == 8 ? ~0ull : (1ull << (8 * bytes[w])) - 1;
            for (len = 1; len <= n; len++)
                for (r = 0; r < 4; r++) {
                    p = src;
                    p += sprintf(p, "let z = 0\nlet a: %s[%u] = [", width[w], n);
                    for (i = 0; i < len; i++) {
                        k = (int64_t)((i * 0x9e3779b97f4a7c15ull) ^ (w * 0x1234567ull)) >> (i % 7 * 8);
                        if (i % 3 == 1)
                            k = -k;
                        p += sprintf(p, runs[r] >> i & 1 ? "%sz + %lld" : "%s%lld", i ? ", " : "", (long long)k);
                    }
                    p += sprintf(p, "]\nlet h = 0\nfor i in 0..%u max %u { h = h * 31 + a[i] }\nreturn h", n, n);
                    want = 0;
                    for (i = 0; i < n; i++) {
                        k = (int64_t)((i * 0x9e3779b97f4a7c15ull) ^ (w * 0x1234567ull)) >> (i % 7 * 8);
                        if (i % 3 == 1)
                            k = -k;
                        el = i < len ? (uint64_t)k & mask : 0;
                        if (w % 2 == 1 && bytes[w] < 8 && el >> (8 * bytes[w] - 1))
                            el |= ~mask;            /* a signed width reads its sign back */
                        want = want * 31 + el;
                    }
                    EVAL(src, want);
                }
        }

    /* constants cost what zeros do: a store a word, or two of four bytes */
    CHECK_EQ(insns_of("let a: u64[4] = [1, -2, 3, 4]\nreturn a[3]", __LINE__),
             insns_of("let a: u64[4]\nreturn a[3]", __LINE__));
    CHECK_EQ(insns_of("let a: u8[16] = [1, 2, 3, 4, 5, 6, 7, 8, 9]\nreturn a[3]", __LINE__),
             insns_of("let a: u8[16]\nreturn a[3]", __LINE__) + 1);
    /* let a = [...]: of s64 or u64 as its values are, as many as it has */
    EVAL("let a = [5, -6, 7]\nreturn a[1] < 0", 1);
    EVAL("let a = [5, -6, 0xffffffffffffffff]\nreturn a[1] < 0", 0);
    EVAL("let lf = 3\nlet a = [lf, lf * 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 9]\n"
         "return a[1] + a[31]", 15);
    REFUSE("let a = [1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, "
           "27, 28, 29, 30, 31, 32, 33]\nreturn 0", 1, 9, "name a narrower one, let a: u8[N] = [...]");
    /* assigned: the list and zeros, nothing of what the array held */
    EVAL("let a: u16[5] = [1, 2, 3, 4, 5]\nlet z = 0\na = [7, z + 8]\nreturn a[0] + a[1] * 10 + a[2] + a[3] + a[4]", 87);
    EVAL("let b: u8[3] = \"xy\"\nb = [65, 66, 67]\nreturn b == \"ABC\"", 1);
    /* each value evaluated in order, the first to the last */
    EVAL("let t = 1\nlet a: u64[3] = [t, t + 1, t * 10]\nreturn a[0] + a[1] * 10 + a[2] * 100", 1021);
    /* what is refused */
    REFUSE("let a: u64[2] = [1, 2, 3]\nreturn 0", 1, 17, "a list longer than the array it fills");
    REFUSE("let a: u64[2] = [1, true]\nreturn 0", 1, 21, "a list that fills an array holds integers");
    REFUSE("let a = [\"s\"]\nreturn 0", 1, 10, "a string is compared with a u8 array");
    REFUSE("let a = []\nreturn 0", 1, 10, "a list holds one value or more");
    REFUSE("let a = [1 2]\nreturn 0", 1, 12, ", or ] in a list");
    REFUSE("let a: u64[2] = [1, 2]\na = [a[1], a[0]]\nreturn 0", 2, 5, "read what it needs into a let first");
    REFUSE("let a: u64[2] = [1, 2]\na = [1, starts(a, \"x\") == true]\nreturn 0", 2, 5, "reads it, which it changes");
    REFUSE("let x: u64 = [1]\nreturn x", 1, 14, "a list fills an array");
    REFUSE("return [1]", 1, 8, "a list fills an array");
    REFUSE("global lf1: u64[2]\nlf1 = [1, 2]", 2, 1, "an element at a time");
}

/* `for x in a`: the elements of a let's array, the state's or a field's of
   the context in order, its count the bound; x is a[i] as pass i starts. */
static void test_walk(void)
{
    /* a body past what unrolls in 32 copies, so the VM repeats the walk */
#define HEAVY "t += t * 3 + t * 5 + t * 7 + t * 11 + t * 13 + t * 17 + t * 19 + t * 23\n"
#define U1 "u += u * 3 + u * 5 + u * 7 + u * 11 + u * 13 + u * 17 + u * 19 + u * 23\n"
#define U4 U1 U1 U1 U1
    static const char *const both[] = {
        /* in order, an element read as its width and sign says */
        "let a: s8[4]\na[0] = -1\na[1] = 2\na[2] = -3\na[3] = 4\nlet t = 0\nlet u = 0\n"
        "for x in a { t = t * 10 + 5 + x\n%s }\nreturn t",
        /* x as the pass starts: a write to a[i] leaves it, one to a later element is seen */
        "let a: u64[4]\na[0] = 1\nlet t = 0\nlet u = 0\n"
        "for x in a { a[0] = 9\na[3] = 7\nt = t * 10 + x\n%s }\nreturn t",
        /* break, continue, and an else the count steps over */
        "let a: u64[6]\nfor i in 0..6 max 6 { a[i] = i }\nlet t = 0\nlet u = 0\n"
        "for x in a { if x == 1 { continue }\nif x == 4 { break }\nt = t * 10 + x\n%s } else { t = 99 }\nreturn t",
        "let a: u64[3]\nlet t = 0\nlet u = 0\nfor x in a { t += 1\n%s } else { t = 99 }\nreturn t",
        /* the state's array */
        "global wk1: s64[4]\nwk1[1] = -5\nwk1[3] = 6\nlet t = 0\nlet u = 0\nfor x in wk1 { t = t * 10 + x\n%s }\nreturn t",
        /* nested, over the same array */
        "let a: u8[3]\na[0] = 1\na[1] = 2\na[2] = 3\nlet t = 0\nlet u = 0\n"
        "for x in a { for y in a { t = t * 2 + x * y }\n%s }\nreturn t",
    };
    static const int64_t want[] = { 4729, 1007, 23, 3, -494, 913 };
    trec ctx;
    moth_lang_fault lf;
    uint64_t v, r;
    char src[512];
    uint32_t i;

    for (i = 0; i < sizeof(both) / sizeof(both[0]); i++) {
        snprintf(src, sizeof(src), both[i], "");
        EVAL(src, (uint64_t)want[i]);
        CHECK_EQ(repeats_of(src, &r, __LINE__), 0);
        snprintf(src, sizeof(src), both[i], U4);
        EVAL(src, (uint64_t)want[i]);
        CHECK_EQ(repeats_of(src, &r, __LINE__), 1);
    }
    /* an array declared in the body of a loop around it is weighed there
       before it is in scope: 32 copies of the walk, so the loop around is
       repeated; and with a body past what unrolls, each repeated */
    CHECK_EQ(repeats_of("let t = 0\nfor i in 0..2 max 2 { let a: u64[32]\na[31] = i + 1\nfor x in a { t += x } }\n"
                        "return t", &r, __LINE__), 1);
    CHECK_EQ(r, 3);
    CHECK_EQ(repeats_of("let t = 0\nlet u = 0\nfor i in 0..2 max 2 { let a: u64[32]\na[31] = i + 1\n"
                        "for x in a { t += x\n" U4 "} }\nreturn t", &r, __LINE__), 2);
    CHECK_EQ(r, 3);
    /* the walk the VM repeats reads its element with no test of the index:
       the same as a range's name into the array, not a test more */
    CHECK_EQ(insns_of("let a: u8[256]\nlet t = 0\nfor x in a { t += x\n" HEAVY "}\nreturn t", __LINE__),
             insns_of("let a: u8[256]\nlet t = 0\nfor i in 0..256 max 256 { let x = a[i]\nt += x\n" HEAVY "}\nreturn t",
                      __LINE__));

    /* a field of the context that takes an index */
    memset(&ctx, 0, sizeof(ctx));
    ctx.v[0] = 5; ctx.v[1] = 6; ctx.v[2] = 7; ctx.v[3] = 8; ctx.v[4] = 9; ctx.v[5] = 10;
    CHECK_EQ(ctx_run("global wk2: u64\nhost.later(1, fn(e) { let t = 0\nfor x in e.v { t = t * 100 + x }\nwk2 += t })",
                     &ctx, "wk2", &v, &lf, __LINE__), 0);
    CHECK_EQ(v, 50607080910ull);
    CHECK_EQ(ctx_run("global wk3: u64\nhost.later(1, fn(e) { let t = 0\nlet u = 0\n"
                     "for x in e.v { t = t * 100 + x\n" U4 "}\nwk3 += t })",
                     &ctx, "wk3", &v, &lf, __LINE__), 0);
    CHECK_EQ(v, 50607080910ull);
    CHECK_EQ(ctx_run("global wk4: u64\nhost.later(1, fn(e) { for x in e.v { if x == 8 { break }\nwk4 += x } })",
                     &ctx, "wk4", &v, &lf, __LINE__), 0);
    CHECK_EQ(v, 18);

    /* what a walk is refused */
    REFUSE("let a: u64[4]\nfor x in a max 4 { }", 2, 12, "its count bounds it, with no max");
    REFUSE("let n = 4\nfor x in n { }", 2, 10, "for x in walks an array");
    REFUSE("for x in 0 { }", 1, 10, "for x in walks an array");
    REFUSE("for x in nowhere { }", 1, 10, "for x in walks an array");
    REFUSE("for i in 0 5 max 5 { }", 1, 12, "a range, a .. b max N, or an array to walk");
    REFUSE("let a: u64[4]\nfor x in a", 2, 11, "a range, a .. b max N, or an array to walk");
    REFUSE("global wk5: u64\nfor x in wk5 { }", 2, 10, "for x in walks an array");
    REFUSE("global wk6: u64\nhost.later(1, fn(e) { for x in e.x { } })", 2, 32, "for x in walks an array");
    REFUSE("let a: u64[4]\nfor x in a { x = 1 }", 2, 14, "a loop's own name is read, not assigned");
    REFUSE("let a: u64[4]\nfor x in a { x += 1 }", 2, 14, "a loop's own name is read, not assigned");
    REFUSE("let a: u64[4]\nfor a in a { }", 2, 1, "already in scope");
    REFUSE("let a: u64[4]\nfor x in a { for y in x { } }", 2, 23, "for x in walks an array");
    REFUSE("let a: u64[4]\nfor x, y in a { }", 2, 6, "walk a table");
    REFUSE("let a: u64[4]\nglobal wk7: u64\nhost.later(1, fn(e) { for x in a { wk7 += x } })", 3, 32,
           "not an array");
#undef U4
#undef U1
#undef HEAVY
}

/* `for x in [a, b, c]`: the list worked out once, in order, before the
   first pass; x each value in turn. Unrolled, a constant is a constant in
   its copy; repeated by the VM, the values are an array it reads untested. */
static void test_walk_list(void)
{
#define U1 "u += u * 3 + u * 5 + u * 7 + u * 11 + u * 13 + u * 17 + u * 19 + u * 23\n"
#define U4 U1 U1 U1 U1
    static const char *const both[] = {
        "let t = 0\nlet u = 0\nlet z = 4\nfor x in [1, z, -3, z * 10] { t = t * 10 + x\n%s }\nreturn t",
        /* worked out before the first pass: the body's writes come after */
        "let t = 0\nlet u = 0\nfor x in [t + 1, t + 2] { t += x * 100\n%s }\nreturn t",
        /* an index by x, proved where a copy knows it */
        "let h: u64[8]\nlet u = 0\nfor f in [1, 5, 7] { h[f] += f\n%s }\nreturn h[1] + h[5] * 10 + h[7] * 100",
        /* break, continue, and an else no pass reaches */
        "let t = 0\nlet u = 0\nfor x in [3, 4, 5, 6] { if x == 4 { continue }\nif x == 6 { break }\nt = t * 10 + x\n%s } else { t = 1 }\nreturn t",
        /* of s64, or of u64 when a value is one */
        "let t = 0\nlet u = 0\nfor x in [-1, 2] { if x < 0 { t += 1 }\n%s }\nreturn t",
        "let t = 0\nlet u = 0\nfor x in [-1, 2, 0xffffffffffffffff] { if x < 0 { t += 1 }\n%s }\nreturn t",
        /* inside an unrolled loop, values its copy knows */
        "let t = 0\nlet u = 0\nfor i in 0..3 max 3 { for x in [i, i * 10] { t = t * 10 + x\n%s } }\nreturn t",
        /* a value 8 bytes wide, past what an instruction's 32 bits carry */
        "let t = 0\nlet u = 0\nfor x in [0x123456789, 1] { t += x\n%s }\nreturn t",
    };
    static const int64_t want[] = { 1410, 300, 751, 35, 1, 0, 2040, 0x12345678a };
    char src[1024];
    uint64_t r;
    uint32_t i;

    for (i = 0; i < sizeof(both) / sizeof(both[0]); i++) {
        snprintf(src, sizeof(src), both[i], "");
        EVAL(src, (uint64_t)want[i]);
        snprintf(src, sizeof(src), both[i], U4);
        EVAL(src, (uint64_t)want[i]);
        CHECK(repeats_of(src, &r, __LINE__) >= 1);
    }
    CHECK_EQ(repeats_of("let t = 0\nfor x in [1, 2, 3] { t += x }\nreturn t", &r, __LINE__), 0);
    CHECK_EQ(r, 6);

    /* unrolled over constants, x is each: the same code as writing them out */
    CHECK_EQ(insns_of("let h: u64[8]\nfor f in [1, 5, 7] { h[f] += f }\nreturn h[5]", __LINE__),
             insns_of("let h: u64[8]\nh[1] += 1\nh[5] += 5\nh[7] += 7\nreturn h[5]", __LINE__));
    /* repeated, x is read with no test, as a walk over an array is */
    CHECK_EQ(insns_of("let t = 0\nlet u = 0\nfor x in [1, 2, 3] { t += x\n" U4 "}\nreturn t", __LINE__),
             insns_of("let a: u64[3] = [1, 2, 3]\nlet t = 0\nlet u = 0\nfor x in a { t += x\n" U4 "}\nreturn t",
                      __LINE__));
    /* a value an unrolled copy knows, past an array: a fault where it runs, as repeated */
    FAULTS("let h: u64[4]\nfor f in [1, 9] { h[f] += 1 }\nreturn 0", MOTH_LANG_RANGE);
    FAULTS("let h: u64[4]\nlet u = 0\nfor f in [1, 9] { h[f] += 1\n" U4 "}\nreturn 0", MOTH_LANG_RANGE);

    REFUSE("for x in [1, true] { }", 1, 14, "a list walked holds integers");
    REFUSE("for x in [1, 2] max 2 { }", 1, 17, "its count bounds it, with no max");
    REFUSE("for x in [1, 2] { x = 3 }", 1, 19, "a loop's own name is read, not assigned");
    REFUSE("let t = 0\nfor x in [1, 2] { t += 1 }\nreturn x", 3, 8, "no such name");
#undef U4
#undef U1
}

static void test_rolled(void)
{
    const char *in_host =
        "global g: u64\n"
        "host.later(1, fn(e) {\n"
        "    for i in 0..300 max 300 { g += e.x }\n"
        "    g += e.x * 1000000\n"
        "})\n";
    moth_lang_error e;
    moth_chunk *c;
    tuser u = { 0 };
    trec ctx;
    uint64_t r = 0;
    int rc = 0;

    /* a few copies unrolled, more repeated */
    CHECK_EQ(repeats_of("let s = 0\nfor i in 0..8 max 8 { s += i }\nreturn s", &r, __LINE__), 0);
    CHECK_EQ(r, 28);
    CHECK_EQ(repeats_of("let s = 0\nfor i in 0..300 max 300 { s += i }\nreturn s", &r, __LINE__), 1);
    CHECK_EQ(r, 299 * 300 / 2);
    CHECK_EQ(repeats_of("let s = 0\nfor i in 0..100 max 100 { for j in 0..100 max 100 { s += j } }\nreturn s",
                        &r, __LINE__), 2);
    CHECK_EQ(r, 100 * (99 * 100 / 2));
    /* a loop is weighed with the loops inside it as they compile: few
       copies of few copies unroll, and nested past that, the outer ones are
       repeated rather than refused for the instructions their copies would take */
    CHECK_EQ(repeats_of("let s = 0\nfor i in 0..3 max 4 { for j in 0..3 max 4 { s += 1 } }\nreturn s",
                        &r, __LINE__), 0);
    CHECK_EQ(r, 9);
    CHECK(repeats_of("let s = 0\nlet n = 2\nfor a in 0..n max 4 { for b in 0..n max 4 { "
                     "for c in 0..n max 4 { for d in 0..n max 4 { for e in 0..n max 4 { s += 1 } } } } }\n"
                     "return s", &r, __LINE__) != 0);
    CHECK_EQ(r, 32);
    CHECK(repeats_of("let s = 0\nlet n = 2\nfor a in 0..n max 4 { for b in 0..n max 4 { "
                     "for c in 0..n max 4 { for d in 0..n max 4 {\nfor e in 0..n max 4 { "
                     "for f in 0..n max 4 { for h in 0..n max 4 { for k in 0..n max 4 { s += 1 } } } } } } } }\n"
                     "return s", &r, __LINE__) != 0);
    CHECK_EQ(r, 256);
    /* a while's test is in each copy it is weighed by */
    EVAL("let s = 0\nlet n = 2\nfor a in 0..n max 4 { for b in 0..n max 4 { for c in 0..n max 4 {\n"
         "let k = 0\nwhile k < n max 4 { for d in 0..n max 4 { for e in 0..n max 4 { s += 1 } }\nk += 1 } } } }\n"
         "return s", 64);
    /* a range of two integers written as such is weighed by its span, and
       one whose bound is a name by its max */
    CHECK_EQ(repeats_of("let s = 0\nfor i in 0..2 max 300 { for j in 0..2 max 300 { s += 1 } }\nreturn s",
                        &r, __LINE__), 0);
    CHECK_EQ(r, 4);
    CHECK_EQ(repeats_of("let s = 0\nlet n = 2\nfor i in 0..n max 300 { s += 1 }\nreturn s", &r, __LINE__), 1);
    CHECK_EQ(r, 2);
    /* ranges: of values, empty, backward, signed, past what an immediate holds */
    EVAL("let n = 10\nlet s = 0\nfor i in 2..n max 300 { s += i }\nreturn s", 44);
    EVAL("let a = 3\nlet s = 0\nfor i in a..8 max 300 { s += i }\nreturn s", 3 + 4 + 5 + 6 + 7);
    EVAL("let a = 3\nlet n = 8\nlet s = 0\nfor i in a..n max 300 { s += i }\nreturn s", 25);
    EVAL("let n = 0\nlet s = 7\nfor i in 0..n max 300 { s += i }\nreturn s", 7);
    EVAL("let n = 2\nlet s = 7\nfor i in 5..n max 300 { s += i }\nreturn s", 7);
    EVAL("let s = 0\nfor i in -5..5 max 300 { s += i }\nreturn s", (uint64_t)-5);
    EVAL("let n = -3\nlet s = 0\nfor i in -6..n max 300 { s += i }\nreturn s", (uint64_t)(-6 - 5 - 4));
    EVAL("let s = 0\nfor i in 5000000000..5000000300 max 300 { s += i - 5000000000 }\nreturn s",
         299 * 300 / 2);
    /* a start past 32 bits, unrolled, its end a value: each copy's test holds its name in a register */
    EVAL("global n: u64\nn = 5000000002\nlet s = 0\nfor i in 5000000000..n max 4 { s += i - 4999999999 }\nreturn s",
         1 + 2);
    EVAL("global n: u64\nn = 5000000009\nlet s = 0\nfor i in 5000000000..n max 4 { s += 1 } else { s += 100 }\n"
         "return s", 104);
    EVAL("global n: s64\nn = BIG + 1\nlet s = 0\nfor i in BIG..n max 4 { s += 1 }\nreturn s", 1);
    /* break, continue, and a return from inside, at top level and in a function */
    EVAL("let s = 0\nfor i in 0..300 max 300 { if i == 7 { break }\ns += i }\nreturn s", 21);
    EVAL("let s = 0\nfor i in 0..300 max 300 { if i > 100 { continue }\ns += i }\nreturn s", 5050);
    EVAL("for i in 0..300 max 300 { if i == 9 { return i * 2 } }\nreturn 1", 18);
    EVAL("let s = 0\nfor i in 0..300 max 300 { s += 1 }\nreturn s", 300);
    EVAL("fn find(x: u64) -> u64 { for i in 0..300 max 300 { if i * i >= x { return i } }\nreturn 999 }\n"
         "return find(50) + find(100000) * 1000", 8 + 999 * 1000);
    EVAL("fn f(x: u64) { for i in 0..300 max 300 { if i == x { return } } }\nf(3)\nreturn 4", 4);
    EVAL("let s = 0\nfor i in 0..100 max 100 { for j in 0..100 max 100 { if j == i { break }\ns += 1 } }\n"
         "return s", 99 * 100 / 2);
    EVAL("for i in 0..100 max 100 { for j in 0..100 max 100 { if i * j == 1200 { return i * 1000 + j } } }\n"
         "return 0", 15 * 1000 + 80);
    /* while: its test before each copy */
    EVAL("let k = 0\nwhile k < 50 max 300 { k += 3 }\nreturn k", 51);
    EVAL("let k = 0\nwhile k < 50 max 300 { k += 3\nif k == 30 { break } }\nreturn k", 30);
    /* the else: where every copy ran, as unrolled */
    EVAL("let n = 1000\nlet c = 0\nfor i in 0..n max 300 { c += 1 } else { c += 10000 }\nreturn c", 10300);
    EVAL("let n = 300\nlet c = 0\nfor i in 0..n max 300 { c += 1 } else { c += 10000 }\nreturn c", 10300);
    EVAL("let n = 299\nlet c = 0\nfor i in 0..n max 300 { c += 1 } else { c += 10000 }\nreturn c", 299);
    EVAL("let n = 1000\nlet c = 0\nfor i in 0..n max 300 { c += 1\nif i == 5 { break } } else { c += 10000 }\n"
         "return c", 6);
    EVAL("let c = 0\nfor i in 0..400 max 300 { c += 1 } else { c += 10000 }\nreturn c", 10300);
    EVAL("let c = 0\nfor i in 0..300 max 300 { c += 1 } else { c += 10000 }\nreturn c", 300);
    EVAL("let c = 0\nwhile true max 300 { c += 1 } else { c += 5 }\nreturn c", 305);
    EVAL("let c = 0\nwhile c < 10 max 300 { c += 1 } else { c += 5 }\nreturn c", 10);
    /* the code around: its lets and arrays by the same slots, and the body's own */
    EVAL("let t: u8[256]\nfor i in 0..256 max 256 { t[i] = i + 1 }\nlet s = 0\n"
         "for i in 0..256 max 256 { s += t[i] }\nreturn s", 255 * 256 / 2);
    EVAL("let s = 0\nfor i in 0..300 max 300 { let d = i * 2\ns += d }\nreturn s", 299 * 300);
    EVAL("let s = 0\nlet q = 5\nfor i in 0..300 max 300 { s += q }\nreturn s + q", 1505);
    EVAL("fn sum(n: u64) -> u64 { let s = 0\nfor i in 0..n max 8 { s += i }\nreturn s }\n"
         "let s = 0\nfor i in 0..300 max 300 { s += sum(i & 7) }\nreturn s", 37 * 56 + 0 + 0 + 1 + 3);
    /* an index past its array, at run time */
    (void)eval_at("let t: u8[4]\nfor i in 0..300 max 300 { t[i] = 1 }\nreturn 0", __LINE__, &rc);
    CHECK(rc != 0);
    /* inside an else that leaves, with values held around it that are not read after */
    EVAL("global g: u64\nlet v = host.add3(1, 2, 3) + (host.read(9) else {\n"
         "for i in 0..300 max 300 { g += 1 }\nreturn g })\nreturn v", 300);
    EVAL("let v = host.add3(1, 2, 3) + (host.read(2) else { for i in 0..300 max 300 { }\nreturn 0 })\n"
         "return v", 6 + 12);

    /* in a function the host runs: the context in r6 at every call */
    c = compile(in_host, &e);
    CHECK(c != 0);
    if (c != 0) {
        const moth_prog *p = moth_chunk_prog(c, 1);
        uint32_t i, proved = 0, ctxreads = 0;

        CHECK_EQ(repeats(c, 1), 1);
        /* each read of e.x, in the body and after it, is one the load proved */
        for (i = 0; i < p->n; i++)
            if ((p->insns[i].op & 0x07) == 0x01 && (p->insns[i].regs >> 4) == 6) {
                ctxreads++;
                proved += (p->insns[i].op & 0xe0) == 0xa0;
            }
        CHECK_EQ(ctxreads, 2);
        CHECK_EQ(proved, 2);
        CHECK_EQ(top_run(c, &u, &r), 0);
        memset(&ctx, 0, sizeof(ctx));
        ctx.x = 3;
        CHECK_EQ(run_fn(c, 1, &ctx, 0, &r), 0);
        CHECK_EQ(value_of(c, "g"), 900 + 3000000);
        release(c);
    }

    /* what a run may take, and how deep */
    REFUSE("global g: u64\nfor i in 0..30000 max 30000 { for j in 0..30000 max 30000 { g += 1 } }", 0, 0,
           "longest run passes the steps a run may take");
    REFUSE("let s = 0\nlet n = 2\n"
           "for a in 0..n max 300 { for b in 0..n max 300 { for c in 0..n max 300 {\n"
           "for d in 0..n max 300 { for e in 0..n max 300 { for f in 0..n max 300 {\n"
           "for h in 0..n max 300 { for k in 0..n max 300 { for m in 0..n max 300 { s += 1 } } } } } } } } }\n"
           "return s", 0, 0, "past 8 deep");
    /* a loop in a function called inside loops holds an entry above theirs
       and its call's: refused at that loop, once the call makes it the ninth */
#define DEEP_F "fn f(x: u64) -> u64 { let s = 0\nfor i in 0..x max 300 { s += i }\nreturn s }\nlet n = 2\nlet s = 0\n"
    REFUSE(DEEP_F "for a in 0..n max 300 { for b in 0..n max 300 { for c in 0..n max 300 { "
           "for d in 0..n max 300 { for e in 0..n max 300 { for g in 0..n max 300 { "
           "for h in 0..n max 300 { s += f(n) } } } } } } }\nreturn s", 2, 1, "past 8 deep");
#undef DEEP_F
}

static void test_refusals(void)
{
    REFUSE("let x = 1\nlet x = 2", 2, 5, "already in scope");
    REFUSE("x = 1", 1, 1, "no such name");
    REFUSE("return \"s\"", 1, 8, "a string is compared with a u8 array");
    REFUSE("/* open", 1, 1, "does not end");
    REFUSE("5 / 0", 1, 3, "constant 0");
    REFUSE("let x = 1\nx + 1\nreturn 1", 2, 1, "nothing uses");
    REFUSE("return 1\nreturn true", 2, 1, "another type");
    REFUSE("percpu n: u64\nn += 1", 2, 1, "inside a function");
    EVAL("percpu n: u64\nreturn n", 0);                    /* summed at top level */
    REFUSE("percpu n: u64\nhost.idle(fn() { let x = n })", 2, 26, "lane(x) reads this lane's copy");
    REFUSE("percpu n: u64\nhost.idle(fn() { n = 1 })", 2, 18, "only adds");
    REFUSE("percpu n: bool", 1, 15, "u64 or an s64");
    REFUSE("percpu n: u64 = 3", 1, 15, "starts at 0");
    REFUSE("percpu n: u64\nglobal n: u64", 2, 8, "twice");
    REFUSE("host.idle(fn() { percpu m: u64 })", 1, 18, "top level");
    REFUSE("global g: u64\nhost.idle(fn() { g = g + 1 })", 2, 18, "+=");
    REFUSE("global g: u64\nhost.idle(fn() { let t = g; g = t * 2 })", 2, 29, "reads it, so = is not whole");
    REFUSE("global g: u64\nhost.idle(fn() { g = 1\n if g == 1 { host.put(0) } })", 3, 5, "reading it is not whole");
    REFUSE("global g: u64\nhost.later(1, fn(e) { if e.x == 0 { let t = g } else { g = 2 } })", 2, 56, "reads it");
    REFUSE("host.later(1, fn(e) { let y = e.z })", 1, 32, "no such field");
    REFUSE("host.later(1, fn(e) { let y = e.v(6) })", 1, 32, "outside the field's count");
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

/* Writes `head`, then `op` `term` `count` times, then `tail`, into buf. */
static const char *chain_of(char *buf, const char *head, const char *op, const char *term, int count,
                            const char *tail)
{
    int i, n = sprintf(buf, "%s", head);

    for (i = 0; i < count; i++)
        n += sprintf(buf + n, " %s %s", op, term);
    sprintf(buf + n, "%s", tail);
    return buf;
}

/* A chain of operators of one precedence, a + b - c …, or of one of && and
   ||, as long as the chunk holds: the compiler walks it in a loop, where
   parentheses and calls nest, each a level of LANG_MAX_EXPR. */
static void test_chain(void)
{
    char buf[8192];
    const char *p;
    uint32_t col;
    int n;

    /* constants fold, one operator after another */
    EVAL(chain_of(buf, "return 1", "+", "1", 199, ""), 200);
    /* a value of the run */
    EVAL(chain_of(buf, "let a = 3\nreturn a", "+", "a - 1", 60, ""), 123);
    EVAL(chain_of(buf, "let a = 3\nreturn a", "*", "a / a", 40, ""), 3);
    EVAL(chain_of(buf, "let a = 3\nreturn a * 2", "+", "a * 2 - a", 40, ""), 126);
    EVAL(chain_of(buf, "let a = 1\nreturn a", "|", "a << 40", 40, ""), (1ull << 40) | 1);
    n = sprintf(buf, "let a = 1\nreturn a");
    for (int i = 1; i <= 40; i++)
        n += sprintf(buf + n, " | a << %d", i);
    EVAL(buf, (1ull << 41) - 1);

    /* && and ||, from the first test to the last, each where it decides */
    EVAL(chain_of(buf, "let a = 1\nif a == 1", "&&", "a == 1", 60, " { return 7 }\nreturn 8"), 7);
    EVAL(chain_of(buf, "let a = 1\nif a == 2", "&&", "a == 1", 60, " { return 7 }\nreturn 8"), 8);
    EVAL(chain_of(buf, "let a = 1\nif a == 1", "&&", "a == 1", 60, " && a == 2 { return 7 }\nreturn 8"), 8);
    EVAL(chain_of(buf, "let a = 1\nif a == 2", "||", "a == 2", 60, " || a == 1 { return 7 }\nreturn 8"), 7);
    EVAL(chain_of(buf, "let a = 1\nif a == 1", "||", "a == 2", 60, " { return 7 }\nreturn 8"), 7);
    EVAL(chain_of(buf, "let a = 1\nif a == 2", "||", "a == 2", 60, " { return 7 }\nreturn 8"), 8);
    EVAL(chain_of(buf, "let a = 1\nif !(a == 2", "||", "a == 2", 60, ") { return 7 }\nreturn 8"), 7);
    EVAL(chain_of(buf, "let a = 1\nlet b = a == 1", "&&", "a == 1", 60, "\nif b { return 7 }\nreturn 8"), 7);
    EVAL(chain_of(buf, "let a = 1\nlet n = 0\nwhile n < 5", "&&", "a == 1", 60, " max 9 { n += 1 }\nreturn n"), 5);
    /* past the one that decides, nothing is worked out: 1 / z would end the run */
    EVAL(chain_of(buf, "let a = 1\nlet z = 0\nif a == 2", "||", "a == 1", 60,
                  " || 1 / z == 0 { return 7 }\nreturn 8"), 7);
    EVAL(chain_of(buf, "let a = 1\nlet z = 0\nif a == 1", "&&", "a == 2", 60,
                  " && 1 / z == 0 { return 7 }\nreturn 8"), 8);

    /* the operands run first to last: the first division by 0 ends it */
    chain_of(buf, "let z = 0\nreturn 1", "+", "1", 50, " + 1 / z + 2 / z");
    p = strchr(buf, '/');
    col = (uint32_t)(p - strchr(buf, '\n'));
    FAULTS_AT(buf, MOTH_LANG_DIV0, 2, col);

    /* in a function compiled once and called, and in a loop */
    EVAL(chain_of(buf, "fn ch1(a: u64) -> u64 { return a", "+", "a", 39, " }\nreturn ch1(2)"), 80);
    EVAL(chain_of(buf, "let s = 0\nfor i in 0..50 max 50 { s += i", "+", "i", 39, " }\nreturn s"), 49000);

    /* what looks into a chain sees its first operand */
    chain_of(buf, "global ch2: u64\nhost.later(1, fn(e) { ch2 = ch2", "+", "1", 40, " })");
    p = strstr(buf, "ch2 =");
    REFUSE(buf, 2, (uint32_t)(p - strchr(buf, '\n')), "another CPU can write it");
    REFUSE(chain_of(buf, "let ch3: u64[2] = [1, 2]\nch3 = [ch3[0]", "+", "1", 40, ", 0]"), 0, 0, "reads it");
    n = sprintf(buf, "host.later(1, fn(e) when e.x == 0");
    for (int i = 1; i <= 40; i++)
        n += sprintf(buf + n, " || e.x == %d", i);
    sprintf(buf + n, " { return 1 })");
    REFUSE(buf, 0, 0, "at most 16 tests");
    /* a when of a chain, each test where it is in it */
    n = sprintf(buf, "host.later(1, fn(e) when e.x == 0");
    for (int i = 1; i <= 15; i++)
        n += sprintf(buf + n, " || e.x == %d", i == 9 ? 99 : i);
    sprintf(buf + n, " { return 1 })");
    {
        trec t = { 0 };

        WHEN(buf, &t, 1);
        t.x = 9;
        WHEN(buf, &t, 0);
        t.x = 99;
        WHEN(buf, &t, 1);
        t.x = 15;
        WHEN(buf, &t, 1);
        t.x = 16;
        WHEN(buf, &t, 0);
    }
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

    /* a right-leaning chain, each operand in parentheses, past the limit */
    n = 0;
    for (i = 0; i < 40; i++)
        n += sprintf(buf + n, "1 + (");
    buf[n++] = '1';
    for (i = 0; i < 40; i++)
        buf[n++] = ')';
    buf[n] = 0;
    REFUSE(buf, 0, 0, "too deep");

    /* comparisons do not chain: each is a level */
    n = sprintf(buf, "return true");
    for (i = 0; i < 40; i++)
        n += sprintf(buf + n, " == true");
    REFUSE(buf, 0, 0, "too deep");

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
        moth_lang_limits small = { 8192, 0, 0, 0 };
        moth_lang_error e;
        moth_chunk *c;
        moth_state *s;

        n = 0;
        for (i = 0; i < 60; i++)
            n += sprintf(buf + n, "let v%d = %d + %d * %d\n", i, i, i, i);
        CHECK(new_state(&s, 1, 0, 1, 0) == 0);
        CHECK(moth_compile(&c, s, 0, buf, (size_t)n, &small, &A, &e) != 0);
        CHECK(e.what != 0 && strstr(e.what, "arena") != 0);
        moth_state_free(s, &A);
    }

    /* no limits at all: the defaults, as a zeroed one gives */
    {
        moth_lang_limits zero = { 0, 0, 0, 0 };
        moth_lang_error e;
        moth_chunk *c;
        moth_state *s;
        uint64_t r = 0;

        CHECK(new_state(&s, 1, 0, 1, 0) == 0);
        CHECK(moth_compile(&c, s, 0, "6 * 7", 5, 0, &A, &e) == 0);
        CHECK(top_run(c, 0, &r) == 0);
        CHECK_EQ(r, 42);
        moth_chunk_free(c, &A);
        CHECK(moth_compile(&c, s, 0, "6 * 7", 5, &zero, &A, &e) == 0);
        moth_chunk_free(c, &A);
        moth_state_free(s, &A);
    }

    /* the stack: what the counts allow, a small budget refuses, and a larger one takes */
    {
        moth_lang_limits tight = { 0, 1024, 0, 0 }, roomy = { 0, 64 << 10, 0, 0 };
        moth_lang_error e;
        moth_chunk *c;
        moth_state *s;

        n = 0;
        for (i = 0; i < 30; i++)
            buf[n++] = '(';
        buf[n++] = '1';
        for (i = 0; i < 30; i++)
            buf[n++] = ')';
        buf[n] = 0;
        CHECK(new_state(&s, 1, 0, 1, 0) == 0);
        CHECK(moth_compile(&c, s, 0, buf, (size_t)n, &tight, &A, &e) != 0);
        CHECK(e.what != 0 && strstr(e.what, "compiler's stack") != 0);
        CHECK(moth_compile(&c, s, 0, buf, (size_t)n, &roomy, &A, &e) == 0);
        moth_chunk_free(c, &A);
        moth_state_free(s, &A);
    }
}

/* Compiles against `s` in `space`, or fails the check naming the line. */
static moth_chunk *compile_in(moth_state *s, uint32_t space, const char *src, int line)
{
    moth_lang_error e;
    moth_chunk *c;

    checks++;
    if (moth_compile(&c, s, space, src, strlen(src), &lim, &A, &e) == 0)
        return c;
    fails++;
    printf("%s:%d: compile: %u:%u %s %.*s\n", __FILE__, line, e.line, e.col, e.what,
           (int)e.namelen, e.name ? e.name : "");
    return 0;
}

/* Runs the top level of what compiled against `s` in `space`; its answer. */
static uint64_t run_in(moth_state *s, uint32_t space, const char *src, int line)
{
    moth_chunk *c = compile_in(s, space, src, line);
    tuser u = { 0 };
    uint64_t r = 0xdeadbeef;

    if (c == 0)
        return r;
    checks++;
    if (top_run(c, &u, &r) != 0) {
        fails++;
        printf("%s:%d: the top level faulted\n", __FILE__, line);
    }
    chunk_done(c);
    return r;
}

/* Refused against `s` in `space`, at line:col, with `what` in the message. */
static void refuse_in(moth_state *s, uint32_t space, const char *src, uint32_t line, uint32_t col,
                      const char *what, int at)
{
    moth_lang_error e;
    moth_chunk *c;

    checks++;
    if (moth_compile(&c, s, space, src, strlen(src), &lim, &A, &e) == 0) {
        fails++;
        printf("%s:%d: compiled, but should not have\n", __FILE__, at);
        moth_chunk_free(c, &A);
        return;
    }
    if (strstr(e.what, what) == 0 || e.line != line || e.col != col) {
        fails++;
        printf("%s:%d: refused at %u:%u \"%s\", not %u:%u \"%s\"\n", __FILE__, at, e.line, e.col,
               e.what, line, col, what);
    }
}

#define RUN_SP(s, sp, src) run_in((s), (sp), (src), __LINE__)
#define RUN_IN(s, src) RUN_SP((s), 0, (src))
#define REFUSE_SP(s, sp, src, line, col, what) refuse_in((s), (sp), (src), (line), (col), (what), __LINE__)
#define REFUSE_IN(s, src, line, col, what) REFUSE_SP((s), 0, (src), (line), (col), (what))

static uint32_t state_names(const moth_state *s)
{
    moth_name nm;
    uint32_t i;

    for (i = 0; moth_state_name(s, i, &nm) == 0; i++)
        ;
    return i;
}

static void test_state(void)
{
    const char *first =
        "global n: u64\n"
        "percpu p: u64\n"
        "global h = host.later(1, fn(e) { n += 1; p += 1 })\n";
    const char *again =
        "global n: u64\n"
        "percpu p: u64\n"
        "global h = host.later(1, fn(e) { n += 10; p += 1 })\n";
    moth_name nm;
    uint32_t cpu;
    uint64_t r;
    moth_state *s;
    moth_chunk *a, *b;
    tuser u = { 0 };
    trec ctx;

    memset(&ctx, 0, sizeof(ctx));
    CHECK(new_state(&s, 3, 1, NCPU, 0) == 0);

    /* a counter goes on through a rerun; the program a host already holds
       writes the same slot as the new one */
    if ((a = compile_in(s, 0, first, __LINE__)) == 0)
        return;
    CHECK_EQ(top_run(a, &u, &r), 0);
    for (cpu = 0; cpu < 3; cpu++)
        CHECK_EQ(run_fn(a, 1, &ctx, cpu, &r), 0);
    if ((b = compile_in(s, 0, again, __LINE__)) == 0)
        return;
    CHECK_EQ(top_run(b, &u, &r), 0);
    CHECK_EQ(run_fn(b, 1, &ctx, 0, &r), 0);
    CHECK_EQ(run_fn(b, 1, &ctx, 3, &r), 0);
    CHECK_EQ(run_fn(a, 1, &ctx, 1, &r), 0);
    CHECK_EQ(state_value(s, "n"), 3 + 20 + 1);
    CHECK_EQ(state_value(s, "p"), 6);
    CHECK_EQ(state_value(s, "h"), 2);       /* the second host.later */
    chunk_done(a);
    chunk_done(b);

    /* a later chunk names them without declaring them */
    CHECK_EQ(RUN_IN(s, "return n"), 24);
    CHECK_EQ(RUN_IN(s, "return p"), 6);     /* the copies of four CPUs */
    CHECK_EQ(RUN_IN(s, "n += 1\nreturn n"), 25);
    CHECK_EQ(RUN_IN(s, "global n = 5\nreturn n"), 5);       /* kept, assigned */
    CHECK_EQ(RUN_IN(s, "global n: u64 = n + 1\nreturn n"), 6);
    CHECK_EQ(state_names(s), 3);
    CHECK(moth_state_name(s, 0, &nm) == 0 && nm.len == 1 && nm.name[0] == 'n' && nm.space == 0 &&
          nm.kind == MOTH_K_GLOBAL && nm.type == MOTH_V_U64 && nm.value == 6);
    CHECK(moth_state_name(s, 2, &nm) == 0 && nm.len == 1 && nm.name[0] == 'p' &&
          nm.kind == MOTH_K_PERCPU && nm.value == 6);
    /* found by its space and its whole name */
    CHECK(moth_state_find(s, 0, "p", 1, &nm) == 2 && nm.kind == MOTH_K_PERCPU && nm.value == 6);
    CHECK(moth_state_find(s, 0, "nn", 1, &nm) == 0 && nm.value == 6);
    CHECK_EQ(moth_state_find(s, 0, "nn", 2, &nm), -1);
    CHECK_EQ(moth_state_find(s, 1, "n", 1, &nm), -1);
    CHECK_EQ(moth_state_find(s, 0, "q", 1, &nm), -1);

    /* a name meets itself as another kind or type */
    REFUSE_IN(s, "global n: s64", 1, 8, "another type");
    REFUSE_IN(s, "global n = true", 1, 8, "another type");
    REFUSE_IN(s, "percpu n: u64", 1, 8, "as a global");
    REFUSE_IN(s, "global p: u64", 1, 8, "as a percpu value");
    REFUSE_IN(s, "percpu p: s64", 1, 8, "another type");
    REFUSE_IN(s, "global n: u64\nglobal n: u64", 2, 8, "twice");

    /* a refused chunk leaves no name and takes no slot: one slot is left */
    REFUSE_IN(s, "global z: u64\nreturn q", 2, 8, "no such name");
    REFUSE_IN(s, "return z", 1, 8, "no such name");
    CHECK_EQ(state_names(s), 3);
    REFUSE_IN(s, "global y: u64\nglobal z: u64", 2, 8, "no more globals");
    REFUSE_IN(s, "percpu q: u64", 1, 8, "no more percpu values");
    CHECK_EQ(state_names(s), 3);

    /* a top level that faults keeps what it stored, and its new names */
    {
        moth_chunk *c = compile_in(s, 0, "global f: u64 = 3\nlet z = 0\nf = 5 / z", __LINE__);

        if (c != 0) {
            CHECK(top_run(c, 0, &r) < 0);
            chunk_done(c);
        }
    }
    CHECK_EQ(RUN_IN(s, "return f"), 3);
    REFUSE_IN(s, "global y: u64", 1, 8, "no more globals");
    moth_state_free(s, &A);

    /* a state of no percpu value has no table for one, and any CPU runs */
    CHECK(new_state(&s, 1, 0, 0, 0) == 0);
    REFUSE_IN(s, "percpu q: u64", 1, 8, "no more percpu values");
    if ((a = compile_in(s, 0, "global g: u64\nhost.later(1, fn(e) { g += 1 })", __LINE__)) != 0) {
        CHECK_EQ(top_run(a, &u, &r), 0);
        CHECK_EQ(run_fn(a, 1, &ctx, 1000, &r), 0);
        CHECK_EQ(state_value(s, "g"), 1);
        chunk_done(a);
    }
    moth_state_free(s, &A);

    CHECK(new_state(&s, 1, 1, 0, 0) != 0);   /* percpu values need a CPU */
}

/* Runs the top level of `src` against `s`, which ends with the fault the
   language names `want`. */
static void faults_in(moth_state *s, const char *src, moth_lang_fault want, int line)
{
    moth_chunk *c = compile_in(s, 0, src, line);
    uint64_t r;

    if (c == 0)
        return;
    checks++;
    if (top_run(c, 0, &r) >= 0 || last.lang != want) {
        fails++;
        printf("%s:%d: the top level did not end with fault %d\n", __FILE__, line, (int)want);
    }
    moth_chunk_free(c, &A);
}

/* An array in the state: N slots one after another, of u64 or s64, written
   an element at a time as its kind says, read at top level, a percpu one
   summed over every CPU. */
static void test_state_arrays(void)
{
    const char *hist =
        "percpu lat: u64[8]\n"
        "global seen: u64[4]\n"
        "global hh = host.later(1, fn(e) { lat[e.x & 7] += 1; seen[e.x & 3] += e.x })\n";
    moth_state *s;
    moth_chunk *a;
    moth_name nm;
    tuser u = { 0 };
    trec ctx;
    uint64_t r, v;
    uint32_t i;

    memset(&ctx, 0, sizeof(ctx));
    CHECK(new_state(&s, 16, 9, NCPU, 0) == 0);

    /* a histogram: each CPU adds to its own copy, the top level reads the sum */
    if ((a = compile_in(s, 0, hist, __LINE__)) == 0)
        return;
    CHECK_EQ(top_run(a, &u, &r), 0);
    for (i = 0; i < 20; i++) {
        ctx.x = i;
        CHECK_EQ(run_fn(a, 1, &ctx, i % NCPU, &r), 0);
    }
    chunk_done(a);
    CHECK_EQ(RUN_IN(s, "return lat[3]"), 3);            /* 3, 11, 19 */
    CHECK_EQ(RUN_IN(s, "return lat[7]"), 2);
    CHECK_EQ(RUN_IN(s, "let t = 0\nfor i in 0..8 max 8 { t += lat[i] }\nreturn t"), 20);
    CHECK_EQ(RUN_IN(s, "let t = 0\nlet n = 8\nfor i in 0..n max 300 { t += lat[i] }\nreturn t"), 20);
    CHECK_EQ(RUN_IN(s, "let k = 5\nreturn lat[k]"), 2);
    CHECK_EQ(RUN_IN(s, "return seen[1]"), 1 + 5 + 9 + 13 + 17);
    CHECK_EQ(state_names(s), 3);
    /* the globals entered first, then the percpu value */
    CHECK(moth_state_name(s, 2, &nm) == 0 && nm.kind == MOTH_K_PERCPU && nm.count == 8 &&
          nm.type == MOTH_V_U64 && nm.value == 3);      /* 0, 8, 16 */
    CHECK(moth_state_elem(s, 2, 3, &v) == 0 && v == 3);
    CHECK(moth_state_elem(s, 2, 8, &v) != 0);
    CHECK(moth_state_name(s, 0, &nm) == 0 && nm.kind == MOTH_K_GLOBAL && nm.count == 4);
    CHECK(moth_state_elem(s, 0, 2, &v) == 0 && v == 2 + 6 + 10 + 14 + 18);
    CHECK(moth_state_name(s, 1, &nm) == 0 && nm.count == 0);
    CHECK(moth_state_elem(s, 1, 0, &v) == 0 && v == nm.value);  /* not an array: its value */
    CHECK(moth_state_elem(s, 1, 1, &v) != 0);
    CHECK(moth_state_elem(s, 3, 0, &v) != 0);

    /* a global's elements at top level, plainly; s64 ones read signed */
    CHECK_EQ(RUN_IN(s, "global sa: s64[3]\nsa[1] -= 7\nsa[2] = sa[1] * 2\nreturn sa[2]"), (uint64_t)-14);
    CHECK_EQ(RUN_IN(s, "return sa[1] < 0"), 1);
    CHECK_EQ(RUN_IN(s, "seen[0] |= 0x100\nseen[0] ^= 1\nreturn seen[0]"), (40 | 0x100) ^ 1);
    /* declared again with its type and count: kept, values and all */
    CHECK_EQ(RUN_IN(s, "global sa: s64[3]\nreturn sa[2]"), (uint64_t)-14);

    /* inside a function, a global's element by an atomic, or by = where the
       function does not read the array */
    if ((a = compile_in(s, 0, "host.later(1, fn(e) { sa[0] = 5; seen[e.x & 3] -= 1 })", __LINE__)) != 0) {
        CHECK_EQ(top_run(a, &u, &r), 0);
        ctx.x = 1;
        CHECK_EQ(run_fn(a, 1, &ctx, 0, &r), 0);
        chunk_done(a);
    }
    CHECK_EQ(RUN_IN(s, "return sa[0] + seen[1]"), 5 + 45 - 1);

    /* an index past the count: refused when it is a constant, a fault when
       it is a value or only an unrolled copy knows it */
    REFUSE_IN(s, "return lat[8]", 1, 11, "an index outside the array");
    faults_in(s, "let k = 8\nreturn lat[k]", MOTH_LANG_RANGE, __LINE__);
    faults_in(s, "let k = 0 - 1\nseen[k] = 1", MOTH_LANG_RANGE, __LINE__);
    faults_in(s, "let t = 0\nfor i in 0..9 max 9 { t += seen[i] }\nreturn t", MOTH_LANG_RANGE, __LINE__);

    /* what an array of the state is not */
    REFUSE_IN(s, "return seen", 1, 8, "read an element at a time");
    REFUSE_IN(s, "seen = 1", 1, 1, "written an element at a time");
    REFUSE_IN(s, "lat[0] += 1", 1, 1, "inside a function the host runs");
    REFUSE_IN(s, "host.later(1, fn(e) { lat[0] = 1 })", 1, 23, "only adds");
    REFUSE_IN(s, "host.later(1, fn(e) { return lat[0] })", 1, 30, "read summed at top level");
    REFUSE_IN(s, "host.later(1, fn(e) { seen[0] = seen[1] })", 1, 23, "use += -= |= &= ^=");
    REFUSE_IN(s, "host.later(1, fn(e) { seen[0] = 1; return seen[1] })", 1, 43, "sets it with =");
    REFUSE_IN(s, "host.later(1, fn(e) { swap(seen, 1) })", 1, 28, "not an array");
    REFUSE_IN(s, "global seen: u64[5]", 1, 8, "another type");
    REFUSE_IN(s, "global seen: u64", 1, 8, "another type");
    REFUSE_IN(s, "global sa: u64[3]", 1, 8, "another type");
    REFUSE_IN(s, "percpu lat: u64[8]\nglobal lat2: u8[2]", 2, 14, "u64 or s64");
    REFUSE_IN(s, "global big: u64[9]", 1, 8, "no more globals");   /* 16, and 8 taken */
    REFUSE_IN(s, "global z: u64[0]", 1, 15, "N from 1 to 65535");
    REFUSE_IN(s, "global z: u64[2] = 1", 1, 18, "starts at 0");
    moth_state_free(s, &A);

    /* slots given again: an array takes a run of free ones, at 0, and none
       when the free ones are not one after another */
    CHECK(new_state(&s, 4, 0, 1, 0) == 0);
    CHECK_EQ(RUN_SP(s, 1, "global a3: u64[3]\na3[2] = 9\nreturn a3[2]"), 9);
    CHECK_EQ(RUN_SP(s, 2, "global one: u64 = 1\nreturn one"), 1);
    moth_state_forget(s, 1, &A);                        /* slots 0, 1, 2 free */
    CHECK_EQ(RUN_SP(s, 3, "global b2: u64[2]\nglobal c1: u64\nreturn b2[0] + b2[1] + c1"), 0);
    moth_state_forget(s, 3, &A);
    moth_state_forget(s, 2, &A);                        /* all free again */
    CHECK_EQ(RUN_SP(s, 4, "global x1: u64 = 1\nglobal gap: u64\nglobal x2: u64 = 2\nreturn x1"), 1);
    moth_state_forget(s, 4, &A);
    /* four names in slots 0 to 3; forgetting the second and the fourth
       leaves two free, not one after another */
    CHECK_EQ(RUN_SP(s, 5, "global k0: u64\nreturn k0"), 0);
    CHECK_EQ(RUN_SP(s, 6, "global k1: u64\nreturn k1"), 0);
    CHECK_EQ(RUN_SP(s, 7, "global k2: u64\nreturn k2"), 0);
    CHECK_EQ(RUN_SP(s, 6, "global k3: u64\nreturn k3"), 0);
    moth_state_forget(s, 6, &A);
    REFUSE_SP(s, 8, "global two: u64[2]", 1, 8, "no more globals");
    CHECK_EQ(RUN_SP(s, 8, "global l1: u64[1]\nglobal l3: u64\nreturn l1[0] + l3"), 0);
    moth_state_free(s, &A);
}

/* One thread's runs of one function, every one on lane 0. */
typedef struct lane_job {
    const moth_prog *prog;
    uint32_t runs, bad;
} lane_job;

static void *lane_runs(void *arg)
{
    lane_job *j = arg;
    moth_exec x;
    trec ctx;
    uint64_t r;
    uint32_t i;

    memset(&ctx, 0, sizeof(ctx));
    for (i = 0; i < j->runs; i++) {
        memset(&x, 0, sizeof(x));
        x.prog = j->prog;
        x.ctx = &ctx;
        ctx.x = i;
        if (moth_run(&x, &r) != 0)
            j->bad++;
    }
    return 0;
}

/* The atomics among a program's instructions, the load's proved ones too. */
static uint32_t atomics_in(const moth_prog *p)
{
    uint32_t i, n = 0;

    for (i = 0; i < p->n; i++)
        n += p->insns[i].op == (ISA_STX | ISA_ATOMIC | ISA_DW) ||
             p->insns[i].op == (ISA_STX | ISA_PROVEN_X | ISA_DW);
    return n;
}

/* A percpu add is an atomic, so threads that share a lane lose no add; in a
   state whose host owns its lanes it is plain, and means the same on one
   thread. */
static void test_lanes(void)
{
    enum { THREADS = 4, RUNS = 20000 };
    const char *src =
        "percpu lc: u64\n"
        "percpu ld: s64\n"
        "percpu la: u64[2]\n"
        "global lg: u64\n"
        "host.later(1, fn(e) { lc += 1; ld -= 1; la[e.x & 1] += 2; lg += 1 })\n";
    moth_state *s, *plain;
    moth_chunk *a, *b;
    tuser u = { 0 };
    pthread_t th[THREADS];
    lane_job job[THREADS];
    uint64_t r;
    uint32_t i;

    CHECK(new_state(&s, 1, 1, 1, 2) != 0);       /* no such flag */
    CHECK(new_state(&s, 4, 4, NCPU, 0) == 0);
    CHECK(new_state(&plain, 4, 4, NCPU, MOTH_LANES_OWNED) == 0);
    if ((a = compile_in(s, 0, src, __LINE__)) == 0 || (b = compile_in(plain, 0, src, __LINE__)) == 0)
        return;
    /* the four adds by an atomic each, where the host owning its lanes leaves only the global's */
    CHECK_EQ(atomics_in(moth_chunk_prog(a, 1)), 4);
    CHECK_EQ(atomics_in(moth_chunk_prog(b, 1)), 1);
    CHECK_EQ(top_run(a, &u, &r), 0);

    for (i = 0; i < THREADS; i++) {
        job[i].prog = moth_chunk_prog(a, 1);
        job[i].runs = RUNS;
        job[i].bad = 0;
        CHECK(pthread_create(&th[i], 0, lane_runs, &job[i]) == 0);
    }
    for (i = 0; i < THREADS; i++) {
        CHECK(pthread_join(th[i], 0) == 0);
        CHECK_EQ(job[i].bad, 0);
    }
    chunk_done(a);
    chunk_done(b);
    CHECK_EQ(RUN_IN(s, "return lc"), THREADS * RUNS);
    CHECK_EQ(RUN_IN(s, "return ld"), (uint64_t)-(int64_t)(THREADS * RUNS));
    CHECK_EQ(RUN_IN(s, "return la[0] + la[1]"), 2 * THREADS * RUNS);
    CHECK_EQ(RUN_IN(s, "return la[0]"), THREADS * RUNS);
    CHECK_EQ(RUN_IN(s, "return lg"), THREADS * RUNS);
    moth_state_free(s, &A);
    moth_state_free(plain, &A);
}

static moth_fn *kept_of(moth_state *s, const char *src, moth_chunk **c, int line);

/* A thread that gives a function values in no order, and is answered the
   largest so far: `fell`, the answers less than the one before, and `below`,
   those less than the value just given. */
typedef struct max_job {
    const moth_fn *fn;
    uint32_t lane, bad, fell, below;
    uint64_t most;
} max_job;

static void *max_runs(void *arg)
{
    max_job *j = arg;
    uint64_t h = 88172645463325252ull + j->lane, was = 0;
    moth_result r;
    trec ctx;
    moth_input in = { &ctx, j->lane, 0 };
    uint32_t i;

    memset(&ctx, 0, sizeof(ctx));
    for (i = 0; i < 100000; i++) {
        h ^= h << 13;
        h ^= h >> 7;
        h ^= h << 17;
        /* every other one larger than those before it, so that threads meet */
        ctx.x = i & 1 ? h % 1000 : 4ull * i + j->lane;
        j->most = ctx.x > j->most ? ctx.x : j->most;
        if (moth_fn_run(j->fn, &in, &r) != 0)
            j->bad++;
        j->fell += r.answer < was;
        j->below += r.answer < ctx.x;
        was = r.answer;
    }
    return 0;
}

/* The largest value seen, as LANGUAGE.md §7 writes it: it never falls as
   threads give theirs, and is none less than one just given, nor at the end
   than any, unless one was given up, which the else counts; and a swap takes
   it and starts again. */
static void test_keep_max(void)
{
    const char *src =
        "global slowest: u64\n"
        "global missed: u64\n"
        "fn keep_max(v: u64) {\n"
        "    let t = slowest\n"
        "    while t < v max 8 {\n"
        "        if cas(slowest, t, v) { return }\n"
        "        t = slowest\n"
        "    } else { missed += 1 }\n"
        "}\n"
        "host.later(1, fn(e) { keep_max(e.x); return slowest })\n";
    max_job job[NCPU];
    pthread_t th[NCPU];
    uint64_t most = 0, left;
    uint32_t below = 0;
    moth_state *s;
    moth_chunk *c;
    moth_fn *f;
    uint32_t i;

    CHECK(new_state(&s, 4, 0, NCPU, 0) == 0);
    f = kept_of(s, src, &c, __LINE__);
    for (i = 0; i < NCPU; i++) {
        job[i] = (max_job){ .fn = f, .lane = i };
        CHECK(pthread_create(&th[i], 0, max_runs, &job[i]) == 0);
    }
    for (i = 0; i < NCPU; i++) {
        CHECK(pthread_join(th[i], 0) == 0);
        CHECK_EQ(job[i].bad, 0);
        CHECK_EQ(job[i].fell, 0);
        below += job[i].below;
        most = job[i].most > most ? job[i].most : most;
    }
    left = RUN_IN(s, "return slowest");
    CHECK(left <= most);
    CHECK((left == most && below == 0) || RUN_IN(s, "return missed") != 0);
    CHECK_EQ(RUN_IN(s, "return swap(slowest, 0)"), left);
    CHECK_EQ(RUN_IN(s, "return slowest"), 0);
    chunk_done(c);
    moth_state_free(s, &A);
}

/* A thread that writes 0 and then every bit, or one that reads, and counts
   what it reads that is neither. */
typedef struct whole_job {
    const moth_fn *fn;
    uint32_t writes, bad, torn;
} whole_job;

static void *whole_runs(void *arg)
{
    whole_job *j = arg;
    moth_result r;
    trec ctx;
    moth_input in = { &ctx, 0, 0 };
    uint32_t i;

    memset(&ctx, 0, sizeof(ctx));
    for (i = 0; i < 100000; i++) {
        ctx.x = j->writes && (i & 1) ? UINT64_MAX : 0;
        if (moth_fn_run(j->fn, &in, &r) != 0)
            j->bad++;
        j->torn += !j->writes && r.answer != 0;
    }
    return 0;
}

/* A write of a global is whole, and a read of one: a thread sees another's
   value or the one before it, never a part of each. By name, whose access
   the load proves, and by an index it does not know. */
static void test_whole(void)
{
    static const char *const src[][2] = {
        { "global wh: u64\nhost.later(1, fn(e) { wh = e.x })",
          "host.later(1, fn(e) { let t = wh; if t != 0 && t + 1 != 0 { return 1 }\nreturn 0 })" },
        { "global wa: u64[4]\nhost.later(1, fn(e) { wa[e.x & 1] = e.x; wa[~e.x & 1] = e.x })",
          "host.later(1, fn(e) { let t = wa[(e.x + 1) & 3]; if t != 0 && t + 1 != 0 { return 1 }\nreturn 0 })" },
    };
    whole_job job[2];
    pthread_t th[2];
    moth_chunk *c[2];
    moth_state *s;
    uint32_t i, k;

    for (k = 0; k < sizeof(src) / sizeof(src[0]); k++) {
        CHECK(new_state(&s, 4, 0, NCPU, 0) == 0);
        for (i = 0; i < 2; i++)
            job[i] = (whole_job){ .fn = kept_of(s, src[k][i], &c[i], __LINE__), .writes = i == 0 };
        for (i = 0; i < 2; i++)
            CHECK(pthread_create(&th[i], 0, whole_runs, &job[i]) == 0);
        for (i = 0; i < 2; i++) {
            CHECK(pthread_join(th[i], 0) == 0);
            CHECK_EQ(job[i].bad, 0);
            CHECK_EQ(job[i].torn, 0);
        }
        chunk_done(c[0]);
        chunk_done(c[1]);
        moth_state_free(s, &A);
    }
}

/* Two writes reach another thread in the order they were made where the
   second is a swap and a swap takes it (LANGUAGE.md §7): `n` is never more
   than what is then read of `sent`, which was written first and only rises. */
static void *sent_runs(void *arg)
{
    whole_job *j = arg;
    moth_result r;
    trec ctx;
    moth_input in = { &ctx, 0, 0 };
    uint32_t i;

    memset(&ctx, 0, sizeof(ctx));
    for (i = 1; i <= 300000; i++) {
        ctx.x = i;
        if (moth_fn_run(j->fn, &in, &r) != 0)
            j->bad++;
        j->torn += !j->writes && r.answer != 0;
    }
    return 0;
}

static void test_sent(void)
{
    whole_job job[2];
    pthread_t th[2];
    moth_chunk *c[2];
    moth_state *s;
    uint32_t i;

    CHECK(new_state(&s, 4, 0, NCPU, 0) == 0);
    job[0] = (whole_job){ .writes = 1, .fn = kept_of(s, "global sent: u64\nglobal ready: u64\n"
        "host.later(1, fn(e) { sent = e.x; swap(ready, e.x) })", &c[0], __LINE__) };
    job[1] = (whole_job){ .fn = kept_of(s,
        "host.later(1, fn(e) { let n = swap(ready, 0); if sent < n { return 1 }\nreturn 0 })", &c[1], __LINE__) };
    for (i = 0; i < 2; i++)
        CHECK(pthread_create(&th[i], 0, sent_runs, &job[i]) == 0);
    for (i = 0; i < 2; i++) {
        CHECK(pthread_join(th[i], 0) == 0);
        CHECK_EQ(job[i].bad, 0);
        CHECK_EQ(job[i].torn, 0);
    }
    chunk_done(c[0]);
    chunk_done(c[1]);
    moth_state_free(s, &A);
}

/* A thread adding on one lane, counting the runs it starts and those it ends. */
typedef struct sum_job {
    const moth_prog *prog;
    uint32_t lane, runs, bad;
    uint64_t *started, *ended;
} sum_job;

static void *sum_runs(void *arg)
{
    sum_job *j = arg;
    moth_exec x;
    trec ctx;
    uint64_t r;
    uint32_t i;

    memset(&ctx, 0, sizeof(ctx));
    for (i = 0; i < j->runs; i++) {
        memset(&x, 0, sizeof(x));
        x.prog = j->prog;
        x.ctx = &ctx;
        x.lane = j->lane;
        ctx.x = i;
        __atomic_add_fetch(j->started, 1, __ATOMIC_SEQ_CST);
        if (moth_run(&x, &r) != 0)
            j->bad++;
        __atomic_add_fetch(j->ended, 1, __ATOMIC_SEQ_CST);
    }
    return 0;
}

/* L9: a percpu value summed at top level is the sum of every add made to it.
   Threads add on every lane at once, two on each where the adds are atomics
   and one on each where the host owns its lanes, while the top level reads
   the sum: each read holds at least the adds of every run that had ended
   before it and at most those of every run that had started by its end, no
   read is less than the one before, and once the threads stop it is the
   count the host kept. */
static void test_lane_sum(void)
{
    enum { RUNS = 20000, MAXT = 2 * NCPU };
    const char *src =
        "percpu sc: u64\n"
        "percpu sa: u64[2]\n"
        "host.later(1, fn(e) { sc += 1; sa[e.x & 1] += 2 })\n";
    uint32_t owned;

    for (owned = 0; owned < 2; owned++) {
        uint32_t nthreads = owned ? NCPU : MAXT, i, reads = 0;
        uint64_t started = 0, ended = 0, last = 0, r;
        moth_state *s;
        moth_chunk *c, *rd;
        tuser u = { 0 };
        pthread_t th[MAXT];
        sum_job job[MAXT];
        moth_result res;
        int bad = 0;

        CHECK(new_state(&s, 4, 4, NCPU, owned ? MOTH_LANES_OWNED : 0) == 0);
        if ((c = compile_in(s, 0, src, __LINE__)) == 0 || (rd = compile_in(s, 0, "return sc", __LINE__)) == 0)
            return;
        CHECK_EQ(top_run(c, &u, &r), 0);
        for (i = 0; i < nthreads; i++) {
            job[i].prog = moth_chunk_prog(c, 1);
            job[i].lane = i % NCPU;
            job[i].runs = RUNS;
            job[i].bad = 0;
            job[i].started = &started;
            job[i].ended = &ended;
            CHECK(pthread_create(&th[i], 0, sum_runs, &job[i]) == 0);
        }
        while (__atomic_load_n(&ended, __ATOMIC_SEQ_CST) < (uint64_t)nthreads * RUNS) {
            uint64_t low = __atomic_load_n(&ended, __ATOMIC_SEQ_CST), high;

            if (moth_chunk_run(rd, 0, &res) != 0)
                bad++;
            high = __atomic_load_n(&started, __ATOMIC_SEQ_CST);
            if (res.answer < low || res.answer > high || res.answer < last)
                bad++;
            last = res.answer;
            reads++;
        }
        for (i = 0; i < nthreads; i++) {
            CHECK(pthread_join(th[i], 0) == 0);
            CHECK_EQ(job[i].bad, 0);
        }
        CHECK_EQ(bad, 0);
        CHECK(reads > 0);
        CHECK_EQ(ended, (uint64_t)nthreads * RUNS);
        CHECK_EQ(RUN_IN(s, "return sc"), ended);
        CHECK_EQ(RUN_IN(s, "return sa[0] + sa[1]"), 2 * ended);
        CHECK_EQ(RUN_IN(s, "return sa[0]"), ended);
        chunk_done(rd);
        chunk_done(c);
        moth_state_free(s, &A);
    }
}

/* lane(x) and lane(h[i]): inside a function, this lane's copy of a percpu
   value, what the runs on this lane added; the same whether the host owns
   its lanes or not. */
static void test_lane_read(void)
{
    static const uint32_t lanes[] = { 0, 1, 0, 3 };
    static const uint64_t xs[] = { 5, 2, 5, 6 }, want[] = { 5001, 2001, 10002, 6001 };
    const char *src =
        "percpu lr: u64\n"
        "percpu lh: u64[4]\n"
        "global lseen: u64\n"
        "host.later(1, fn(e) { lr += e.x; lh[e.x & 3] += 1; lseen = lane(lr) * 1000 + lane(lh[e.x & 3]) })\n";
    uint32_t owned, i;

    for (owned = 0; owned < 2; owned++) {
        moth_state *s;
        moth_chunk *c;
        tuser u = { 0 };
        moth_result res;
        trec ctx;
        uint64_t r;

        CHECK(new_state(&s, 4, 8, NCPU, owned ? MOTH_LANES_OWNED : 0) == 0);
        if ((c = compile_in(s, 0, src, __LINE__)) == 0) {
            moth_state_free(s, &A);
            return;
        }
        CHECK_EQ(top_run(c, &u, &r), 0);
        CHECK_EQ(u.nkept, 1);
        memset(&ctx, 0, sizeof(ctx));
        for (i = 0; i < 4 && u.nkept == 1; i++) {
            moth_input in = { &ctx, lanes[i], 0 };

            ctx.x = xs[i];
            CHECK_EQ(moth_fn_run(u.fn[0], &in, &res), 0);
            CHECK_EQ(state_value(s, "lseen"), want[i]);
        }
        /* at top level, the sum of every lane's */
        CHECK_EQ(RUN_IN(s, "return lr"), 18);
        CHECK_EQ(RUN_IN(s, "return lh[1] + lh[2]"), 4);

        /* a constant index, proved; one of the run, tested */
        CHECK_EQ(RUN_IN(s, "global lk: u64\nhost.later(1, fn(e) { lk = lane(lh[3]) + lane(lh[2]) })"), 0);
        REFUSE_IN(s, "host.later(1, fn(e) { lseen = lane(lh[4]) })", 1, 38, "an index outside the array");

        /* what it is not */
        REFUSE_IN(s, "return lane(lr)", 1, 8, "inside a function");
        REFUSE_IN(s, "host.later(1, fn(e) { lseen = lr })", 1, 31, "lane(x) reads this lane's");
        REFUSE_IN(s, "host.later(1, fn(e) { lseen = lh[0] })", 1, 31, "lane(h[i]) reads this lane's");
        REFUSE_IN(s, "host.later(1, fn(e) { lseen = lane(lk) })", 1, 36, "a percpu value");
        REFUSE_IN(s, "host.later(1, fn(e) { lseen = lane(lh) })", 1, 36, "an element at a time");
        REFUSE_IN(s, "host.later(1, fn(e) { lseen = lane(1) })", 1, 36, "a percpu value");
        REFUSE_IN(s, "host.later(1, fn(e) { lseen = lane() })", 1, 31, "takes one percpu value");
        REFUSE_IN(s, "host.later(1, fn(e) { lseen = lane(lr, lr) })", 1, 31, "takes one percpu value");
        REFUSE_IN(s, "fn lane(v: u64) -> u64 { return v }", 1, 1, "one of the language's own functions");
        chunk_done(c);
        moth_state_free(s, &A);
    }

    /* an index past the array, from the run: the run ends there */
    {
        trec t;
        uint64_t v;
        moth_lang_fault lf;

        memset(&t, 0, sizeof(t));
        t.x = 9;
        CHECK(ctx_run("percpu lq: u64[4]\nglobal lqs: u64\nhost.later(1, fn(e) { lqs = lane(lq[e.x]) })",
                      &t, "lqs", &v, &lf, __LINE__) < 0);
        CHECK_EQ(lf, MOTH_LANG_RANGE);
    }
}

/* A function belongs to its chunk: the state holds values, not code. */
static void test_fn_per_chunk(void)
{
    moth_state *s;

    CHECK(new_state(&s, 4, 0, NCPU, 0) == 0);

    /* a chunk's own function, and no name of it in the state */
    CHECK_EQ(RUN_IN(s, "fn weigh(v: u64) -> u64 { return v * 3 }\nreturn weigh(4)"), 12);
    CHECK_EQ(state_names(s), 0);

    /* a later chunk does not see it */
    REFUSE_IN(s, "return weigh(4)", 1, 8, "no such function");

    /* two chunks of one space each have a weigh of their own */
    CHECK_EQ(RUN_IN(s, "fn weigh(v: u64) -> u64 { return v + 1 }\nreturn weigh(4)"), 5);
    CHECK_EQ(RUN_IN(s, "fn weigh(v: u64) -> u64 { return v + 2 }\nreturn weigh(4)"), 6);

    /* a global may take the name a chunk's function had, and the other way
       around is refused only while that global is in the state */
    CHECK_EQ(RUN_IN(s, "global weigh: u64 = 7\nreturn weigh"), 7);
    REFUSE_IN(s, "fn weigh(v: u64) -> u64 { return v }\nreturn weigh(4)", 1, 1, "in the state");

    /* what chunks share is the state's values and the provider's functions */
    CHECK_EQ(RUN_IN(s, "fn twice(v: u64) -> u64 { return v + weigh }\nreturn twice(1)"), 8);
    moth_state_free(s, &A);
}

/* A host function's name is one name, dots and all: there is no library. */
static void test_dotted_name(void)
{
    /* the part before the dot is nothing on its own */
    REFUSE("return host", 1, 8, "no such name");
    REFUSE("let h = host\nreturn 1", 1, 9, "no such name");

    /* and a chunk may use it for a name of its own, which neither hides the
       host's function nor is reached by it */
    EVAL("let host = 2\nreturn host.read(1) else 9", 11);
    EVAL("let host = 2\nreturn host", 2);
    EVAL("fn host(v: u64) -> u64 { return v }\nreturn host(3) + host.read(1) else 9", 14);

    /* a dot after a name the chunk does have is a host function not called */
    REFUSE("let a = 2\nreturn a.x", 2, 9, "is a library function");
    REFUSE("global dg: u64 = 1\nreturn dg.x", 2, 10, "is a library function");

    /* and so is a host function named without being called: it is no value */
    REFUSE("return host.read", 1, 12, "is a library function");
    REFUSE("let f = host.read\nreturn 1", 1, 13, "is a library function");
}

static void test_spaces(void)
{
    moth_state *s;
    moth_chunk *a;
    tuser u = { 0 };
    trec ctx;
    uint64_t r;

    memset(&ctx, 0, sizeof(ctx));
    CHECK(new_state(&s, 5, 2, NCPU, 0) == 0);

    /* one name in two spaces is two names, of any types */
    CHECK_EQ(RUN_SP(s, 1, "global n: u64 = 5\npercpu p: u64\nreturn n"), 5);
    CHECK_EQ(RUN_SP(s, 2, "global n: s64 = -1\nglobal p = true\nreturn n"), (uint64_t)-1);
    CHECK_EQ(space_value(s, 1, "n"), 5);
    CHECK_EQ(space_value(s, 2, "n"), (uint64_t)-1);
    CHECK_EQ(space_value(s, 2, "p"), 1);
    REFUSE_SP(s, 3, "return n", 1, 8, "no such name");

    /* a function of space 1 writes space 1's */
    if ((a = compile_in(s, 1, "host.later(1, fn(e) { n += 1; p += 1 })", __LINE__)) == 0)
        return;
    CHECK_EQ(top_run(a, &u, &r), 0);
    CHECK_EQ(run_fn(a, 1, &ctx, 0, &r), 0);
    CHECK_EQ(space_value(s, 1, "n"), 6);
    CHECK_EQ(space_value(s, 1, "p"), 1);
    CHECK_EQ(space_value(s, 2, "n"), (uint64_t)-1);

    /* forgotten, the names are gone; declared again, they are new and start at 0.
       The program still held writes the old slot, which no name has */
    moth_state_forget(s, 1, &A);
    moth_state_forget(s, 9, &A);
    CHECK_EQ(state_names(s), 2);
    CHECK_EQ(space_value(s, 1, "n"), 0xbad);
    REFUSE_SP(s, 1, "return n", 1, 8, "no such name");
    CHECK_EQ(RUN_SP(s, 1, "global n: u64\nreturn n"), 0);
    CHECK_EQ(run_fn(a, 1, &ctx, 0, &r), 0);
    CHECK_EQ(space_value(s, 1, "n"), 0);
    CHECK_EQ(space_value(s, 2, "n"), (uint64_t)-1);
    chunk_done(a);

    /* the table has given every slot, and the old n's and p's, which no name
       and no chunk holds now, go to new names, starting at 0 */
    CHECK_EQ(RUN_SP(s, 4, "global a: u64 = 1\nreturn a"), 1);
    CHECK_EQ(RUN_SP(s, 4, "global b: u64\nreturn b"), 0);
    CHECK_EQ(RUN_SP(s, 4, "percpu q: u64\npercpu w: u64\nreturn q + w"), 0);
    REFUSE_SP(s, 4, "global c: u64", 1, 8, "no more globals");
    REFUSE_SP(s, 4, "percpu e: u64", 1, 8, "no more percpu values");
    moth_state_free(s, &A);
}

/* A slot goes to another name once no name and no chunk holds it: a chunk
   freed after its names are forgotten gives them back, and one still held
   keeps them, whatever its programs may yet write. */
static void test_slot_reuse(void)
{
    moth_state *s;
    moth_chunk *a, *b;
    tuser u = { 0 };
    trec ctx;
    uint64_t r;
    uint32_t cpu;

    memset(&ctx, 0, sizeof(ctx));
    CHECK(new_state(&s, 2, 1, NCPU, 0) == 0);

    /* a unit that is loaded, run, and unloaded, again and again, each time
       in a space of its own: past the table's size */
    for (cpu = 0; cpu < 8; cpu++) {
        if ((a = compile_in(s, 10 + cpu,
                            "global hits: u64 = 7\nglobal seen: u64\npercpu lane: u64\n"
                            "host.later(1, fn(e) { hits += 1; seen = 1; lane += 1 })", __LINE__)) == 0)
            break;
        memset(&u, 0, sizeof(u));                   /* what the host kept of the last */
        CHECK_EQ(top_run(a, &u, &r), 0);
        CHECK_EQ(run_fn(a, 1, &ctx, cpu % NCPU, &r), 0);
        CHECK_EQ(space_value(s, 10 + cpu, "hits"), 8);
        CHECK_EQ(space_value(s, 10 + cpu, "seen"), 1);
        CHECK_EQ(space_value(s, 10 + cpu, "lane"), 1);
        chunk_done(a);
        moth_state_forget(s, 10 + cpu, &A);
    }
    CHECK_EQ(state_names(s), 0);

    /* forgotten while a chunk that names it is held: the slot stays the old
       name's, and a new one does not get it until the chunk is freed */
    if ((a = compile_in(s, 1, "global old: u64\npercpu op: u64\n"
                              "host.later(1, fn(e) { old += 1; op += 1 })", __LINE__)) == 0)
        return;
    CHECK_EQ(top_run(a, &u, &r), 0);
    moth_state_forget(s, 1, &A);
    CHECK_EQ(RUN_SP(s, 2, "global one: u64 = 4\nreturn one"), 4);
    REFUSE_SP(s, 2, "global two: u64", 1, 8, "no more globals");
    REFUSE_SP(s, 2, "percpu tp: u64", 1, 8, "no more percpu values");
    CHECK_EQ(run_fn(a, 1, &ctx, 0, &r), 0);         /* writes a slot no name has */
    CHECK_EQ(run_fn(a, 1, &ctx, NCPU - 1, &r), 0);
    CHECK_EQ(space_value(s, 2, "one"), 4);

    /* a second chunk that names a name holds its slot too: forgotten, the
       slot waits for the last of them */
    if ((b = compile_in(s, 2, "host.later(1, fn(e) { one += 1 })", __LINE__)) == 0)
        return;
    CHECK_EQ(top_run(b, &u, &r), 0);
    moth_state_forget(s, 2, &A);
    chunk_done(a);                         /* old's and op's slots are free */
    CHECK_EQ(RUN_SP(s, 3, "global two: u64\npercpu tp: u64\nreturn two + tp"), 0);
    REFUSE_SP(s, 3, "global three: u64", 1, 8, "no more globals");
    CHECK_EQ(run_fn(b, 1, &ctx, 0, &r), 0);
    CHECK_EQ(space_value(s, 3, "two"), 0);          /* b writes one's slot, not two's */
    chunk_done(b);
    CHECK_EQ(RUN_SP(s, 3, "global three: u64\nreturn three"), 0);

    /* a refused chunk holds nothing: a slot it would have taken is still free */
    moth_state_forget(s, 3, &A);
    REFUSE_SP(s, 4, "global x1: u64\nglobal x2: u64\nreturn nope", 3, 8, "no such name");
    CHECK_EQ(RUN_SP(s, 4, "global x1: u64 = 1\nglobal x2: u64 = 2\nreturn x1 + x2"), 3);
    moth_state_free(s, &A);
}

static void test_else(void)
{
    const char *src =
        "global total: u64\n"
        "global misses: u64\n"
        "global last: u64\n"
        "host.later(1, fn(e) {\n"
        "    let v = host.read(e.x) else {\n"
        "        misses += 1\n"
        "        if err == 14 { last = e.x; return }\n"
        "        return\n"
        "    }\n"
        "    total += v\n"
        "})\n"
        "host.later(2, fn(e) { return host.read(e.x) else 0 })\n";
    moth_lang_error e;
    moth_chunk *c;
    tuser u = { 0 };
    trec ctx;
    uint64_t r;

    /* a value, a return, a block with err */
    EVAL("let n = host.read(3) else 0\nreturn n", 13);
    EVAL("let n = host.read(9) else 99\nreturn n", 99);
    EVAL("let n = host.read(2) else return 7\nreturn n", 12);
    EVAL("let n = host.read(9) else return 7\nreturn n", 7);
    EVAL("global lost: u64\nlet n = host.read(9) else { lost += 1; return err }\nreturn n", 14);
    EVAL("let n = host.read(9) else {\n    if err == 14 { return 1 } else if err == 2 { return 2 } else { return 3 }\n}\nreturn n", 1);
    EVAL("let n = host.read(9) else { let t = err * 2; return t }\nreturn 0", 28);
    /* else takes a unary */
    EVAL("let a = 1\nreturn a + host.read(9) else 5", 6);
    EVAL("return host.read(1) else 0 + 100", 111);
    EVAL("return host.add3(host.read(1) else 0, host.read(9) else 100, 1)", 112);
    EVAL("let a = 1; let b = 2; let c = 3; let d = 4; let e = 5\n"
         "return a + (b + (c + (d + (e + host.read(9) else 50))))", 65);
    /* a call that answers nothing, and one whose last parameter is left out */
    EVAL("host.check(2) else return 5\nreturn 6", 6);
    EVAL("host.check(3) else return 5\nreturn 6", 5);
    EVAL("host.check(3) else { return err }\nreturn 0", 0x103);
    EVAL("host.check(2, 1) else { return err }\nreturn 0", 0x102);
    /* err is the block's own */
    EVAL("let err = 3\nlet n = host.read(9) else { return err }\nreturn 0", 14);
    EVAL("let err = 3\nlet n = host.read(1) else { return err }\nreturn err", 3);

    c = compile(src, &e);
    CHECK(c != 0);
    if (c == 0) {
        printf("  %u:%u %s %.*s\n", e.line, e.col, e.what, (int)e.namelen, e.name ? e.name : "");
        return;
    }
    CHECK_EQ(top_run(c, &u, &r), 0);
    memset(&ctx, 0, sizeof(ctx));
    ctx.x = 2;
    CHECK_EQ(run_fn(c, 1, &ctx, 0, &r), 0);
    ctx.x = 20;
    CHECK_EQ(run_fn(c, 1, &ctx, 1, &r), 0);
    ctx.x = 5;
    CHECK_EQ(run_fn(c, 1, &ctx, 2, &r), 0);
    CHECK_EQ(value_of(c, "total"), 12 + 15);
    CHECK_EQ(value_of(c, "misses"), 1);
    CHECK_EQ(value_of(c, "last"), 20);
    CHECK_EQ(moth_chunk_result(c, 2), MOTH_V_U64);
    ctx.x = 9;
    CHECK_EQ(run_fn(c, 2, &ctx, 0, &r), 0);
    CHECK_EQ(r, 0);
    ctx.x = 1;
    CHECK_EQ(run_fn(c, 2, &ctx, 0, &r), 0);
    CHECK_EQ(r, 11);
    release(c);

    REFUSE("host.read(1)", 1, 1, "say what then with else");
    REFUSE("let n = host.add3(1, 2, 3) else 0", 1, 33, "only a call that can fail");
    REFUSE("let n = u8(300) else 0", 1, 22, "only a call that can fail");
    REFUSE("global lost: u64\nlet n = host.read(9) else { lost = 1 }", 2, 27, "must leave");
    REFUSE("let n = host.read(9) else { if err == 1 { return 1 } }", 1, 27, "must leave");
    REFUSE("let n = host.read(9) else {}", 1, 27, "must leave");
    REFUSE("host.check(1) else 0", 1, 20, "answers nothing");
    REFUSE("let n = host.read(9) else true", 1, 27, "another type");
    REFUSE("let n = host.wide(1, 2, 3, 4, 5) else 0", 1, 9, "at most 4");
    REFUSE("let n = host.read(9) else break", 1, 27, "break is inside a loop");
    REFUSE("let x = 1\nlet y = x else 0", 2, 11, "else follows a call");
    REFUSE("let n = host.read(9) else { global g: u64; return }", 1, 29, "top level");
}

static void test_u8_array(void)
{
    const char *src =
        "global hits: u64\n"
        "global misses: u64\n"
        "host.later(1, fn(e) {\n"
        "    let p: u8[32]\n"
        "    host.cstr(e.x, p) else { misses += 1; return }\n"
        "    if starts(p, \"/data/\") || p == \"/system/bin/sh\" { hits += 1 }\n"
        "})\n";
    moth_lang_error e;
    moth_chunk *c;
    tuser u = { 0 };
    trec ctx;
    uint64_t r;
    int i;

    /* a whole string, and a prefix, across the 8-byte words */
    EVAL("let b: u8[32]\nlet n = host.cstr(0, b) else 0\nif b == \"/system/bin/sh\" { return n }\nreturn 0", 14);
    EVAL("let b: u8[32]\nhost.cstr(0, b) else return false\nreturn b != \"/system/bin/s\"", 1);
    EVAL("let b: u8[32]\nhost.cstr(0, b) else return false\nreturn b == \"/system/bin/shx\"", 0);
    EVAL("let b: u8[32]\nhost.cstr(0, b) else return false\nreturn starts(b, \"/system\")", 1);
    EVAL("let b: u8[32]\nhost.cstr(0, b) else return false\nreturn starts(b, \"/system/\")", 1);
    EVAL("let b: u8[32]\nhost.cstr(0, b) else return false\nreturn starts(b, \"/system/bin/sh/\")", 0);
    EVAL("let b: u8[32]\nhost.cstr(0, b) else return false\nreturn starts(b, \"/data\")", 0);
    EVAL("let b: u8[32]\nhost.cstr(0, b) else return false\nreturn starts(b, \"\\x2fsys\")", 1);
    /* a string that fills the array has no 0 after it; one cut short is a prefix */
    EVAL("let b: u8[17]\nhost.cstr(1, b) else return false\nreturn b == \"/data/local/tmp/x\"", 1);
    EVAL("let b: u8[8]\nlet n = host.cstr(1, b) else 0\nif b == \"/data/lo\" { return n * 10 + 1 }\nreturn n * 10", 81);
    EVAL("let b: u8[8]\nhost.cstr(1, b) else return false\nreturn starts(b, \"/data\")", 1);
    /* filled again, shorter: the 0 ends it */
    EVAL("let b: u8[32]\nhost.cstr(1, b) else return false\nhost.cstr(0, b) else return false\nreturn b == \"/system/bin/sh\"", 1);
    EVAL("let b: u8[32]\nhost.cstr(2, b) else return false\nreturn (b == \"\") && starts(b, \"\")", 1);
    EVAL("let b: u8[32]\nreturn b == \"\"", 1);                          /* zeros */
    EVAL("let b: u8[16]\nhost.cstr(7, b) else { return err }\nreturn 0", 2);
    EVAL("let a = 1; let b = 2; let s: u8[16]\nhost.cstr(0, s) else return 9\n"
         "if starts(s, \"/sys\") { return a + b + 1 }\nreturn 0", 4);
    /* a string fills an array where it is declared, and where it is assigned */
    EVAL("let b: u8[32] = \"/system/bin/sh\"\nreturn b == \"/system/bin/sh\"", 1);
    EVAL("let b: u8[14] = \"/system/bin/sh\"\nreturn b == \"/system/bin/sh\"", 1);
    EVAL("let b: u8[32] = \"/data/\"\nreturn starts(b, \"/data\")", 1);
    EVAL("let b: u8[32] = \"\"\nreturn b == \"\"", 1);
    EVAL("let b: u8[8]\nb = \"/data/lo\"\nreturn b == \"/data/lo\"", 1);
    EVAL("let b: u8[4] = \"abc\"\nreturn b[0] * 1000 + b[2] * 10 + b[3]", 97 * 1000 + 99 * 10);
    /* every byte past the string is a zero, so a shorter one ends the old */
    EVAL("let b: u8[32] = \"/data/local/tmp/x\"\nb = \"/sys\"\nreturn b == \"/sys\"", 1);
    EVAL("let b: u8[32] = \"ab\"\nreturn b[2] + b[23] + b[31]", 0);
    EVAL("let b: u8[32] = \"/data/local/tmp/x\"\nb = \"/sys\"\nreturn b[16] + b[23] + b[31]", 0);
    /* the bytes a block gave back are zeroed past the string too */
    EVAL("if true { let p: u8[16] = \"/data/local/tmp\"\nif p[14] == 0 { return 9 } }\n"
         "let q: u8[16] = \"ab\"\nreturn q[2] + q[14] + q[15]", 0);
    /* in a function the host runs, and a let of a loop, once a copy */
    EVAL("let s = 0\nfor i in 0..3 max 3 { let b: u8[8] = \"abc\"\ns += b[0] + i }\nreturn s", 3 * 97 + 3);
    EVAL(SUM_FN "let b: u8[8] = \"abcd\"\nlet n = sum(b[1])\nreturn n + b[3]", 28 + 100);

    /* every byte of it, a high one and a zero inside it alike */
    EVAL("let b: u8[4] = \"\\xff\\xfe\\xfd\\xfc\"\nreturn b[0] * 1000000 + b[1] * 10000 + b[2] * 100 + b[3]",
         255000000 + 254 * 10000 + 253 * 100 + 252);
    EVAL("let b: u8[4] = \"a\\x00b\"\nreturn b[0] * 100 + b[1] * 10 + b[2]", 97 * 100 + 98);

    /* a string the array cannot hold, and anything else, is refused */
    REFUSE("let b: u8[4] = \"abcde\"", 1, 16, "longer than the array");
    REFUSE("let b: u8[4]\nb = \"abcde\"", 2, 5, "longer than the array");
    REFUSE("let b: u64[4] = \"ab\"", 1, 17, "an array of u8");
    REFUSE("let b: u8[4] = 1", 1, 16, "a string or a list fills an array");
    REFUSE("let b: u8[4] = \"ab\" == \"ab\"", 1, 16, "a string or a list fills an array");
    REFUSE("let b: u8[4]\nlet p: u8[4]\nb = p", 3, 5, "a string or a list fills an array");
    REFUSE("let b: u8[4]\nb += \"ab\"", 2, 1, "take an integer");
    REFUSE("global g: u8[4] = \"ab\"", 1, 11, "an array in the state is of u64 or s64");

    /* a stack slot a call gave back is zeroed for an array declared on it */
    EVAL("let a = 1; let b = 2; let c = 3; let d = 4; let e = 5\n"
         "if a + (b + (c + (d + (e + host.add3(7, 7, 1))))) == 0 { return false }\n"
         "let s: u8[8]\nreturn s == \"\"", 1);

    c = compile(src, &e);
    CHECK(c != 0);
    if (c == 0) {
        printf("  %u:%u %s %.*s\n", e.line, e.col, e.what, (int)e.namelen, e.name ? e.name : "");
        return;
    }
    CHECK_EQ(top_run(c, &u, &r), 0);
    memset(&ctx, 0, sizeof(ctx));
    for (i = 0; i < 4; i++) {
        ctx.x = (uint64_t)i;
        CHECK_EQ(run_fn(c, 1, &ctx, 0, &r), 0);
    }
    CHECK_EQ(value_of(c, "hits"), 2);
    CHECK_EQ(value_of(c, "misses"), 1);
    release(c);

    REFUSE("let b: u8[8] = 1", 1, 16, "a string or a list fills an array");
    REFUSE("global b: u8[8]", 1, 11, "an array in the state is of u64 or s64");
    REFUSE("let b: u8[0]", 1, 11, "no more than 256 bytes");
    REFUSE("let b: u8[257]", 1, 11, "no more than 256 bytes");
    REFUSE("let a: u8[256]\nlet b: u8[256]\nlet c = 1", 3, 5, "512-byte stack");
    REFUSE("let b: u8[4]\nreturn b == \"hello\"", 2, 13, "longer than the array");
    REFUSE("let b: u8[4]\nreturn b", 2, 8, "an array is indexed");
    REFUSE("let x = 1\nreturn x == \"a\"", 2, 8, "compared with a u8 array by name");
    REFUSE("let b: u8[4]\nreturn starts(b)", 2, 8, "starts takes a u8 array and a string");
    REFUSE("let b: u8[4]\nlet c: u8[4]\nreturn b == c", 3, 8, "an array is indexed");
    REFUSE("let n = host.cstr(0, 5) else 0", 1, 22, "a u8 array by name goes here");
    REFUSE("let b: u8[4]\nlet n = host.two(b, b, 1) else 0", 2, 9, "at most 4 registers");
    REFUSE("let x: u8 = 1", 1, 8, "widths at a store");
    REFUSE("let b: u8[8]\nhost.idle(fn() { return starts(b, \"a\") })", 2, 32, "not an array");
}

/* A host function that takes an array of s64: its address and how many it
   holds, of a u64 one too, as a list is one unless its every value is an
   s64, and nothing of either where it is left out. */
static void test_s64_array(void)
{
    static const trec ctx = { 5, { 1, 40 }, -3 };
    moth_lang_fault lf;
    uint64_t v;

    EVAL("let a: s64[3] = [1, 2, 3]\nreturn host.call(0, 1, a) else -1", 123);
    EVAL("let a = [1, 2, 3]\nreturn host.call(0, 1, a) else -1", 123);
    EVAL("let a = [-1, -2]\nreturn host.call(0, 1, a) else -1", -12);
    EVAL("let a: u64[2] = [4, 5]\nreturn host.call(0, 1, a) else -1", 45);
    EVAL("let a = [host.add3(1, 2, 3), 7]\nreturn host.call(0, 1, a) else -1", 67);     /* a u64 list */
    EVAL("let a = [0xffffffffffffffff]\nreturn host.call(0, 1, a) else 9", -1);
    /* how many: its N, the zeros of it too */
    EVAL("let a: s64[1]\nreturn host.call(0, 0, a) else -1", 1);
    EVAL("let a: s64[32] = [1]\nreturn host.call(0, 0, a) else -1", 32);
    EVAL("let a: s64[4] = [7]\nreturn host.call(0, 1, a) else -1", 7000);
    /* left out, address 0 and count 0, after a call that had both */
    EVAL("let a = [1, 2]\nlet n = host.call(0, 0, a) else -1\nreturn n * 10 + (host.call(0, 0) else -1)", 20);
    EVAL("host.call(0, 7) else { return err }\nreturn 0", 7);
    /* it has no answer: its error goes past the four registers before it */
    EVAL("let a = [1, 2]\nhost.call(0, 9, a) else { return err }\nreturn 0", 9);
    EVAL("let a = [1, 2]\nreturn (host.call(0, 9, a) else 30) + a[1]", 32);
    /* what the host writes is read back, by an s64 array and by a u64 one */
    EVAL("let a: s64[4]\nlet t = host.call(-5, 2, a) else 0\nreturn t * 100 + a[0] * 10 + a[3]", -1400 - 50 - 2);
    EVAL("let b = 3\nlet a: u64[2]\nlet c = 4\nhost.call(8, 2, a) else return 0\n"
         "return b * 1000 + a[0] * 100 + a[1] * 10 + c", 3000 + 800 + 90 + 4);
    /* one for each pass, unrolled and repeated by the VM; one filled by a loop */
    EVAL("let s = 0\nfor i in 0..3 max 3 { let a = [i, i + 1]\ns += host.call(0, 1, a) else 0 }\nreturn s", 36);
    EVAL("let s = 0\nfor i in 0..3 max 300 { let a = [i, i + 1]\ns += host.call(0, 1, a) else 0 }\nreturn s", 36);
    EVAL("let a: s64[8]\nfor i in 0..8 max 8 { a[i] = i }\nreturn host.call(0, 1, a) else -1", 1234567);
    /* in a function with a name, inlined and called */
    EVAL("fn f(n: u64) -> s64 { let a = [n, 2]\nreturn host.call(0, 1, a) else 0 }\nreturn f(4)", 42);
    EVAL("fn f(n: u64) -> s64 { let a = [n, 2]\nfor i in 0..n max 300 { a[1] += 1 }\n"
         "return host.call(0, 1, a) else 0 }\nlet b = [1, 1]\nlet r = f(4)\nreturn r * 100 + (host.call(0, 1, b) else 0)",
         4611);

    /* in a function the host runs, whose values are in registers where they
       fit: the array is on the stack as the call reads it, and after */
    CHECK_EQ(ctx_run("global g: s64\nhost.later(1, fn(e) {\nlet a: s64[3]\na[0] = e.x\na[e.v(0)] = 4\n"
                     "a[2] = a[0] + 1\nlet r = host.call(0, 1, a) else -1\na[0] = 9\ng = r * 10 + a[0]\n})",
                     &ctx, "g", &v, &lf, __LINE__), 0);
    CHECK_EQ(v, 5469);
    CHECK_EQ(ctx_run("global g: s64\nhost.later(1, fn(e) {\nlet a = [e.s, e.x]\nlet k = e.v(1)\n"
                     "host.call(k, 2, a) else return\ng = a[0] * 100 + a[1]\n})",
                     &ctx, "g", &v, &lf, __LINE__), 0);
    CHECK_EQ(v, 4041);

    /* another width, whichever takes it, and what is no array of a let */
    REFUSE("let a: s32[2]\nlet n = host.call(0, 1, a) else 0", 2, 25, "takes an array of s64 or u64");
    REFUSE("let a: u8[8]\nlet n = host.call(0, 1, a) else 0", 2, 25, "takes an array of s64 or u64");
    REFUSE("let a: s64[2]\nlet n = host.cstr(0, a) else 0", 2, 22, "takes an array of u8");
    REFUSE("let n = host.call(0, 1, 5) else 0", 1, 25, "an s64 or u64 array by name goes here");
    REFUSE("let n = host.call(0, 1, [1, 2]) else 0", 1, 25, "an s64 or u64 array by name goes here");
    REFUSE("global g: s64[2]\nlet n = host.call(0, 1, g) else 0", 2, 25, "an s64 or u64 array by name goes here");
    REFUSE("let a = [1, 2]\nhost.idle(fn() { return host.call(0, 1, a) else 0 })", 2, 41, "not an array");
    REFUSE("let a = [1, 2]\nlet n = host.call(0, 1, a, a) else 0", 2, 9, "wrong number of arguments");
}

/* moth_chunk_where: a fault the language names is placed at the operation
   that made it, as a refusal there would be, however its loop compiles and
   wherever its function is called; a run that ends otherwise is not. */
static void test_fault_where(void)
{
    moth_lang_error e;
    moth_chunk *c, *d;
    moth_exec x;
    trec r;
    uint64_t v;
    uint32_t l = 0, k = 0;

    FAULTS_AT("let d = host.add3(0, 0, 0)\nreturn 10 / d", MOTH_LANG_DIV0, 2, 11);
    FAULTS_AT("let d = host.add3(0, 0, 0)\nreturn 10 % d", MOTH_LANG_DIV0, 2, 11);
    FAULTS_AT("let a: u64[4]\nlet i = host.add3(4, 0, 0)\nreturn a[i]", MOTH_LANG_RANGE, 3, 9);
    /* a copy of an unrolled loop that knows its divisor or index, and the loop the VM repeats */
    FAULTS_AT("let t = 0\nfor i in 0..4 max 4 { t += 100 / i }\nreturn t", MOTH_LANG_DIV0, 2, 32);
    FAULTS_AT("let t = 0\nfor i in 0..4 max 300 { t += 100 / i }\nreturn t", MOTH_LANG_DIV0, 2, 34);
    FAULTS_AT("let a: u64[4]\nfor i in 0..8 max 8 { a[i] = 1 }\nreturn 0", MOTH_LANG_RANGE, 2, 24);
    FAULTS_AT("let a: u64[4]\nfor i in 0..8 max 300 { a[i] = 1 }\nreturn 0", MOTH_LANG_RANGE, 2, 26);
    /* in a function's body: inlined, called, and in a loop the VM repeats inside one called */
    FAULTS_AT("fn q(x: u64) -> u64 { return 100 / x }\nreturn q(host.add3(0, 0, 0))",
              MOTH_LANG_DIV0, 1, 34);
    FAULTS_AT("fn q(x: u64) -> u64 {\n    let t = 0\n    for i in 0..2 max 2 { t += i }\n"
              "    return t / x\n}\nreturn 1 + q(host.add3(0, 0, 0))", MOTH_LANG_DIV0, 4, 14);
    FAULTS_AT("fn q(x: u64) -> u64 {\n    let t = 0\n    for i in 0..300 max 300 { t += 100 / x }\n"
              "    return t\n}\nreturn 1 + q(host.add3(0, 0, 0))", MOTH_LANG_DIV0, 3, 40);

    /* a function the host runs: each fault at its own line */
    c = compile("host.later(1, fn(e) {\n    let y = e.v(e.x)\n    return y / e.s\n})", &e);
    d = compile("return 1", &e);
    CHECK(c != 0 && d != 0);
    if (c == 0 || d == 0) {
        release(c);
        release(d);
        return;
    }
    memset(&r, 0, sizeof(r));
    memset(&x, 0, sizeof(x));
    x.prog = moth_chunk_prog(c, 1);
    x.ctx = &r;
    r.x = 6;
    CHECK(moth_run(&x, &v) < 0 && moth_lang_fault_of(&x) == MOTH_LANG_RANGE);
    CHECK_EQ(moth_chunk_where(c, &x, &l, &k), 1);
    CHECK_EQ(l, 2);
    CHECK_EQ(k, 14);
    CHECK_EQ(moth_chunk_where(d, &x, &l, &k), 0);      /* another chunk's program */
    r.x = 0;
    CHECK(moth_run(&x, &v) < 0 && moth_lang_fault_of(&x) == MOTH_LANG_DIV0);
    CHECK_EQ(moth_chunk_where(c, &x, &l, &k), 1);
    CHECK_EQ(l, 3);
    CHECK_EQ(k, 14);
    r.s = 2;
    CHECK_EQ(moth_run(&x, &v), 0);
    CHECK_EQ(moth_chunk_where(c, &x, &l, &k), 0);      /* a run that ends */
    release(c);
    release(d);

    /* one with a block, whose copy comes before its body: a fault in the
       body and in a function compiled for it, each at its own line */
    c = compile("fn q(x: u64) -> u64 {\n    let t = 0\n    for i in 0..2 max 2 { t += i }\n"
                "    return t / x\n}\nlet a = host.add3(2, 0, 0)\nlet b = host.add3(3, 0, 0)\n"
                "host.later(1, fn(e) {\n    let y = q(e.x) + a\n    return y / (e.s - b)\n})", &e);
    CHECK(c != 0);
    if (c == 0)
        return;
    {
        tuser u = { 0 };
        moth_input in = { &r, 0, 0 };
        moth_result res;

        CHECK_EQ(top_run(c, &u, &v), 0);
        CHECK_EQ(moth_chunk_cap_size(c, 1), 16);
        CHECK_EQ(u.nkept, 1);
        memset(&r, 0, sizeof(r));
        if (u.nkept == 1) {
            CHECK(moth_fn_run(u.fn[0], &in, &res) < 0 && res.lang == MOTH_LANG_DIV0);
            CHECK_EQ(res.line, 4);
            CHECK_EQ(res.col, 14);
            r.x = 1;
            r.s = 3;
            CHECK(moth_fn_run(u.fn[0], &in, &res) < 0 && res.lang == MOTH_LANG_DIV0);
            CHECK_EQ(res.line, 10);
            CHECK_EQ(res.col, 14);
            r.s = 4;
            CHECK_EQ(moth_fn_run(u.fn[0], &in, &res), 0);
            CHECK_EQ(res.answer, 3);
            CHECK_EQ(res.line, 0);      /* a run that ends */
        }
    }
    release(c);
}

/* moth_fn_keep keeps only a function the running chunk made, with the block
   it has, and copies the block: the host's register may then change. */
static void test_fn_keep(void)
{
    moth_lang_error e;
    moth_chunk *c = compile("global fk1: u64\nlet a = host.add3(5, 0, 0)\n"
                            "host.later(1, fn(e) { fk1 += a\nreturn a })", &e);
    moth_env env = { 0 };
    moth_prog p = { 0 };
    moth_exec x;
    moth_fn *f = 0;
    moth_input in = { 0, 0, 0 };
    moth_result r;
    uint64_t block[1] = { 7 };
    trec ctx = { 0 };

    CHECK(c != 0);
    if (c == 0)
        return;
    memset(&x, 0, sizeof(x));
    x.prog = moth_chunk_prog(c, 0);
    CHECK_EQ(moth_chunk_cap_size(c, 1), 8);
    CHECK_EQ(moth_fn_keep(&f, &x, 0, (uintptr_t)block, &A), -1);      /* the top level */
    CHECK_EQ(moth_fn_keep(&f, &x, 2, (uintptr_t)block, &A), -1);      /* no such program */
    CHECK_EQ(moth_fn_keep(&f, &x, 1, 0, &A), -1);                     /* its block missing */
    CHECK(f == 0);
    p.env = &env;
    x.prog = &p;
    CHECK_EQ(moth_fn_keep(&f, &x, 1, (uintptr_t)block, &A), -1);      /* not a chunk's run */
    x.prog = moth_chunk_prog(c, 0);
    CHECK_EQ(moth_fn_keep(&f, &x, 1, (uintptr_t)block, &A), 0);
    block[0] = 9;                       /* the copy is the function's */
    in.ctx = &ctx;
    if (f != 0) {
        CHECK_EQ(moth_fn_run(f, &in, &r), 0);
        CHECK_EQ(r.answer, 7);
        CHECK_EQ(value_of(c, "fk1"), 7);
        CHECK_EQ(moth_fn_result(f), MOTH_V_U64);     /* host.add3 answers a u64 */
        moth_fn_free(f, &A);
    }
    release(c);
}

/* The fields of its context function `k` the host kept reads, by
   moth_fn_reads; 0xbad when it compiled to none. */
static uint64_t reads_at(const char *src, uint32_t k, int line)
{
    moth_lang_error e;
    moth_chunk *c = compile(src, &e);
    tuser u = { 0 };
    uint64_t a, m = 0xbad;

    checks++;
    if (c == 0) {
        fails++;
        printf("%s:%d: compile: %u:%u %s\n", __FILE__, line, e.line, e.col, e.what);
        return m;
    }
    if (top_run(c, &u, &a) != 0 || k >= u.nkept) {
        fails++;
        printf("%s:%d: the host kept no function %u\n", __FILE__, line, k);
    } else {
        m = moth_fn_reads(u.fn[k]);
    }
    release(c);
    return m;
}

#define READS(src, want) CHECK_EQ(reads_at((src), 0, __LINE__), (want))
#define READS_OF(src, k, want) CHECK_EQ(reads_at((src), (k), __LINE__), (want))

/* Every field of its context a function may read, named by moth_fn_reads:
   its body's, its when's, the clauses the host is not given among them,
   and none it does not name. A field of more than 63 is bit 63. */
static void test_reads(void)
{
    enum { X = 1 << 0, V = 1 << 1, S_ = 1 << 2, NAME = 1 << 3, TAG = 1 << 4, LABEL = 1 << 5,
           TAIL = 1 << 6, X8 = 1 << 7 };
    moth_lang_error e;
    moth_chunk *c;
    const moth_test *w;
    uint32_t i, n;

    for (i = 0; i < MANY; i++) {
        snprintf(many_names[i], sizeof(many_names[i]), "f%u", i);
        many_fields[i] = (moth_field){ many_names[i], i, 0, MOTH_W_U8 };
    }

    /* a body, a when, both; a field no one names, clear */
    READS("host.later(1, fn(e) { return e.x })", X);
    READS("host.later(1, fn(e) when e.s == 1 { return e.x })", X | S_);
    READS("host.later(1, fn(e) when e.s == 1 { return 1 })", S_);
    READS("host.later(1, fn(e) { return 1 })", 0);
    READS("host.idle(fn() { return 1 })", 0);                         /* no context */
    /* a field over another's bytes is its own */
    READS("host.later(1, fn(e) { return e.x8 })", X8);
    /* each function its own */
    READS_OF("host.later(1, fn(e) { return e.x })\nhost.later(2, fn(e) { return e.s })", 0, X);
    READS_OF("host.later(1, fn(e) { return e.x })\nhost.later(2, fn(e) { return e.s })", 1, S_);

    /* an element by an index known only as it runs names the field */
    READS("let i = host.add3(1, 0, 0)\nhost.later(1, fn(e) { return e.v(i) })", V);
    READS("host.later(1, fn(e) { let t = 0\nfor x in e.v { t += x }\nreturn t })", V);
    /* in a loop the VM repeats */
    READS("host.later(1, fn(e) { let t = 0\nfor i in 0..64 max 64 { if i < 6 { t += e.v(i) * 3 + i } }\n"
          "return t })", V);
    /* bytes read whole, in a body and in a when */
    READS("host.later(1, fn(e) { return e.name == \"sh\" })", NAME);
    READS("host.later(1, fn(e) { return starts(e.label, \"s\") })", LABEL);
    READS("host.later(1, fn(e) when e.tag == \"ab\" { return 1 })", TAG);
    /* an argument of a function with a name, which itself sees no context */
    READS("fn inc(a: u64) -> u64 { return a + 1 }\nhost.later(1, fn(e) { return inc(e.s) })", S_);

    /* a when past what the host's 16 tests hold: three clauses of five
       tests, each with the first group's first, so e.tail is in no test
       the host is given, and the program reads it all the same */
    {
        static const char *src =
            "host.later(1, fn(e) when (e.x == 5 && e.tail(0) == 5) || (e.x == 1 && e.s == 1) || "
            "(e.x == 2 && e.s == 2) || (e.x == 3 && e.s == 3) || (e.x == 4 && e.s == 4) "
            "{ return 1 })";

        c = compile(src, &e);
        CHECK(c != 0);
        if (c != 0) {
            w = moth_chunk_when(c, 1, &n);
            CHECK(n != 0);
            for (i = 0; i < n; i++)
                CHECK(w[i].off != 59);          /* e.tail(0) */
            release(c);
        }
        READS(src, X | S_ | TAIL);
    }

    /* more fields than the mask: the 64th and every one after it is bit 63 */
    READS_OF("host.many(1, fn(e) { return e.f0 + e.f62 })", 0, 1 | (1ull << 62));
    READS_OF("host.many(1, fn(e) { return e.f63 })", 0, 1ull << 63);
    READS_OF("host.many(1, fn(e) { return e.f65 })", 0, 1ull << 63);
    READS_OF("host.many(1, fn(e) when e.f69 == 1 { return e.f1 })", 0, 2 | (1ull << 63));
}

/* What host.opt was handed last. */
static uint64_t opt_got[5];

static uint64_t t_opt(moth_exec *x, uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e)
{
    opt_got[0] = a;
    opt_got[1] = b;
    opt_got[2] = c;
    opt_got[3] = d;
    opt_got[4] = e;
    return 9;
}

/* A parameter left out is 0 to the host function, in each register it takes,
   whatever the registers held before the call. */
static void test_left_out(void)
{
    static const moth_hostfn opt[] = {
        { .name = "h.later", .fn = t_later, .cost = 1, .params = { MOTH_V_U64, MOTH_P_FN },
          .result = MOTH_V_HANDLE, .flags = MOTH_AT_TOP, .ctx = &rec },
        { .name = "h.opt", .fn = t_opt, .cost = 1, .params = { MOTH_V_U64, MOTH_P_FN, MOTH_P_U8_ARRAY },
          .nopt = 3, .result = MOTH_V_U64, .flags = MOTH_AT_FN },
        { .name = "h.wide", .fn = t_opt, .cost = 1,
          .params = { MOTH_V_U64, MOTH_V_U64, MOTH_V_U64, MOTH_V_U64, MOTH_V_U64 },
          .nopt = 4, .result = MOTH_V_U64, .flags = MOTH_AT_FN },
    };
    static const struct { const char *src; uint64_t first; } in[] = {
        { "h.later(1, fn(e) { return h.opt() })", 0 },
        { "h.later(1, fn(e) { h.wide(1, 2, 3, 4, 5)\nreturn h.opt(7) })", 7 },
        { "h.later(1, fn(e) { h.wide(1, 2, 3, 4, 5)\nreturn h.wide(e.x) })", 3 },
    };
    static const moth_provider p = { opt, 3, 0, 0 };
    static const trec ctx = { 3, { 0 }, 0 };
    moth_input run = { &ctx, 0, 0 };
    moth_lang_error e;
    moth_result r;
    moth_state *s;
    moth_chunk *c;
    uint32_t i, j;

    CHECK_EQ(moth_state_new(&s, &(moth_state_config){ .provider = &p, .globals = 1 }, &A), 0);
    for (i = 0; i < sizeof(in) / sizeof(in[0]); i++) {
        tuser u = { 0 };

        CHECK_EQ(moth_compile(&c, s, 0, in[i].src, strlen(in[i].src), 0, &A, &e), 0);
        CHECK(moth_chunk_run(c, &u, &r) == 0 && u.nkept == 1);
        memset(opt_got, 0xff, sizeof(opt_got));
        CHECK(moth_fn_run(u.fn[0], &run, &r) == 0 && r.answer == 9);
        CHECK_EQ(opt_got[0], in[i].first);
        for (j = 1; j < 5; j++)
            CHECK_EQ(opt_got[j], 0);
        moth_fn_free(u.fn[0], &A);
        nevery--;
        moth_chunk_free(c, &A);
    }
    moth_state_free(s, &A);
}

/* A state takes only a provider whose every host function it can number
   and a compile can call. */
static void test_hostfn_table(void)
{
    static const moth_hostfn bad[] = {
        { .name = "h.a", .fn = t_add3, .params = { MOTH_V_U64 }, .flags = 8 },          /* a flag */
        { .name = "h.b", .fn = t_add3, .params = { MOTH_V_U64 }, .nopt = 2, .flags = 1 },
        { .name = "h.c", .params = { MOTH_V_U64 }, .flags = 1 },                     /* no fn */
        { .fn = t_add3, .params = { MOTH_V_U64 }, .flags = 1 },                      /* no name */
        { .name = "h.e", .fn = t_add3, .params = { MOTH_V_U64, 0, MOTH_V_U64 }, .flags = 1 },
        { .name = "h.f", .fn = t_add3, .params = { MOTH_W_U8 }, .flags = 1 },
        { .name = "h.g", .fn = t_add3, .result = MOTH_P_FN, .flags = 1 },
        { .name = "h.h", .fn = t_add3, .result = MOTH_P_S64_ARRAY, .flags = 1 },
        { .name = "h.i", .fn = t_add3, .params = { MOTH_W_S32 }, .flags = 1 },
        { .name = "h.j", .fn = t_add3, .params = { MOTH_P_S64_ARRAY + 1 }, .flags = 1 },
    };
    static const moth_hostfn good[] = {
        { .name = "h.ok", .fn = t_add3, .cost = 1, .params = { MOTH_V_U64, MOTH_V_U64, MOTH_V_U64 },
          .nopt = 3, .result = MOTH_V_U64, .flags = MOTH_AT_TOP },
    };
    moth_provider p = { 0, 1, 0, 0 };
    moth_state *s;
    uint32_t i;

    for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        p.fns = &bad[i];
        CHECK_EQ(moth_state_new(&s, &(moth_state_config){ .provider = &p, .globals = 1 }, &A), -1);
    }
    /* no provider is one of no functions and no constants */
    CHECK_EQ(moth_state_new(&s, &(moth_state_config){ .globals = 1 }, &A), 0);
    if (s != 0) {
        moth_lang_error e;
        moth_chunk *c;

        CHECK(moth_compile(&c, s, 0, "return K", 8, 0, &A, &e) != 0 && strstr(e.what, "no such name") != 0);
        moth_state_free(s, &A);
    }
    p.fns = good;
    CHECK_EQ(moth_state_new(&s, &(moth_state_config){ .provider = &p, .globals = 1 }, &A), 0);
    if (s != 0) {
        moth_lang_error e;
        moth_result r;
        moth_chunk *c;

        CHECK_EQ(moth_compile(&c, s, 0, "return h.ok(1, 2)", 17, 0, &A, &e), 0);
        if (c != 0) {
            CHECK(moth_chunk_run(c, 0, &r) == 0 && r.answer == 3);
            moth_chunk_free(c, &A);
        }
        moth_state_free(s, &A);
    }
}

/* ---- two address spaces ---------------------------------------------------- */

/* One memory at two addresses, as two address spaces see one they share:
   `n` bytes of 0 at *a and at *b. */
static void twice_mapped(size_t n, void **a, void **b)
{
    FILE *f = tmpfile();

    if (f == 0 || ftruncate(fileno(f), (off_t)n) != 0 ||
        (*a = mmap(0, n, PROT_READ | PROT_WRITE, MAP_SHARED, fileno(f), 0)) == MAP_FAILED ||
        (*b = mmap(0, n, PROT_READ | PROT_WRITE, MAP_SHARED, fileno(f), 0)) == MAP_FAILED) {
        printf("%s:%d: no shared memory\n", __FILE__, __LINE__);
        exit(1);
    }
    fclose(f);
}

/* A state's values in the host's memory: another state over it reads what
   the first wrote, it outlives both, and it is not cleared. */
static void test_tables(void)
{
    static const char text[] = "global a: u64[9]\na[8] = 77";
    moth_state_config cfg = { .provider = &pv, .globals = 9, .percpu = 3, .lanes = NCPU };
    size_t n = moth_state_tables(&cfg);
    void *here, *there;
    moth_state *s, *t;
    moth_lang_error e;
    moth_result r;
    moth_chunk *c;
    uint64_t v = 0;

    CHECK_EQ(n, 128 + 64 * NCPU);                   /* 72 bytes of globals, 24 a lane, in lines */
    CHECK_EQ(moth_state_tables(&(moth_state_config){ .globals = 0 }), 64);
    CHECK_EQ(moth_state_tables(&(moth_state_config){ .percpu = 1 }), 0);        /* no lane */
    CHECK_EQ(moth_state_tables(&(moth_state_config){ .globals = 65537 }), 0);
    CHECK_EQ(moth_state_tables(&(moth_state_config){ .percpu = 65536, .lanes = UINT32_MAX }), 0);

    twice_mapped(n, &here, &there);
    cfg.tables = (uint8_t *)here + 8;
    CHECK_EQ(moth_state_new(&s, &cfg, &A), -1);     /* not on a line */
    cfg.tables = here;
    CHECK_EQ(moth_state_new(&s, &cfg, &A), 0);
    CHECK_EQ(moth_compile(&c, s, 0, text, sizeof(text) - 1, 0, &A, &e), 0);
    CHECK_EQ(moth_chunk_run(c, 0, &r), 0);
    cfg.tables = there;
    CHECK_EQ(moth_state_new(&t, &cfg, &A), 0);      /* and leaves what is there */
    CHECK_EQ(*((uint64_t *)moth_map_value(&t->maps[MOTH_K_GLOBAL], 0, 0) + 8), 77);
    *((uint64_t *)moth_map_value(&t->maps[MOTH_K_GLOBAL], 0, 0) + 8) = 78;
    CHECK(moth_state_elem(s, 0, 8, &v) == 0 && v == 78);
    moth_state_free(t, &A);
    moth_chunk_free(c, &A);
    moth_state_free(s, &A);
    CHECK_EQ(((uint64_t *)here)[8], 78);
    munmap(here, n);
    munmap(there, n);
}

/* The side that runs what another compiled: its provider holds the functions
   a callback calls and no others, in an order of its own, each its own C
   function. */
static uint32_t there_calls;

static uint64_t there_add3(moth_exec *x, uint64_t a, uint64_t b, uint64_t c, uint64_t a4, uint64_t a5)
{
    there_calls++;
    return a + b + c;
}

static const moth_hostfn there_fns[] = {
    { .name = "host.cstr", .fn = t_cstr, .cost = 4, .params = { MOTH_V_U64, MOTH_P_U8_ARRAY },
      .result = MOTH_V_U64, .flags = MOTH_AT_FN | MOTH_FAILS },
    { .name = "host.read", .fn = t_read, .cost = 2, .params = { MOTH_V_U64 },
      .result = MOTH_V_U64, .flags = MOTH_AT_FN | MOTH_FAILS },
    { .name = "host.add3", .fn = there_add3, .cost = 1, .params = { MOTH_V_U64, MOTH_V_U64, MOTH_V_U64 },
      .result = MOTH_V_U64, .flags = MOTH_AT_FN },
};
static const moth_provider there_pv = { there_fns, 3, 0, 0 };

/* An allocator that refuses its `left`-th block and every one after. */
static void *few_alloc(void *ud, size_t n)
{
    int *left = ud;

    return *left > 0 ? (*left)--, malloc(n) : 0;
}

/* What the state `s` would refuse the function of, and the name it says. */
static const char *unpack_why(const moth_state *s, const void *image, uint32_t n,
                              const moth_lang_limits *l, const char *name)
{
    moth_lang_error e;
    moth_fn *f = (moth_fn *)&e;

    if (moth_fn_unpack(&f, s, image, n, l, &A, &e) == 0) {
        moth_fn_free(f, &A);
        return "nothing";
    }
    if (f != 0 || e.line != 0 || (name != 0) != (e.name != 0) ||
        (name != 0 && (e.namelen != strlen(name) || memcmp(e.name, name, e.namelen) != 0)))
        return "the wrong name, line or function";
    return e.what;
}

#define UNPACK_WHY(s, image, n, l, name, want) do {                     \
        const char *why_ = unpack_why(s, image, n, l, name);            \
        checks++;                                                       \
        if (strstr(why_, want) == 0) {                                  \
            fails++;                                                    \
            printf("%s:%d: refused for: %s\n", __FILE__, __LINE__, why_); \
        }                                                               \
    } while (0)

/* The function the host keeps of `src`, compiled against `s`, its chunk in *c. */
static moth_fn *kept_of(moth_state *s, const char *src, moth_chunk **c, int line)
{
    static tuser u;
    moth_lang_error e;
    moth_result r;

    memset(&u, 0, sizeof(u));
    if (moth_compile(c, s, 0, src, strlen(src), 0, &A, &e) != 0) {
        printf("%s:%d: compile: %u:%u %s\n", __FILE__, line, e.line, e.col, e.what);
        exit(1);
    }
    if (moth_chunk_run(*c, &u, &r) != 0 || u.nkept != 1) {
        printf("%s:%d: the host kept no function\n", __FILE__, line);
        exit(1);
    }
    return u.fn[0];
}

/* The most steps a run of a function may take, told before it runs: no run
   passes it, one down the longest path reaches it, and a host function
   called counts at its declared cost. */
/* A run writes every field of its result, whatever was there: an answer only
   where it reached its end, and a place only where the language ended it. */
static void test_result_whole(void)
{
    static const struct { uint64_t x; uint32_t lane; int rc; uint64_t answer; moth_lang_fault lang; } run[] = {
        { 5, 0, 0, 20, MOTH_LANG_NONE },
        { 0, 0, -MOTH_FAULT_HELPER, 0, MOTH_LANG_DIV0 },
        { 5, NCPU, -MOTH_FAULT_LANE, 0, MOTH_LANG_NONE },
    };
    moth_input in = { 0, 0, 0 };
    moth_result r;
    moth_state *s;
    moth_chunk *c;
    moth_fn *f;
    uint32_t i;
    trec ctx;

    CHECK(new_state(&s, 4, 4, NCPU, 0) == 0);
    f = kept_of(s, "percpu n: u64\nhost.later(1, fn(e) { n += 1\nreturn 100 / e.x })", &c, __LINE__);
    memset(&ctx, 0, sizeof(ctx));
    in.ctx = &ctx;
    for (i = 0; i < sizeof(run) / sizeof(run[0]); i++) {
        ctx.x = run[i].x;
        in.lane = run[i].lane;
        memset(&r, 0xff, sizeof(r));
        CHECK_EQ(moth_fn_run(f, &in, &r), run[i].rc);
        CHECK_EQ(r.answer, run[i].answer);
        CHECK_EQ(r.lang, run[i].lang);
        CHECK_EQ(-(int)r.fault, run[i].rc);
        CHECK_EQ(r.line, (run[i].lang != MOTH_LANG_NONE ? 3 : 0));
        CHECK(run[i].lang != MOTH_LANG_NONE ? r.col != 0 && r.col < 100 : r.col == 0);
        CHECK(r.steps <= moth_fn_cost(f));
        CHECK(run[i].rc == 0 ? r.fault_pc == 0 && r.fault_addr == 0 : r.fault_pc < 100);
    }
    chunk_done(c);
    moth_state_free(s, &A);
}

static void test_fn_cost(void)
{
    static const struct { const char *src; int reached; } fn[] = {
        { "host.later(1, fn(e) { if e.x == 1 { return e.s * 3 + 1 }\nreturn 0 })", 1 },
        { "host.later(1, fn(e) when e.x != 0 { return 1 })", 1 },
        /* its longest path finds the range empty and yet makes 300 passes, which no run does */
        { "host.later(1, fn(e) { let t = 0\nfor i in 0..e.x max 300 { t += i }\nreturn t })", 0 },
    };
    static const uint64_t xs[] = { 0, 1, 7, 300, 1000 };
    moth_hostfn dear[sizeof(fns) / sizeof(fns[0])];
    const moth_provider dear_pv = { dear, pv.nfns, consts, 2 };
    moth_input in = { 0, 0, 0 };
    moth_result r;
    moth_state *s;
    moth_chunk *c;
    moth_fn *f;
    uint32_t i, k;
    uint64_t most, cost[2];
    trec ctx;

    for (i = 0; i < sizeof(fn) / sizeof(fn[0]); i++) {
        CHECK(new_state(&s, 4, 4, NCPU, 0) == 0);
        f = kept_of(s, fn[i].src, &c, __LINE__);
        CHECK_EQ(moth_fn_cost(f), moth_chunk_prog(c, 1)->cost);
        memset(&ctx, 0, sizeof(ctx));
        in.ctx = &ctx;
        for (k = 0, most = 0; k < sizeof(xs) / sizeof(xs[0]); k++) {
            ctx.x = xs[k];
            CHECK_EQ(moth_fn_run(f, &in, &r), 0);
            most = r.steps > most ? r.steps : most;
        }
        CHECK(fn[i].reached ? most == moth_fn_cost(f) : most < moth_fn_cost(f));
        chunk_done(c);
        moth_state_free(s, &A);
    }

    /* the same chunk against a provider that declares host.add3 50 dearer */
    memcpy(dear, fns, sizeof(fns));
    for (k = 0; k < sizeof(fns) / sizeof(fns[0]); k++)
        if (strcmp(dear[k].name, "host.add3") == 0)
            dear[k].cost += 50;
    for (i = 0; i < 2; i++) {
        moth_state_config cfg = { .provider = i == 0 ? &pv : &dear_pv, .globals = 4 };

        CHECK_EQ(moth_state_new(&s, &cfg, &A), 0);
        f = kept_of(s, "host.later(1, fn(e) { return host.add3(e.x, 1, 2) })", &c, __LINE__);
        cost[i] = moth_fn_cost(f);
        chunk_done(c);
        moth_state_free(s, &A);
    }
    CHECK_EQ(cost[1], cost[0] + 50);
}

static const char pack_src[] =
    "global n: u64\npercpu bytes: u64\nglobal a: u64[4]\n"
    "fn total(k: u64) -> u64 {\n"
    "    let t = 0\n"
    "    for i in 0..k max 300 { t += i }\n"
    "    return t\n"
    "}\n"
    "let base = host.add3(5, 6, 0)\n"
    "host.later(1, fn(e) when e.x != base {\n"
    "    n += 1\n"
    "    bytes += e.x\n"
    "    a[e.v(1)] += 2\n"
    "    let r = host.read(e.x) else 100\n"
    "    let b: u8[16]\n"
    "    let len = host.cstr(e.v(0), b) else 0\n"
    "    if b == \"/system/bin/sh\" { r += 1000 }\n"
    "    return host.add3(total(e.v(2)), r, len) / e.v(3) + base\n"
    "})\n";

/* A function packed on one side and unpacked on the other, over one memory
   at two addresses, ends every run as the first does, the place of a fault
   in the text included, and each side sees what the other's runs wrote. */
static void test_pack(void)
{
    static const trec in[] = {
        { 3, { 0, 1, 40, 2 }, 0 },
        { 11, { 0, 1, 40, 2 }, 0 },     /* its when fails: what it captured */
        { 9, { 7, 3, 300, 1 }, 0 },     /* both calls that may fail, and the loop's bound */
        { 1, { 1, 0, 0, 0 }, 0 },       /* / 0 */
        { 1, { 1, 4, 0, 1 }, 0 },       /* a[4] */
    };
    moth_state_config cfg = { .provider = &pv, .globals = 8, .percpu = 2, .lanes = NCPU };
    size_t tn = moth_state_tables(&cfg);
    uint8_t *image, *raw, before[1024], after[1024];
    moth_input run = { 0, 1, 0 };
    moth_result r, q;
    moth_lang_error e;
    moth_state *s, *t;
    moth_chunk *c;
    moth_fn *f, *g;
    void *here, *there;
    const moth_test *ft, *gt;
    uint32_t len, i, at, nf, ng;
    uint64_t v = 0;
    int faults = 0, left;

    twice_mapped(tn, &here, &there);
    cfg.tables = here;
    CHECK_EQ(moth_state_new(&s, &cfg, &A), 0);
    cfg.tables = there;
    cfg.provider = &there_pv;
    CHECK_EQ(moth_state_new(&t, &cfg, &A), 0);
    f = kept_of(s, pack_src, &c, __LINE__);

    /* the bytes it takes, written where they fit, at any address, and the
       same whatever lay there: none is left as it was found */
    len = moth_fn_pack(f, 0, 0);
    raw = malloc(2 * len + 2);
    image = raw + 1;
    memset(raw, 0xa5, 2 * len + 2);
    CHECK_EQ(moth_fn_pack(f, image, len - 1), len);
    for (i = 0; i < len && image[i] == 0xa5; i++)
        ;
    CHECK_EQ(i, len);
    CHECK_EQ(moth_fn_pack(f, image, len), len);
    CHECK_EQ(image[len], 0xa5);
    memset(image + len, 0x5a, len);
    CHECK_EQ(moth_fn_pack(f, image + len, len), len);
    CHECK_EQ(memcmp(image, image + len, len), 0);

    CHECK_EQ(moth_fn_unpack(&g, t, image, len, 0, &A, &e), 0);
    if (g == 0) {
        printf("%s\n", e.what);
        return;
    }
    memset(raw, 0, 2 * len + 2);                    /* it keeps nothing of the bytes */
    CHECK_EQ(moth_fn_result(g), moth_fn_result(f));
    CHECK_EQ(moth_fn_reads(g), moth_fn_reads(f));
    CHECK_EQ(moth_fn_cost(g), moth_fn_cost(f));     /* its host functions cost the same there */
    ft = moth_fn_when(f, &nf);
    gt = moth_fn_when(g, &ng);
    CHECK(nf == 1 && ng == 1 && gt[0].k == 11 && ft[0].k == 11 && gt[0].off == 0 && gt[0].cmp == MOTH_NE);
    for (i = 0; i < sizeof(in) / sizeof(in[0]); i++) {
        run.ctx = &in[i];
        memcpy(before, here, tn);
        moth_fn_run(f, &run, &r);
        memcpy(after, here, tn);
        memcpy(here, before, tn);
        moth_fn_run(g, &run, &q);
        CHECK_EQ(memcmp(after, there, tn), 0);
        CHECK(q.answer == r.answer && q.steps == r.steps && q.fault == r.fault && q.lang == r.lang &&
              q.line == r.line && q.col == r.col && q.fault_pc == r.fault_pc);
        CHECK_EQ(moth_when_pass(gt, ng, &in[i]), i != 1);
        faults += r.lang != MOTH_LANG_NONE;
        if (i == 0)
            CHECK_EQ(q.answer, (780 + 13 + 1000 + 14) / 2 + 11);
        if (i == 3)
            CHECK(q.lang == MOTH_LANG_DIV0 && q.line == 18);
        if (i == 4)
            CHECK(q.lang == MOTH_LANG_RANGE && q.line == 13);
    }
    CHECK_EQ(faults, 2);
    CHECK_EQ(there_calls, 3);                       /* but for the when and a[4] */
    CHECK(moth_state_elem(s, 0, 0, &v) == 0 && v == 4);         /* n: every run but the when's */

    /* packed again by the side that unpacked it, for a third */
    CHECK_EQ(moth_fn_pack(g, image, len), len);
    moth_fn_free(g, &A);
    CHECK_EQ(moth_fn_unpack(&g, s, image, len, 0, &A, &e), 0);
    run.ctx = &in[0];
    CHECK(moth_fn_run(g, &run, &q) == 0 && q.answer == (780 + 13 + 1000 + 14) / 2 + 11);
    moth_fn_free(g, &A);

    /* no memory, wherever it runs out */
    for (left = 0;; left++) {
        int n = left;
        moth_alloc few = { few_alloc, host_free, &n };

        if (moth_fn_unpack(&g, t, image, len, 0, &few, &e) == 0)
            break;
        CHECK(g == 0 && e.what != 0);
    }
    CHECK(left > 3);
    moth_fn_free(g, &A);

    /* cut short, or a byte more */
    for (i = 0; i < len; i++) {
        uint8_t *cut = malloc(i ? i : 1);           /* so ASan sees a read past it */

        memcpy(cut, image, i);
        checks++;
        if (moth_fn_unpack(&g, t, cut, i, 0, &A, &e) == 0) {
            fails++;
            printf("%s:%d: %u of %u bytes unpacked\n", __FILE__, __LINE__, i, len);
            moth_fn_free(g, &A);
        }
        free(cut);
    }
    UNPACK_WHY(t, image, len + 1, 0, 0, "cut short");
    image[0] ^= 2;
    UNPACK_WHY(t, image, len, 0, 0, "this version of moth");
    image[0] ^= 2;
    /* a part changed: its when, 24 bytes a test after the instructions, moved
       past its context's last byte, or the value it compares with past its
       block's, and a name longer than those that follow */
    at = 52 + 40 + 8 * f->p->prog.n;
    for (i = 0; i <= 65; i++) {
        image[at + 16] = (uint8_t)i;
        UNPACK_WHY(t, image, len, 0, 0, i <= 56 ? "nothing" : "cut short or changed");
    }
    image[at + 16] = 0;
    for (i = 0; i <= 17; i++) {
        image[at + 8] = (uint8_t)i;
        UNPACK_WHY(t, image, len, 0, 0, i == 0 ? "nothing" : "cut short or changed");
    }
    image[at + 8] = 0;
    at += 24 * nf + 12 * f->p->nplaces + f->p->env.cap_size;
    image[at + 7] = 1;
    UNPACK_WHY(t, image, len, 0, 0, "cut short or changed");
    image[at + 7] = 0;
    UNPACK_WHY(t, image, len, &((moth_lang_limits){ .cost = 100 }), 0, "longest run passes");
    UNPACK_WHY(t, image, len, &((moth_lang_limits){ .insns = 8 }), 0, "past the instructions");
    UNPACK_WHY(t, image, len, 0, 0, "nothing");
    moth_fn_free(f, &A);
    nevery--;
    moth_chunk_free(c, &A);
    moth_state_free(t, &A);
    moth_state_free(s, &A);
    munmap(here, tn);
    munmap(there, tn);
    free(raw);
}

/* A function that calls a host function with an array of s64, packed: the
   same there, where the host function takes that array and no other. */
static void test_pack_s64_array(void)
{
    static const char src[] =
        "host.later(1, fn(e) {\nlet a = [e.x, 2, e.s]\nlet r = host.call(e.v(0), 2, a) else return 1\n"
        "let l = host.call(0, 0) else return 2\nreturn r * 100 + a[2] * 10 + l })";
    static const struct { moth_hostfn fn; const char *want; } there[] = {
        { CALL, "nothing" },
        { { .name = "host.call", .fn = t_call, .params = { MOTH_V_S64, MOTH_V_U64, MOTH_P_U8_ARRAY },
            .result = MOTH_V_S64, .flags = MOTH_AT_FN | MOTH_FAILS }, "other parameters" },
        { { .name = "host.call", .fn = t_call, .params = { MOTH_V_S64, MOTH_V_U64, MOTH_V_S64 },
            .result = MOTH_V_S64, .flags = MOTH_AT_FN | MOTH_FAILS }, "other parameters" },
    };
    static const trec ctx = { 5, { 7 }, -3 };
    moth_state_config cfg = { .provider = &pv, .globals = 1 };
    moth_input in = { &ctx, 0, 0 };
    uint8_t image[1024];
    moth_state *s, *t;
    moth_lang_error e;
    moth_result r, q;
    moth_chunk *c;
    moth_fn *f, *g;
    uint32_t i, len;

    CHECK_EQ(moth_state_new(&s, &cfg, &A), 0);
    f = kept_of(s, src, &c, __LINE__);
    CHECK(moth_fn_run(f, &in, &r) == 0 && r.answer == (7 + 8 + 9) * 100 + 90);
    len = moth_fn_pack(f, image, sizeof(image));
    CHECK(len != 0 && len <= sizeof(image));
    for (i = 0; i < sizeof(there) / sizeof(there[0]); i++) {
        moth_provider p = { &there[i].fn, 1, 0, 0 };

        cfg.provider = &p;
        CHECK_EQ(moth_state_new(&t, &cfg, &A), 0);
        UNPACK_WHY(t, image, len, 0, i != 0 ? "host.call" : 0, there[i].want);
        if (i == 0 && moth_fn_unpack(&g, t, image, len, 0, &A, &e) == 0) {
            CHECK(moth_fn_run(g, &in, &q) == 0 && q.answer == r.answer && q.steps == r.steps);
            moth_fn_free(g, &A);
        }
        moth_state_free(t, &A);
    }
    chunk_done(c);
    moth_state_free(s, &A);
}

/* What the side that runs a function has to have in common with the one
   that compiled it, each thing it lacks refused by name. */
static void test_unpack_refusals(void)
{
    static const struct { moth_hostfn fn; const char *want; } other[] = {
        { { .name = "host.add", .fn = t_add3, .params = { MOTH_V_U64, MOTH_V_U64, MOTH_V_U64 },
            .result = MOTH_V_U64, .flags = MOTH_AT_FN }, "does not have" },
        { { .name = "host.add3", .fn = t_add3, .params = { MOTH_V_U64, MOTH_V_U64 },
            .result = MOTH_V_U64, .flags = MOTH_AT_FN }, "other parameters" },
        { { .name = "host.add3", .fn = t_add3, .params = { MOTH_V_U64, MOTH_P_U8_ARRAY },
            .result = MOTH_V_U64, .flags = MOTH_AT_FN }, "other parameters" },
        { { .name = "host.add3", .fn = t_add3, .params = { MOTH_V_U64, MOTH_V_U64, MOTH_V_U64 },
            .result = MOTH_V_S64, .flags = MOTH_AT_FN }, "other parameters" },
        { { .name = "host.add3", .fn = t_add3, .params = { MOTH_V_U64, MOTH_V_U64, MOTH_V_U64 },
            .result = MOTH_V_U64, .flags = MOTH_AT_FN | MOTH_FAILS }, "other parameters" },
        { { .name = "host.add3", .fn = t_add3, .params = { MOTH_V_U64, MOTH_V_U64, MOTH_V_U64 },
            .result = MOTH_V_U64, .flags = MOTH_AT_TOP }, "top level only" },
    };
    static const moth_state_config sizes[] = {
        { .globals = 5, .percpu = 2, .lanes = 2 }, { .globals = 4, .percpu = 3, .lanes = 2 },
        { .globals = 4, .percpu = 2, .lanes = 3 }, { .globals = 4 },
    };
    moth_state_config cfg = { .provider = &pv, .globals = 4, .percpu = 2, .lanes = 2 };
    uint8_t image[1024];
    moth_state *s, *t;
    moth_chunk *c;
    moth_fn *f;
    uint32_t i, len, owned;

    /* a host function not as it was where the function was compiled */
    CHECK_EQ(moth_state_new(&s, &cfg, &A), 0);
    f = kept_of(s, "host.later(1, fn(e) { return host.add3(e.x, 1, 2) })", &c, __LINE__);
    len = moth_fn_pack(f, image, sizeof(image));
    CHECK(len != 0 && len <= sizeof(image));
    for (i = 0; i < sizeof(other) / sizeof(other[0]); i++) {
        moth_provider p = { &other[i].fn, 1, 0, 0 };

        cfg.provider = &p;
        CHECK_EQ(moth_state_new(&t, &cfg, &A), 0);
        UNPACK_WHY(t, image, len, 0, "host.add3", other[i].want);
        moth_state_free(t, &A);
    }
    cfg.provider = 0;                               /* none at all */
    CHECK_EQ(moth_state_new(&t, &cfg, &A), 0);
    UNPACK_WHY(t, image, len, 0, "host.add3", "does not have");
    moth_state_free(t, &A);
    /* a state of other tables */
    for (i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
        cfg = sizes[i];
        cfg.provider = &there_pv;
        CHECK_EQ(moth_state_new(&t, &cfg, &A), 0);
        UNPACK_WHY(t, image, len, 0, 0, "other globals, percpu or lanes");
        moth_state_free(t, &A);
    }
    moth_fn_free(f, &A);
    nevery--;
    moth_chunk_free(c, &A);
    moth_state_free(s, &A);

    /* plain adds go only where a lane is one run's alone: atomics anywhere,
       and a function that adds to no percpu value too */
    cfg = (moth_state_config){ .provider = &pv, .globals = 4, .percpu = 2, .lanes = 2 };
    CHECK_EQ(moth_state_new(&t, &cfg, &A), 0);
    for (owned = 0; owned < 2; owned++) {
        cfg.flags = owned ? MOTH_LANES_OWNED : 0;
        CHECK_EQ(moth_state_new(&s, &cfg, &A), 0);
        f = kept_of(s, "percpu p: u64\nhost.later(1, fn(e) { p += 1 })", &c, __LINE__);
        len = moth_fn_pack(f, image, sizeof(image));
        UNPACK_WHY(t, image, len, 0, 0, owned ? "owns its lanes" : "nothing");
        UNPACK_WHY(s, image, len, 0, 0, "nothing");
        moth_fn_free(f, &A);
        nevery--;
        moth_chunk_free(c, &A);
        f = kept_of(s, "global g: u64\nhost.later(1, fn(e) { g += 1 })", &c, __LINE__);
        len = moth_fn_pack(f, image, sizeof(image));
        UNPACK_WHY(t, image, len, 0, 0, "nothing");
        moth_fn_free(f, &A);
        nevery--;
        moth_chunk_free(c, &A);
        moth_state_free(s, &A);
    }
    moth_state_free(t, &A);
}

/* Keeps the function in the run's own tuser, which the test empties: the
   side that has no compiler has no chunk to free it with. */
static uint64_t t_hook(moth_exec *x, uint64_t tag, uint64_t prog, uint64_t cap, uint64_t a4, uint64_t a5)
{
    tuser *u = x->user;

    if (u->nkept == 8 || moth_fn_keep(&u->fn[u->nkept], x, prog, cap, &A) != 0) {
        x->fault = MOTH_FAULT_HELPER;
        return 0;
    }
    u->kept[u->nkept][0] = tag;
    u->kept[u->nkept][1] = prog;
    return ++u->nkept;
}

#define HOOK(name_, flags_, ctx_)                                                               \
    { .name = name_, .fn = t_hook, .cost = 3, .params = { MOTH_V_U64, MOTH_P_FN },              \
      .result = MOTH_V_HANDLE, .flags = flags_, .ctx = ctx_ }
#define ADD3                                                                                    \
    { .name = "host.add3", .fn = t_add3, .cost = 1,                                             \
      .params = { MOTH_V_U64, MOTH_V_U64, MOTH_V_U64 }, .result = MOTH_V_U64, .flags = ANYWHERE }

/* What compiles, and what only runs: that has no host.later, which no
   function it is given calls, and the rest in another order. */
static const moth_hostfn nest_here[] = {
    HOOK("host.later", MOTH_AT_TOP, &rec), HOOK("host.hook", MOTH_AT_FN, &rec), ADD3,
    HOOK("host.net", MOTH_AT_FN, &net), HOOK("host.none", MOTH_AT_FN, 0),
};
static const moth_hostfn nest_there[] = {
    HOOK("host.none", MOTH_AT_FN, 0), HOOK("host.net", MOTH_AT_FN, &net), ADD3,
    HOOK("host.hook", MOTH_AT_FN, &rec),
};
static const moth_provider nest_pv = { nest_here, 5, 0, 0 };
static const moth_provider nest_there_pv = { nest_there, 4, 0, 0 };

static const char nest_src[] =
    "global n: u64\npercpu p: u64\n"
    "fn reg(q: u64) {\n"
    "    for i in 0..q max 300 { host.none(q + i, fn() { p += q; return i }) }\n"
    "}\n"
    "let z = host.add3(5, 6, 0)\n"
    "host.later(1, fn(e) when e.x != z {\n"
    "    let k = e.v(0)\n"
    "    let y = z\n"
    "    n += 1\n"
    "    host.hook(2, fn(a) when a.x == k && a.v(1) < 9 {\n"
    "        let j = a.x + y\n"
    "        host.net(4, fn(b) when b.u8 != j { n += 10; return b.port / b.s8 + j })\n"
    "        return host.add3(a.x * 100, n, y)\n"
    "    })\n"
    "    reg(2)\n"
    "    for i in 0..2 max 2 { host.hook(7 + i, fn(d) { return d.x / (d.v(0) - i) }) }\n"
    "    return 7\n"
    "})\n"
    "host.later(9, fn(e) { return e.x })\n";

static int same_end(const moth_result *r, const moth_result *q)
{
    return q->answer == r->answer && q->steps == r->steps && q->fault == r->fault && q->lang == r->lang &&
           q->line == r->line && q->col == r->col && q->fault_pc == r->fault_pc;
}

/* Whether `g`, unpacked where the host functions have other ids, packs to as
   many bytes as the `n` at `want`, and those, unpacked on `s`, to the same. */
static int packs_back(const moth_fn *g, const moth_state *s, const uint8_t *want, uint32_t n)
{
    uint8_t b[4096];
    moth_lang_error e;
    moth_fn *f;
    int same;

    if (n > sizeof(b) || moth_fn_pack(g, b, sizeof(b)) != n || moth_fn_unpack(&f, s, b, n, 0, &A, &e) != 0)
        return 0;
    same = moth_fn_pack(f, b, sizeof(b)) == n && memcmp(b, want, n) == 0;
    moth_fn_free(f, &A);
    return same;
}

/* A function that hands others on, packed: on the side that unpacked it, a run
   hands the host there the same functions, each with what it captured then,
   those hand on their own, and every one ends as its twin does and leaves
   the memory the same. None needs the one it came from still there. */
static void test_pack_nested(void)
{
    /* the tags in the order they are taken, and of each what it packs to holds:
       itself, and what it hands on */
    static const struct { uint32_t tag, progs; } took[] = {
        { 2, 2 }, { 2, 1 }, { 3, 1 }, { 7, 1 }, { 8, 1 },
    };
    static const trec in[] = {
        { 3, { 5, 1, 0, 0 }, 0 }, { 5, { 1, 1, 0, 0 }, 0 }, { 5, { 0, 9, 0, 0 }, 0 }, { 0, { 0 }, 0 },
    };
    moth_state_config cfg = { .provider = &nest_pv, .globals = 8, .percpu = 2, .lanes = NCPU };
    size_t tn = moth_state_tables(&cfg);
    uint8_t before[1024], after[1024], image[2][4096], *cut;
    tuser u = { 0 }, v = { 0 }, u2 = { 0 }, v2 = { 0 };
    moth_input here = { &in[0], 1, &u }, there = { &in[0], 1, &v };
    moth_lang_error e;
    moth_result r, q;
    moth_state *s, *t;
    moth_chunk *c;
    moth_fn *f, *g, *plain;
    void *m, *w;
    uint32_t i, k, len, n, nf, ng;
    int left, ran = 0;

    twice_mapped(tn, &m, &w);
    cfg.tables = m;
    CHECK_EQ(moth_state_new(&s, &cfg, &A), 0);
    cfg.tables = w;
    cfg.provider = &nest_there_pv;
    CHECK_EQ(moth_state_new(&t, &cfg, &A), 0);
    if (moth_compile(&c, s, 0, nest_src, strlen(nest_src), 0, &A, &e) != 0) {
        printf("%s:%d: compile: %u:%u %s\n", __FILE__, __LINE__, e.line, e.col, e.what);
        exit(1);
    }
    CHECK(moth_chunk_run(c, &u, &r) == 0 && u.nkept == 2);
    f = u.fn[0];
    plain = u.fn[1];
    u.nkept = 0;

    len = moth_fn_pack(f, 0, 0);
    CHECK(len != 0 && len <= sizeof(image[0]));
    if (len == 0)
        return;
    memset(image[0], 0xa5, sizeof(image[0]));
    CHECK_EQ(moth_fn_pack(f, image[0], len - 1), len);
    CHECK_EQ(image[0][0], 0xa5);
    CHECK_EQ(moth_fn_pack(f, image[0], len), len);
    CHECK_EQ(image[0][len], 0xa5);
    CHECK_EQ(moth_fn_unpack(&g, t, image[0], len, 0, &A, &e), 0);
    if (g == 0) {
        printf("%s\n", e.what);
        return;
    }
    /* it packs again there, and one that hands nothing on holds no program
       but its own */
    CHECK(packs_back(g, s, image[0], len));
    n = moth_fn_pack(plain, image[1], sizeof(image[1]));
    CHECK(n < 200 && image[1][8] == 1 && image[0][8] == 6);

    /* each side runs its own, from the same memory */
    memcpy(before, m, tn);
    CHECK(moth_fn_run(f, &here, &r) == 0 && r.answer == 7);
    memcpy(after, m, tn);
    memcpy(m, before, tn);
    CHECK(moth_fn_run(g, &there, &q) == 0 && same_end(&r, &q) && memcmp(after, w, tn) == 0);
    moth_fn_free(g, &A);                            /* and those it handed on stay */
    CHECK(u.nkept == 5 && v.nkept == 5);
    for (i = 0; i < v.nkept && i < u.nkept; i++) {
        const moth_test *ft = moth_fn_when(u.fn[i], &nf), *gt = moth_fn_when(v.fn[i], &ng);

        CHECK(u.kept[i][0] == took[i].tag && v.kept[i][0] == took[i].tag && u.kept[i][1] == v.kept[i][1]);
        CHECK(nf == ng && nf == (i == 0 ? 2 : 0) && moth_fn_reads(u.fn[i]) == moth_fn_reads(v.fn[i]) &&
              moth_fn_result(u.fn[i]) == moth_fn_result(v.fn[i]));
        if (i == 0)
            CHECK(ft[0].k == 5 && gt[0].k == 5 && gt[0].cmp == MOTH_EQ);     /* k, given its value */
        n = moth_fn_pack(u.fn[i], image[0], sizeof(image[0]));
        CHECK(packs_back(v.fn[i], s, image[0], n));
        CHECK_EQ(image[0][8], took[i].progs);
        for (k = 0; k < sizeof(in) / sizeof(in[0]); k++) {
            here.ctx = there.ctx = &in[k];
            here.user = &u2;
            there.user = &v2;
            memcpy(before, m, tn);
            moth_fn_run(u.fn[i], &here, &r);
            memcpy(after, m, tn);
            memcpy(m, before, tn);
            moth_fn_run(v.fn[i], &there, &q);
            CHECK(same_end(&r, &q) && memcmp(after, w, tn) == 0);
            CHECK_EQ(moth_when_pass(gt, ng, &in[k]), i != 0 || k == 1);
            if (i == 0 && k == 1)
                CHECK_EQ(q.answer, 500 + 1 + 11);
            if (i > 2 && k == 3)
                CHECK(i == 3 ? q.lang == MOTH_LANG_DIV0 && q.line == 17 : q.answer == 0);
            ran++;
        }
    }
    CHECK_EQ(ran, 20);

    /* and the one handed on by the one handed on */
    CHECK(u2.nkept == 1 && v2.nkept == 1);
    for (i = 0; i < v.nkept; i++) {
        moth_fn_free(u.fn[i], &A);
        moth_fn_free(v.fn[i], &A);
    }
    if (u2.nkept == 1 && v2.nkept == 1) {
        static const uint8_t pkt[2][40] = { { 1, 2, 0, 80 }, { 16, 2, 0, 80 } };    /* j is 5 + 11 */

        for (k = 0; k < 2; k++) {
            here.ctx = there.ctx = pkt[k];
            memcpy(before, m, tn);
            moth_fn_run(u2.fn[0], &here, &r);
            memcpy(after, m, tn);
            memcpy(m, before, tn);
            CHECK(moth_fn_run(v2.fn[0], &there, &q) == 0 && same_end(&r, &q) && memcmp(after, w, tn) == 0);
            CHECK_EQ(q.answer, k == 0 ? 40 + 16 : 0);
        }
        moth_fn_free(u2.fn[0], &A);
        moth_fn_free(v2.fn[0], &A);
    }

    /* no memory, wherever it runs out, and any byte short */
    CHECK_EQ(moth_fn_pack(f, image[0], sizeof(image[0])), len);
    for (left = 0;; left++) {
        int room = left;
        moth_alloc few = { few_alloc, host_free, &room };

        if (moth_fn_unpack(&g, t, image[0], len, 0, &few, &e) == 0)
            break;
        CHECK(g == 0 && e.what != 0);
    }
    CHECK(left > 8);
    moth_fn_free(g, &A);
    for (i = 0; i < len; i++) {
        cut = malloc(i ? i : 1);
        memcpy(cut, image[0], i);
        CHECK(moth_fn_unpack(&g, t, cut, i, 0, &A, &e) != 0 && g == 0);
        free(cut);
    }
    moth_fn_free(f, &A);
    moth_fn_free(plain, &A);
    moth_chunk_free(c, &A);
    moth_state_free(t, &A);
    moth_state_free(s, &A);
    munmap(m, tn);
    munmap(w, tn);
}

/* Writes a chunk of `n` functions to `buf`: `flat` beside one another, and in
   the last of those the rest, all in it where `deep` is 1, or in one another
   that many deep first. Each is on a line of its own, after OWN_LINES. Those
   in another, and those that hold one, call a function laid after their body. */
#define OWN_FN "fn own(q: u64) -> u64 { let s = 0\nfor i in 0..q max 300 { s += i }\nreturn s }\n"
#define OWN_LINES 3

static void fns_chunk(char *buf, int n, int flat, int deep)
{
    int i, at = sprintf(buf, "%s", OWN_FN);

    for (i = 1; i <= flat; i++)
        at += sprintf(buf + at, "host.later(%d, fn(e) {%s\n", i, i < flat ? " return 1 })" : "");
    for (i = 1; i < deep; i++)
        at += sprintf(buf + at, "host.none(%d, fn() {\n", i);
    for (i = flat + deep; i <= n; i++)
        at += sprintf(buf + at, "host.none(%d, fn() { return own(2) })\n", i);
    for (i = 0; i < deep; i++)
        at += sprintf(buf + at, "return own(3) })\n");
}

/* The functions a chunk holds: fifteen, however they stand in one another, and
   one more is refused at the function that finds no place. A function takes its
   place once those in its body have theirs, so that is the outer one where they
   took the last. */
static void test_fn_count(void)
{
    static const struct { int flat, deep, line; } at[] = {  /* and where 16 are refused */
        { 16, 1, 16 },      /* none in another */
        { 1, 1, 1 },        /* all the others in one */
        { 15, 1, 15 },      /* one in the last */
        { 8, 1, 8 },
        { 1, 2, 1 },        /* and in one that is in another */
        { 1, 5, 1 },
        { 6, 4, 6 },
    };
    moth_state_config cfg = { .provider = &nest_pv, .globals = 1, .percpu = 1, .lanes = 1 };
    char buf[4096];
    moth_lang_error e;
    moth_chunk *c;
    moth_state *s;
    uint32_t i;
    int n;

    CHECK_EQ(moth_state_new(&s, &cfg, &A), 0);
    for (i = 0; i < sizeof(at) / sizeof(at[0]); i++)
        for (n = 15; n <= 18; n++) {
            int flat = at[i].flat == 16 ? n : at[i].flat, rc;

            fns_chunk(buf, n, flat, at[i].deep);
            c = 0;
            rc = moth_compile(&c, s, 0, buf, strlen(buf), 0, &A, &e);
            if (n == 15) {
                CHECK_EQ(rc, 0);
                CHECK(rc == 0 && moth_chunk_nprogs(c) == 16);
            } else {
                CHECK(rc != 0 && strcmp(e.what, "more functions than a chunk holds") == 0);
                if (n == 16)
                    CHECK_EQ(e.line, OWN_LINES + at[i].line);
            }
            if (rc == 0)
                moth_chunk_free(c, &A);
        }
    moth_state_free(s, &A);
}

/* What a side that runs a function that hands others on lacks, or a byte of
   it that is no such function's: refused, as a function alone is. */
static void test_nested_refusals(void)
{
    static const moth_ctx_type more = { rec_fields, 8, sizeof(trec) + 8 };
    static const struct { moth_hostfn fn; const char *want; } other[] = {
        { HOOK("host.hooks", MOTH_AT_FN, &rec), "does not have" },
        { HOOK("host.hook", MOTH_AT_TOP, &rec), "top level only" },
        { HOOK("host.hook", MOTH_AT_FN, &more), "context of another size" },
        { HOOK("host.hook", MOTH_AT_FN, 0), "context of another size" },
        { { .name = "host.hook", .fn = t_hook, .params = { MOTH_V_U64, MOTH_V_U64, MOTH_V_U64 },
            .result = MOTH_V_HANDLE, .flags = MOTH_AT_FN }, "other parameters" },
        { HOOK("host.hook", MOTH_AT_FN, &rec), "nothing" },
    };
    /* its programs: 1, 40 bytes at 52, and 2, at 92, which hands it on */
    static const struct { uint32_t at; uint8_t to; const char *want; } byte[] = {
        { 8, 0, "changed" }, { 8, 1, "changed" }, { 8, 16, "changed" },    /* nprogs */
        { 52 + 8, 0, "changed" }, { 52 + 8, 2, "changed" }, { 92 + 8, 1, "changed" },   /* id */
        { 92 + 8, 16, "changed" }, { 92 + 8, 15, "nothing" },
        { 92 + 12, 4, "changed" }, { 92 + 12, 8, "changed" }, { 92 + 12, 1, "changed" },    /* hands */
        { 52 + 12, 2, "changed" }, { 92 + 12, 0, "nothing" },
        { 52 + 20, 0, "changed" }, { 52 + 28, 0, "changed" }, { 52 + 28, 72, "changed" },   /* nwhen, cap_size */
        { 92 + 28, 8, "changed" },
    };
    static const char src[] = "host.later(1, fn(e) { let k = e.x\n"
                              "host.hook(2, fn(d) when d.x == k { return 5 })\nreturn 0 })";
    moth_state_config cfg = { .provider = &nest_pv, .globals = 1, .percpu = 1, .lanes = 1 };
    static const trec ctx = { 6, { 0 }, 0 };
    tuser u = { 0 };
    moth_input in = { &ctx, 0, &u };
    uint8_t image[1024];
    moth_state *s, *t;
    moth_lang_error e;
    moth_result r;
    moth_chunk *c;
    moth_fn *f, *g;
    uint32_t i, len;

    CHECK_EQ(moth_state_new(&s, &cfg, &A), 0);
    CHECK_EQ(moth_compile(&c, s, 0, src, strlen(src), 0, &A, &e), 0);
    CHECK(moth_chunk_run(c, &u, &r) == 0 && u.nkept == 1);
    f = u.fn[0];
    len = moth_fn_pack(f, image, sizeof(image));
    CHECK(len != 0 && len <= sizeof(image) && image[8] == 2);
    for (i = 0; i < sizeof(other) / sizeof(other[0]); i++) {
        moth_provider p = { &other[i].fn, 1, 0, 0 };

        cfg.provider = &p;
        CHECK_EQ(moth_state_new(&t, &cfg, &A), 0);
        UNPACK_WHY(t, image, len, 0, i < 5 ? "host.hook" : 0, other[i].want);
        moth_state_free(t, &A);
    }
    for (i = 0; i < sizeof(byte) / sizeof(byte[0]); i++) {
        uint8_t was = image[byte[i].at];

        CHECK(was != byte[i].to);
        image[byte[i].at] = byte[i].to;
        UNPACK_WHY(s, image, len, 0, 0, byte[i].want);
        image[byte[i].at] = was;
    }
    /* what it hands on is found by its index: that of a program its bytes hold,
       with a block where that has one */
    CHECK_EQ(moth_fn_unpack(&g, s, image, len, 0, &A, &e), 0);
    if (g != 0) {
        uint64_t block = 6;
        moth_exec x;
        moth_fn *k;

        memset(&x, 0, sizeof(x));
        x.prog = &g->p->prog;
        for (i = 0; i < 5; i++) {
            CHECK_EQ(moth_fn_keep(&k, &x, i, (uintptr_t)&block, &A), i == 1 ? 0 : -1);
            moth_fn_free(k, &A);
        }
        CHECK_EQ(moth_fn_keep(&k, &x, 1, 0, &A), -1);
        u.nkept = 0;
        CHECK(moth_fn_run(g, &in, &r) == 0 && u.nkept == 1);
        moth_fn_free(g, &A);
        if (u.nkept == 1) {
            CHECK(moth_fn_run(u.fn[0], &in, &r) == 0 && r.answer == 5);
            moth_fn_free(u.fn[0], &A);
        }
    }
    /* the programs moved to 3 and 5, the instructions as they were: 1 is none */
    image[52 + 8] = 3;
    image[92 + 8] = 5;
    image[92 + 12] = 1 << 3;
    CHECK_EQ(moth_fn_unpack(&g, s, image, len, 0, &A, &e), 0);
    if (g != 0) {
        u.nkept = 0;
        CHECK(moth_fn_run(g, &in, &r) != 0 && r.fault == MOTH_FAULT_HELPER && u.nkept == 0);
        moth_fn_free(g, &A);
    }
    moth_fn_free(f, &A);
    moth_chunk_free(c, &A);
    moth_state_free(s, &A);
}

/* Two chunks compile to the same programs, as the compiler chooses to have
   their loops, all repeated by the VM, or all unrolled, which may be past the
   instructions of a program for both. */
static void same_code(const char *a, const char *b, int line)
{
    static const uint32_t unroll[] = { GEN_UNROLL_NODES, 0, UINT32_MAX };
    const char *src[2] = { a, b };
    uint32_t w, k, i;

    for (w = 0; w < 3; w++) {
        moth_state *s[2] = { 0, 0 };
        moth_chunk *c[2] = { 0, 0 };
        moth_lang_error e[2] = { { 0 }, { 0 } };
        int same = 1;

        for (k = 0; k < 2; k++)
            if (new_state(&s[k], 32, 32, 1, 0) != 0 ||
                lang_compile(&c[k], s[k], 0, src[k], strlen(src[k]), &lim, unroll[w], &A, &e[k]) != 0)
                c[k] = 0;
        if (c[0] == 0 || c[1] == 0) {
            same = w == 2 && c[0] == c[1] && strcmp(e[0].what, e[1].what) == 0;
            if (!same)
                printf("%s:%d: %s, and %s\n", __FILE__, line, e[0].what ? e[0].what : "compiled",
                       e[1].what ? e[1].what : "compiled");
        } else {
            same = moth_chunk_nprogs(c[0]) == moth_chunk_nprogs(c[1]);
        }
        for (i = 0; same && c[0] != 0 && i < moth_chunk_nprogs(c[0]); i++) {
            const moth_prog *p = moth_chunk_prog(c[0], i), *q = moth_chunk_prog(c[1], i);

            same = p->n == q->n && memcmp(p->insns, q->insns, p->n * sizeof(p->insns[0])) == 0;
        }
        checks++;
        if (!same) {
            fails++;
            printf("%s:%d: other code, way %u\n", __FILE__, line, w);
        }
        for (k = 0; k < 2; k++) {
            if (c[k] != 0)
                moth_chunk_free(c[k], &A);
            if (s[k] != 0)
                moth_state_free(s[k], &A);
        }
    }
}

#define SAME_CODE(a, b) same_code((a), (b), __LINE__)

/* A constant's name is its value written again: the same code, wherever an
   integer goes, a loop's max and an array's N included. */
static void test_const(void)
{
    static const trec t443 = { 443, { 3 }, 0 }, t9 = { 9, { 3 }, 0 };
    const char *body = "let s = 0\nlet t = e.x\ns += t * 3 + t * 5 + t * 7 + t * 11 + t * 13\n";
    char a[1024], b[1024];
    moth_state *s;
    moth_chunk *c;
    moth_lang_error e;
    moth_result r;
    tuser u = { .nkept = 0 };
    moth_input in = { &t443, 0, &u };
    uint32_t was = nevery;

    EVAL("const N = 4\nconst M = (N << 2) - 1\nreturn M * N", 60);
    EVAL("const BELOW = -5\nreturn BELOW / 2 == -2 && BELOW < 0", 1);
    EVAL("const TOP: u64 = -1\nreturn TOP > 5", 1);                 /* unsigned, as it says */
    EVAL("const TOP = 0xffffffffffffffff\nreturn TOP > 5", 1);
    EVAL("const ON = true\nconst OFF: bool = false\nif OFF || !ON { return 1 }\nreturn 2", 2);
    EVAL("const X = log2(K) * 2 + u8(300)\nreturn X", 54);          /* K is the provider's, 56 */
    /* a condition, decided as a branch decides it */
    EVAL("const L = 3\nconst D = L > 2 && !(L == 4)\nif D { return 1 }\nreturn 2", 1);
    EVAL("const D = 1 > 2 || 2 > 3 || 3 >= 4\nreturn D", 0);
    EVAL("const D = 1 > 2 || 3 > 2 || 3 >= 4\nreturn D", 1);
    EVAL("const D = 1 > 2 || 2 > 3 || 4 >= 4\nreturn D", 1);
    EVAL("const D = 1 < 2 && 3 < 2 && 3 <= 4\nreturn D", 0);
    EVAL("const D = 1 < 2 && 2 < 3 && 4 < 4\nreturn D", 0);
    EVAL("const D = K in [1, 56, 2] && !(K in [1, 2])\nreturn D", 1);
    EVAL("const D = true in [2 < 1, 1 < 2] && (2 < 1) == false && true != false\nreturn D", 1);
    EVAL("const LOW = -1\nconst D = LOW < 5\nreturn D", 1);        /* signed, */
    EVAL("const TOP: u64 = -1\nconst D = TOP < 5\nreturn D", 0);   /* or not, as its sides are */
    EVAL("const D = -1 < 0xffffffffffffffff\nreturn D", 0);
    EVAL("let t = 0\nfor i in 0..100 max K { t += 1 }\nreturn t", 56);
    /* from where it is declared, and in a function called after */
    EVAL("fn f(a: u64) -> u64 { return a * N }\nconst N = 6\nreturn f(7)", 42);
    /* a let of its name hides it, as it does a global */
    EVAL("const N = 6\nlet N = N + 1\nreturn N", 7);
    EVAL("const N = 3\nlet t = 0\nfor N in 0..N max N { t += N }\nreturn t", 3);

    SAME_CODE("const N = 4\nconst LAST = N - 1\nglobal h: u64[N]\npercpu q: s64[N]\nlet a: u16[N] = [N, 7]\n"
              "for i in 0..N max N { a[i] += h[i] }\nlet t = 0\nfor x in a { t += x }\n"
              "while t > N max 300 { t -= N }\nhost.later(N, fn(e) { q[LAST] += e.v(N) + 1 })\nreturn t / N",
              "global h: u64[4]\npercpu q: s64[4]\nlet a: u16[4] = [4, 7]\n"
              "for i in 0..4 max 4 { a[i] += h[i] }\nlet t = 0\nfor x in a { t += x }\n"
              "while t > 4 max 300 { t -= 4 }\nhost.later(4, fn(e) { q[3] += e.v(4) + 1 })\nreturn t / 4");
    SAME_CODE("const N = 4\nconst LOUD = N > 9 || N in [5, 6]\nlet z = 0\n"
              "host.later(1, fn(e) { if LOUD && e.x > 2 { return 1 }\n"
              "let q = LOUD\nif q == !LOUD { return 2 }\nreturn e.x })",
              "let z = 0\nhost.later(1, fn(e) { if false && e.x > 2 { return 1 }\n"
              "let q = false\nif q == !false { return 2 }\nreturn e.x })");
    /* a loop that holds one weighs it by the constant, unless a let before
       it, or a loop around, has the name: then as it does by any other */
    snprintf(a, sizeof(a), "const N = 2\nlet z = 0\n"
             "host.later(1, fn(e) { for i in 0..5 max 5 { for j in 0..N max 90 {\n%s} } })", body);
    snprintf(b, sizeof(b), "let z = 0\n"
             "host.later(1, fn(e) { for i in 0..5 max 5 { for j in 0..2 max 90 {\n%s} } })", body);
    SAME_CODE(a, b);
    snprintf(a, sizeof(a), "const N = 2\nlet z = 0\n"
             "host.later(1, fn(e) { for i in 0..5 max 5 { let N = e.x\nfor j in 0..N max 90 {\n%s} } })", body);
    snprintf(b, sizeof(b), "let z = 0\n"
             "host.later(1, fn(e) { for i in 0..5 max 5 { let M = e.x\nfor j in 0..M max 90 {\n%s} } })", body);
    SAME_CODE(a, b);
    snprintf(a, sizeof(a), "const N = 2\nlet z = 0\n"
             "host.later(1, fn(e) { for N in 0..5 max 5 { for j in 0..N max 90 {\n%s} } })", body);
    snprintf(b, sizeof(b), "let z = 0\n"
             "host.later(1, fn(e) { for M in 0..5 max 5 { for j in 0..M max 90 {\n%s} } })", body);
    SAME_CODE(a, b);
    snprintf(a, sizeof(a), "const N = 2\nlet z = 0\n"
             "host.later(1, fn(e) { for i in 0..2 max 2 { for N in 0..5 max 5 { for j in 0..N max 90 {\n%s} } } })", body);
    snprintf(b, sizeof(b), "let z = 0\n"
             "host.later(1, fn(e) { for i in 0..2 max 2 { for M in 0..5 max 5 { for j in 0..M max 90 {\n%s} } } })", body);
    SAME_CODE(a, b);
    snprintf(a, sizeof(a), "const N = 2\nlet z = 0\n"
             "host.later(1, fn(e) { for i in 0..5 max 5 { let a: u8[N]\nlet N = 9\nfor x in a {\n%s} } })", body);
    snprintf(b, sizeof(b), "let z = 0\n"
             "host.later(1, fn(e) { for i in 0..5 max 5 { let a: u8[2]\nlet N = 9\nfor x in a {\n%s} } })", body);
    SAME_CODE(a, b);

    /* and a loop's own name is not in scope in its range */
    snprintf(a, sizeof(a), "const N = 2\nlet z = 0\nhost.later(1, fn(e) { for N in 0..N max 90 {\n%s} })", body);
    snprintf(b, sizeof(b), "let z = 0\nhost.later(1, fn(e) { for M in 0..2 max 90 {\n%s} })", body);
    SAME_CODE(a, b);

    /* in a when, a constant and not a capture; the chunk's own, so a later
       chunk has no such name, and may give it to something else */
    CHECK_EQ(new_state(&s, 8, 8, 1, 0), 0);
    c = compile_in(s, 0, "const PORT = 443\nhost.later(1, fn(e) when e.x == PORT { return e.v(0) + PORT })", __LINE__);
    CHECK(c != 0 && moth_chunk_run(c, &u, &r) == 0 && u.nkept == 1);
    if (u.nkept == 1) {
        uint32_t n;
        const moth_test *t = moth_fn_when(u.fn[0], &n);

        CHECK(n == 1 && t[0].k == 443 && t[0].cmp == MOTH_EQ);
        CHECK(moth_fn_run(u.fn[0], &in, &r) == 0 && r.answer == 446);
        in.ctx = &t9;
        CHECK(moth_fn_run(u.fn[0], &in, &r) == 0 && r.answer == 0);
        moth_fn_free(u.fn[0], &A);
    }
    nevery = was;
    moth_chunk_free(c, &A);
    c = 0;
    CHECK(moth_compile(&c, s, 0, "return PORT + 1", 15, 0, &A, &e) != 0 && strcmp(e.what, "no such name") == 0);
    CHECK_EQ(run_in(s, 0, "global PORT: u64 = 5\nreturn PORT", __LINE__), 5);
    CHECK(moth_compile(&c, s, 0, "const PORT = 1\nreturn PORT", 26, 0, &A, &e) != 0 && e.line == 1 && e.col == 7);
    moth_state_free(s, &A);

    REFUSE("const N = 4\nN = 3", 2, 1, "a constant is not assigned");
    REFUSE("const N = 4\nconst N = 4", 2, 7, "by the name of a constant");
    REFUSE("const K = 4", 1, 7, "by the name of a constant");
    REFUSE("const g = 4\nglobal g: u64", 2, 8, "by the name of a constant");
    REFUSE("const g = 4\npercpu g: u64", 2, 8, "by the name of a constant");
    REFUSE("const f = 4\nfn f() -> u64 { return 1 }", 2, 1, "by the name of a constant");
    REFUSE("fn f() -> u64 { return 1 }\nconst f = 4", 2, 7, "a function by this name");
    REFUSE("global g: u64\nconst g = 4", 2, 7, "by the name of a value in the state");
    REFUSE("const N = N + 1", 1, 11, "no such name");
    REFUSE("return N\nconst N = 1", 1, 8, "no such name");
    /* its value is one the compile knows, however the loops around compile */
    REFUSE("let x = 3\nconst N = x", 2, 7, "worked out as the chunk compiles");
    REFUSE("const N = host.add3(1, 2, 3)", 1, 7, "worked out as the chunk compiles");
    REFUSE("const N = host.add3(1, 2, 3) > 2", 1, 7, "worked out as the chunk compiles");
    REFUSE("let x = 3\nconst N = 1 in [2, x]", 2, 7, "worked out as the chunk compiles");
    REFUSE("let x = 3\nconst N = true || x > 2", 2, 7, "worked out as the chunk compiles");
    REFUSE("let a: u8[4]\nconst N = starts(a, \"ab\")", 2, 7, "worked out as the chunk compiles");
    REFUSE("const N = 1 / 0", 1, 13, "a division by a constant 0");
    REFUSE("const N: bool = 1", 1, 7, "another type than the constant says");
    REFUSE("const N: u64 = 3 > 2", 1, 7, "another type than the constant says");
    /* a condition is refused where a branch refuses it, a part another
       decides included */
    REFUSE("const N = false && 1 / 0 == 1", 1, 22, "a division by a constant 0");
    REFUSE("const N = 3 && true", 1, 11, "a condition is a bool");
    REFUSE("const N = true || 3", 1, 19, "a condition is a bool");
    REFUSE("const N = !3", 1, 12, "a condition is a bool");
    REFUSE("const N = true > false", 1, 16, "do not compare");
    REFUSE("const N = 1 in [1, true]", 1, 20, "do not compare");
    REFUSE("const N = 1 < 2\nlet a: u8[N]", 2, 11, "the name of a constant");
    REFUSE("const N: u64[2] = 1", 1, 17, "one value, not an array");
    REFUSE("const N: u64", 1, 13, "= after const's name");
    REFUSE("const = 3", 1, 7, "a name after const");
    REFUSE("if true { const N = 3 }", 1, 11, "at top level");
    REFUSE("host.later(1, fn(e) { const N = 3 })", 1, 23, "at top level");
    /* a count is an integer or a constant, in bounds as the integer would be */
    REFUSE("const N = 0\nfor i in 0..3 max N { }", 2, 19, "max is from 1 to 32767");
    REFUSE("const N = 32768\nlet x = 0\nwhile x > 1 max N { }", 3, 17, "max is from 1 to 32767");
    REFUSE("const N = -1\nlet a: u8[N]", 2, 11, "no more than 256 bytes");
    REFUSE("const N = 33\nlet a: u64[N]", 2, 12, "no more than 256 bytes");
    REFUSE("const N = 65536\nglobal a: u64[N]", 2, 15, "N from 1 to 65535");
    REFUSE("const N = 0\npercpu a: u64[N]", 2, 15, "N from 1 to 65535");
    REFUSE("const N = true\nlet a: u8[N]", 2, 11, "the name of a constant");
    REFUSE("let n = 4\nlet a: u8[n]", 2, 11, "the name of a constant");
    REFUSE("const N = 3\nlet N = 5\nlet a: u8[N]", 3, 11, "the name of a constant");
    REFUSE("for i in 1..4 max 4 { for j in 0..3 max i { } }", 1, 41, "the name of a constant");
    REFUSE("for i in 0..3 max \"a\" { }", 1, 19, "max takes a number");
}

/* The instructions of program `p` that load from its stack or store there,
   those the load proved too. */
static uint32_t on_stack(const moth_prog *p)
{
    uint32_t i, n = 0;

    for (i = 0; i < p->n; i++) {
        moth_insn in = moth_prog_insn(p, i);

        if (in.op == ISA_LD_IMM64)
            i++;
        else if (ISA_CLASS(in.op) == ISA_LDX)
            n += in.regs >> 4 == 10;
        else if (ISA_CLASS(in.op) == ISA_ST || ISA_CLASS(in.op) == ISA_STX)
            n += (in.regs & 15) == 10;
    }
    return n;
}

/* Those that load or store where the load could not prove they land. */
static uint32_t unproved(const moth_prog *p)
{
    uint32_t i, n = 0;

    for (i = 0; i < p->n; i++) {
        uint8_t cls = ISA_CLASS(p->insns[i].op), mode = ISA_MODE(p->insns[i].op);

        if (p->insns[i].op == ISA_LD_IMM64)
            i++;
        else
            n += (cls == ISA_LDX || cls == ISA_ST || cls == ISA_STX) &&
                 (mode == ISA_MEM || mode == ISA_ATOMIC || mode == ISA_MEMSX);
    }
    return n;
}

/* One chunk as gen_opt.c leaves it and as it is laid out: the function each
   hands host.later runs with every record to the same end, in no more steps,
   and leaves the state the same, and the load proves as much of it. Into *n its instructions and those on its
   stack: made shorter, then plain. */
static void opt_same(const char *src, uint32_t n[2][2], int line)
{
    static const trec in[] = {
        { 0, { 0 }, 0 },
        { 1, { 1, 2, 3, 4, 5, 6 }, -1 },
        { 2, { 7, 0, 7, 0, 7, 0 }, 9 },
        { 5, { 1ull << 63, 1ull << 32, 65536, 255, 100, 3 }, -300 },
        { 6, { 6, 5, 4, 3, 2, 1 }, 1 },
        { UINT64_MAX, { UINT64_MAX, 8, 64, 1000, 0, 1 }, INT64_MIN },
    };
    moth_lang_limits wide = { .arena = 256 << 10, .insns = 32768 };
    moth_state *s[2] = { 0, 0 };
    moth_chunk *c[2] = { 0, 0 };
    moth_lang_error e = { 0 };
    tuser u[2] = { { .nkept = 0 }, { .nkept = 0 } };
    uint32_t i, k, was = nevery;
    moth_result r[2];

    memset(n, 0, 4 * sizeof(uint32_t));
    for (k = 0; k < 2; k++) {
        int rc = new_state(&s[k], 16, 16, 1, 0);

        if (rc == 0)
            rc = k == 0 ? lang_compile(&c[k], s[k], 0, src, strlen(src), &wide, GEN_UNROLL_NODES, &A, &e)
                        : lang_compile_plain(&c[k], s[k], 0, src, strlen(src), &wide, GEN_UNROLL_NODES, &A, &e);
        checks++;
        if (rc != 0 || moth_chunk_run(c[k], &u[k], &r[k]) != 0 || u[k].nkept != 1) {
            fails++;
            printf("%s:%d: %s: %u:%u %s\n", __FILE__, line, k == 0 ? "shorter" : "plain", e.line, e.col,
                   e.what ? e.what : "its top level");
            goto out;
        }
        n[k][0] = moth_chunk_prog(c[k], (uint32_t)u[k].kept[0][1])->n;
        n[k][1] = on_stack(moth_chunk_prog(c[k], (uint32_t)u[k].kept[0][1]));
    }
    CHECK(moth_chunk_prog(c[0], 1)->cost <= moth_chunk_prog(c[1], 1)->cost && n[0][0] <= n[1][0]);
    CHECK(unproved(moth_chunk_prog(c[0], 1)) <= unproved(moth_chunk_prog(c[1], 1)));
    for (i = 0; i < sizeof(in) / sizeof(in[0]); i++) {
        for (k = 0; k < 2; k++) {
            moth_input run = { &in[i], 0, &u[k] };

            u[k].nput = 0;
            moth_fn_run(u[k].fn[0], &run, &r[k]);
        }
        checks++;
        if (r[0].fault != r[1].fault || r[0].lang != r[1].lang || r[0].line != r[1].line ||
            r[0].col != r[1].col || r[0].steps > r[1].steps ||
            (r[0].fault == MOTH_FAULT_NONE && r[0].answer != r[1].answer) || u[0].nput != u[1].nput ||
            memcmp(u[0].put, u[1].put, sizeof(u[0].put)) != 0 ||
            state_value(s[0], "g") != state_value(s[1], "g")) {
            fails++;
            printf("%s:%d: record %u: shorter %llu, fault %d at %u:%u, %llu steps; plain %llu, fault %d at %u:%u, "
                   "%llu steps\n", __FILE__, line, i, (unsigned long long)r[0].answer, (int)r[0].lang, r[0].line,
                   r[0].col, (unsigned long long)r[0].steps, (unsigned long long)r[1].answer, (int)r[1].lang,
                   r[1].line, r[1].col, (unsigned long long)r[1].steps);
        }
    }
out:
    for (k = 0; k < 2; k++) {
        if (u[k].nkept != 0)
            moth_fn_free(u[k].fn[0], &A);
        if (c[k] != 0)
            moth_chunk_free(c[k], &A);
        if (s[k] != 0)
            moth_state_free(s[k], &A);
    }
    nevery = was;
}

#define OPT_SAME(src) opt_same((src), n, __LINE__)

/* A program the host runs is made shorter once it is laid out: the same
   program, by every record it is run with, and one that keeps what fits of
   its lets off the stack. */
static void test_opt(void)
{
    static const char some[] =
        "global g: u64\npercpu p: u64\nlet k = host.add3(1, 2, 3)\n"
        "fn f(a: u64) -> u64 { let s = a\nfor i in 0..(a & 7) max 200 { s += i * a }\nreturn s }\n"
        "host.later(1, fn(e) {\nlet a: u64[4]\na[e.x & 3] = k\nlet q = host.read(e.x) else { g += err\nreturn 1 }\n"
        "p += q\nreturn f(q) + f(a[1] + e.v(2)) / e.v(1) })";
    char src[2048], *b;
    uint32_t n[2][2], i;
    moth_lang_error e;
    moth_chunk *c;
    moth_state *s;
    int left;

    /* a let is a register, a constant is in the instruction that uses it, and
       one nothing reads is not there: r6 = e, e's two loads, * 3, the sum, the
       EXIT */
    OPT_SAME("host.later(1, fn(e) {\nlet a = 3\nlet c = e.x\nlet b = c * a\nlet d = c * 9\nreturn b + e.v(0) })");
    CHECK_EQ(n[0][0], 6);
    CHECK_EQ(n[0][1], 0);
    CHECK(n[1][1] >= 6);
    /* one written twice, on one way of two, or both */
    OPT_SAME("host.later(1, fn(e) {\nlet a = 3\nif e.x > 1 { a = e.v(0) }\nlet b = a\na += 1\nreturn a * b })");
    CHECK_EQ(n[0][1], 0);
    OPT_SAME("host.later(1, fn(e) {\nlet a = 0\nif e.x > 1 { a = 7 } else { a = 9 }\nreturn a - e.x })");
    CHECK_EQ(n[0][1], 0);
    /* two that swap, where a copy may not share a register */
    OPT_SAME("host.later(1, fn(e) {\nlet a = e.x\nlet b = e.v(0)\nlet t = a\na = b\nb = t\nreturn a * 3 + b })");
    CHECK_EQ(n[0][1], 0);

    /* more than the registers hold: what does not fit stays on the stack */
    b = src + sprintf(src, "global g: u64\nhost.later(1, fn(e) {\n");
    for (i = 0; i < 20; i++)
        b += sprintf(b, "let a%u = e.v(%u) + %u\n", i, i % 6, i);
    for (i = 0; i < 20; i++)
        b += sprintf(b, "if a%u > a%u { a%u ^= a%u * a%u }\n", i, (i + 7) % 20, (i + 3) % 20, i, (i + 11) % 20);
    b += sprintf(b, "g += a3\nreturn a0");
    for (i = 1; i < 20; i++)
        b += sprintf(b, " + a%u * %u", i, i);
    sprintf(b, " })");
    OPT_SAME(src);
    CHECK(n[0][1] > 0 && n[0][1] < n[1][1]);

    /* over a call r6 to r9 are kept, and r6 is e while it is read again: three
       fit, and a fourth is written to the stack and read back */
    OPT_SAME("host.later(1, fn(e) {\nlet a = e.x\nlet b = e.v(0)\nlet c = e.v(1)\nhost.put(a)\n"
             "return a + b * c - e.v(3) })");
    CHECK_EQ(n[0][1], 0);
    OPT_SAME("host.later(1, fn(e) {\nlet a = e.x\nlet b = e.v(0)\nlet c = e.v(1)\nlet d = e.v(2)\nhost.put(a)\n"
             "return a + b * c - d - e.v(3) })");
    CHECK_EQ(n[0][1], 2);
    /* and an answer nothing reads still takes r0 */
    OPT_SAME("host.later(1, fn(e) {\nlet a = e.x * 5\nhost.read(e.x) else 1\nhost.put(a)\nreturn a })");

    /* a load nothing reads the value of still writes a register */
    OPT_SAME("let k = host.add3(1, 2, 3)\nhost.later(1, fn(e) {\nlet a = e.x\na = k\nlet b = e.x\n"
             "return a + b * 2 })");
    /* a let whose register a value over a call needs gives it up */
    OPT_SAME("global g: u64\nlet k = host.add3(1, 2, 3)\nhost.later(1, fn(e) {\nlet a = e.x\n"
             "a |= k + (e.x & e.x + host.add3(e.x, k, g))\nreturn a })");
    /* a copy shares a register only with the value it is a copy of */
    OPT_SAME("global g: u64\nfn f(a: u64) -> u64 {\nif !(1 != a && 1 != 1) { }\nreturn host.add3(g, a, 1) }\n"
             "host.later(1, fn(e) {\nlet a = e.x\nlet b = e.x\nlet c = host.add3(1, f(e.x), 1)\n"
             "return a + b + c })");

    /* a loop the VM repeats, inside another: what one pass leaves the next
       finds, its name written too, and one that leaves on its first pass */
    OPT_SAME("host.later(1, fn(e) {\nlet s = 0\nlet t = 1\nfor i in 0..(e.x & 63) max 300 {\nlet w = t\n"
             "for j in 0..(i & 3) max 200 { s += w * j\nt ^= s }\nif s > 100000 { break }\nif t == 9 { continue }\n"
             "t += i }\nreturn s + t })");
    CHECK_EQ(n[0][1], 0);
    OPT_SAME("host.later(1, fn(e) {\nlet n = e.x & 15\nlet s = 0\nwhile n > 0 max 300 { n -= 1\ns += e.v(n % 6) }\n"
             "return s })");
    OPT_SAME("host.later(1, fn(e) {\nlet s = e.x\nfor i in 0..s max 300 { s += 2\nbreak } else { s = 0 }\nreturn s })");

    /* a function of its own: its arguments, r6 to r9 free in it, two callers */
    OPT_SAME("fn f(a: u64, b: u64, c: u64) -> u64 { let s = a\nlet h = b\nfor i in 0..(c & 7) max 200 {\n"
             "s += h * i\nh ^= s >> 3 }\nreturn s - c }\n"
             "host.later(1, fn(e) {\nlet a = f(e.x, e.v(0), e.v(1))\nreturn a * 3 + f(e.v(2), a, e.x) })");
    CHECK_EQ(n[0][1], 0);
    /* and one that calls another, with a value over it */
    OPT_SAME("fn h(a: u64) -> u64 { let s = 0\nfor i in 0..(a & 7) max 200 { s += i ^ a }\nreturn s }\n"
             "fn f(a: u64, b: u64) -> u64 { let s = 1\nfor i in 0..(b & 3) max 200 { s += h(a + i) * b }\nreturn s }\n"
             "host.later(1, fn(e) { return f(e.x, e.v(0)) + h(e.v(1)) + f(3, e.v(2)) })");

    /* what an address reaches is on the stack: an array, an error, a block */
    OPT_SAME("host.later(1, fn(e) {\nlet a: u8[7]\nlet b: s16[3]\nlet k = e.x & 1\na[k] = 200\na[6] = e.v(0)\nb[k] = -5\n"
             "b[2] += 3\nlet t = 0\nfor x in a { t += x }\nfor x in b { t += x }\nreturn t + a[k + 5] })");
    CHECK(n[0][1] > 0);
    OPT_SAME("host.later(1, fn(e) {\nlet a = e.x + 1\nlet q = host.read(e.x) else { return err * 100 + a }\n"
             "let r = host.read(q) else a\nreturn q * a + r })");
    OPT_SAME("host.later(1, fn(e) {\nlet b: u8[8]\nlet l = host.cstr(e.x, b) else { return err }\nlet k = l & 7\n"
             "return l * 256 + b[k] })");
    /* an array of s64, each element a slot like a let's: the host reads what
       was stored in it, and what it stored is read */
    OPT_SAME("global g: u64\nhost.later(1, fn(e) {\nlet a: s64[3]\nlet k = e.x\na[0] = k\na[1] = e.s\na[k & 1] += 2\n"
             "let r = host.call(k, 1, a) else { return err }\na[2] = r\ng = host.call(r, 2, a) else 0\n"
             "return a[0] * 3 + a[2] - k })");
    OPT_SAME("host.later(1, fn(e) {\nlet a = [e.x, 1, e.s]\nlet q = host.call(1, e.v(0), a) else { return err * 10 }\n"
             "a = [q]\nreturn (host.call(2, 1, a) else 5) + (host.call(q, 0) else 6) })");
    OPT_SAME("let a = host.add3(1, 2, 3)\nlet b = host.add3(4, 5, 6)\nlet z = host.add3(7, 8, 9)\n"
             "host.later(1, fn(e) { if e.x > 1 { return a * b }\nreturn a + b + a * z })");

    /* cas's old value and its answer are in r0 */
    OPT_SAME("global g: u64\nhost.later(1, fn(e) {\nlet a = e.x\nlet b = e.v(0)\nlet was = a * 2\n"
             "if cas(g, a, b) { b += 1 }\nlet o = swap(g, b + was)\nreturn o + a + b * was })");
    CHECK_EQ(n[0][1], 0);

    /* a fault is where it was: past an array, by 0, in a function, in a loop */
    OPT_SAME("global g: u64\nhost.later(1, fn(e) {\nlet i = e.x\nlet d = i + 1\ng += 1\nlet t = e.v(i)\ng += 1\n"
             "return t / d + 7 % (i - 1) })");
    OPT_SAME("fn f(a: u64, b: u64) -> u64 {\nlet s = 0\nfor i in 0..5 max 200 {\ns += a / (b - i) }\nreturn s }\n"
             "host.later(1, fn(e) {\nlet a: u64[4]\nlet i = e.x\na[i] = 1\n"
             "return f(e.v(0), e.v(1)) + f(a[0], i) })");

    /* a loop left with values over calls, which want r6 once nothing reads e:
       the load still knows that r6 is e in the passes */
    OPT_SAME("host.later(1, fn(e) {\nlet s = 0\nfor i in 0..e.x max 300 {\ns += e.v(0) + e.v(1)\n"
             "if s > 9 {\nlet a = s * 3\nlet b = s ^ 5\nlet c = s >> 1\nlet d = s | 64\nhost.put(a)\n"
             "return a * b + c * d + s }\n}\nreturn s })");

    /* no memory, wherever it runs out: nothing is left of the chunk */
    for (left = 0;; left++) {
        int room = left;
        moth_alloc few = { few_alloc, host_free, &room };

        CHECK_EQ(new_state(&s, 8, 8, 1, 0), 0);
        if (moth_compile(&c, s, 0, some, strlen(some), 0, &few, &e) == 0)
            break;
        CHECK(e.what != 0 && state_value(s, "g") == 0xbad);
        moth_state_free(s, &A);
    }
    CHECK(left > 20);
    moth_chunk_free(c, &A);
    moth_state_free(s, &A);
    OPT_SAME(some);
}

int main(void)
{
    test_expressions();
    test_precedence();
    test_arith();
    test_log2();
    test_fold();
    test_insns_limit();
    test_conditions();
    test_calls();
    test_division_fault();
    test_fault_where();
    test_fn_keep();
    test_hostfn_table();
    test_left_out();
    test_globals();
    test_functions();
    test_swap_cas();
    test_else();
    test_u8_array();
    test_s64_array();
    test_index();
    test_named_fn();
    test_own_calls();
    test_rolled();
    test_index_below();
    test_list_fill();
    test_walk();
    test_walk_list();
    test_in();
    test_loop();
    test_ctx_index();
    test_ctx_widths();
    test_when();
    test_when_capture();
    test_ctx_bytes();
    test_hook();
    test_reads();
    test_named_scope();
    test_names();
    test_capture();
    test_state();
    test_fn_per_chunk();
    test_dotted_name();
    test_spaces();
    test_slot_reuse();
    test_state_arrays();
    test_lanes();
    test_keep_max();
    test_whole();
    test_sent();
    test_lane_sum();
    test_lane_read();
    test_refusals();
    test_chain();
    test_limits();
    test_tables();
    test_result_whole();
    test_fn_cost();
    test_pack();
    test_pack_nested();
    test_pack_s64_array();
    test_unpack_refusals();
    test_nested_refusals();
    test_fn_count();
    test_const();
    test_opt();
    CHECK_EQ(nevery, 0);        /* each test freed the functions its host kept */
    printf("lang: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
