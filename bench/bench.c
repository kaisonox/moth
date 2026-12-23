/* SPDX-License-Identifier: GPL-2.0-only */
/* What a run costs in time, beside what it costs in steps. Each case is a
   program run many times on one thread; a line gives the fastest of several
   rounds, per run and per step, a step being an instruction or a helper at
   its declared cost, as moth_load counts them.

   The VM cases isolate one thing each: a run that does nothing, the stack's
   zeroing, an instruction that touches no memory, a load from each region,
   and an atomic. The language cases are what a chunk compiles to. The last
   cases run one program on several threads at once, each pinned to a CPU of
   the process's own, so `taskset` picks the CPUs. */
#define _GNU_SOURCE
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "moth.h"
#include "../src/lang.h"        /* moth_chunk_prog: the program measured */
#include "../test/asm.h"

#define ROUNDS  7
#define MIN_NS  200e6       /* a round runs at least this long */

static void *b_alloc(void *ud, size_t n) { (void)ud; return malloc(n); }
static void b_free(void *ud, void *p) { (void)ud; free(p); }
static const moth_alloc A = { b_alloc, b_free, 0 };

static double now_ns(void)
{
    struct timespec t;

    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1e9 + (double)t.tv_nsec;
}

static volatile uint64_t sink;

/* Runs `p` with `ctx` on lanes 0..3 in turn: the fastest round's ns per run. */
static double time_runs(const moth_prog *p, const void *const *ctx, uint32_t nctx)
{
    double best = 0;
    uint64_t n = 1024, i, r = 0, acc = 0;
    moth_exec x;
    int round;

    memset(&x, 0, sizeof(x));
    x.prog = p;
    /* grow the count until a round is long enough to time */
    for (;;) {
        double t0 = now_ns(), t;

        for (i = 0; i < n; i++) {
            x.ctx = ctx[i % nctx];
            x.lane = (uint32_t)(i & 3);
            if (moth_run(&x, &r) != 0) {
                printf("a run faulted: %d at %u\n", (int)x.fault, x.fault_pc);
                exit(1);
            }
            acc += r;
        }
        t = now_ns() - t0;
        if (t >= MIN_NS / 8)
            break;
        n *= 2;
    }
    n *= 8;
    for (round = 0; round < ROUNDS; round++) {
        double t0 = now_ns(), t;

        for (i = 0; i < n; i++) {
            x.ctx = ctx[i % nctx];
            x.lane = (uint32_t)(i & 3);
            (void)moth_run(&x, &r);
            acc += r;
        }
        t = (now_ns() - t0) / (double)n;
        if (round == 0 || t < best)
            best = t;
    }
    sink = acc;
    return best;
}

static void report(const char *name, const char *what, const moth_prog *p, double ns)
{
    printf("%-10s %5u %6llu %9.1f %8.2f   %s\n", name, p->n, (unsigned long long)p->cost,
           ns, ns / (double)p->cost, what);
}

/* ---- the VM on its own ----------------------------------------------------- */

static uint64_t b_nop(moth_exec *x, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5)
{
    return a1;
}

static const moth_helper vm_helpers[] = { { 1, 1, b_nop, "nop" } };

static moth_map maps[4];
static moth_map *mapp[4] = { &maps[0], &maps[1], &maps[2], &maps[3] };
static uint64_t vm_ctx[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };

static const moth_env vm_env = { vm_helpers, 1, mapp, 4, sizeof(vm_ctx), 0, 0, 0, 0 };

static void vm_case(const char *name, const char *what, const moth_insn *code, uint32_t n)
{
    static const void *ctx[1] = { vm_ctx };
    moth_prog p;
    moth_error e;

    if (moth_load(&p, code, n, &vm_env, &A, &e) != MOTH_OK) {
        printf("%s: the load refused it at %u: %s\n", name, e.pc, e.what);
        exit(1);
    }
    report(name, what, &p, time_runs(&p, ctx, 1));
    moth_unload(&p, &A);
}

#define BODY 64

/* A map's address into `d`: two slots. */
static uint32_t put_ldmap(moth_insn *code, uint32_t n, int d, int map)
{
    moth_insn w[2] = { LDMAP(d, map, 0) };

    code[n] = w[0];
    code[n + 1] = w[1];
    return n + 2;
}

static void vm_cases(void)
{
    moth_insn code[2 * BODY + 8];
    uint32_t n, i;

    for (i = 0; i < 4; i++)
        if (moth_map_init(&maps[i], i == 3 ? MOTH_MAP_PERCPU_ARRAY : MOTH_MAP_ARRAY,
                          8 * BODY, 1, 4, &A) != 0)
            exit(1);

    n = 0;
    code[n++] = MOV64_K(0, 0);
    code[n++] = EXIT();
    vm_case("empty", "MOV, EXIT: what every run pays", code, n);

    n = 0;
    code[n++] = ST(ISA_DW, 10, -8, 0);
    code[n++] = MOV64_K(0, 0);
    code[n++] = EXIT();
    vm_case("stack0", "one store to the stack: the 512 bytes zeroed", code, n);

    n = 0;
    code[n++] = MOV64_K(0, 1);
    for (i = 0; i < BODY; i++)
        code[n++] = i & 1 ? ALU64_K(ISA_XOR, 0, (int32_t)i) : ALU64_X(ISA_ADD, 0, 0);
    code[n++] = EXIT();
    vm_case("alu", "ADD and XOR on registers", code, n);

    n = 0;
    code[n++] = MOV64_K(0, 0);
    for (i = 0; i < BODY / 2; i++) {
        code[n++] = STX(ISA_DW, 10, 0, -8 * (int)(i + 1));
        code[n++] = LDX(ISA_DW, 2, 10, -8 * (int)(i + 1));
    }
    code[n++] = EXIT();
    vm_case("stack", "a store and a load, the stack", code, n);

    n = 0;
    code[n++] = MOV64_K(0, 0);
    for (i = 0; i < BODY; i++)
        code[n++] = LDX(ISA_DW, 0, 1, 8 * (int)(i & 7));
    code[n++] = EXIT();
    vm_case("ctx", "a load, the context: past the stack", code, n);

    n = 0;
    n = put_ldmap(code, n, 2, 0);
    code[n++] = MOV64_K(0, 0);
    for (i = 0; i < BODY - 1; i++)
        code[n++] = LDX(ISA_DW, 0, 2, 8 * (int)i);
    code[n++] = EXIT();
    vm_case("map0", "a load, the first map", code, n);

    n = 0;
    n = put_ldmap(code, n, 2, 3);
    code[n++] = MOV64_K(0, 0);
    for (i = 0; i < BODY - 1; i++)
        code[n++] = LDX(ISA_DW, 0, 2, 8 * (int)i);
    code[n++] = EXIT();
    vm_case("map3", "a load, the fourth map, per lane", code, n);

    n = 0;
    n = put_ldmap(code, n, 2, 0);
    code[n++] = MOV64_K(3, 1);
    for (i = 0; i < BODY - 2; i++)
        code[n++] = ATOM(ISA_DW, 2, 3, 8 * (int)i, ISA_ADD);
    code[n++] = MOV64_K(0, 0);
    code[n++] = EXIT();
    vm_case("atomic", "an atomic add, one thread", code, n);

    n = 0;
    code[n++] = MOV64_K(0, 0);
    for (i = 0; i < BODY / 2; i++)
        code[n++] = CALL(1);
    code[n++] = EXIT();
    vm_case("call", "a helper that answers its argument, at cost 1", code, n);

    /* a call to the program's own function, which adds 1 and returns */
    n = 0;
    code[n++] = MOV64_K(0, 0);
    for (i = 0; i < BODY / 4; i++)
        code[n++] = I(ISA_JMP | ISA_CALL, 0, ISA_PSEUDO_CALL, 0, (int32_t)(BODY / 4 - i));
    code[n++] = EXIT();
    code[n++] = ALU64_K(ISA_ADD, 0, 1);
    code[n++] = EXIT();
    vm_case("lcall", "a call of the program's own: CALL, ADD, EXIT", code, n);

    for (i = 0; i < 4; i++)
        moth_map_fini(&maps[i], &A);
}

/* ---- what the language compiles to ----------------------------------------- */

struct packet { uint64_t len, proto, port, v[6]; };

static const moth_field packet_fields[] = {
    { "len",   0,  0, MOTH_W_U64 },
    { "proto", 8,  0, MOTH_W_U64 },
    { "port",  16, 0, MOTH_W_U64 },
    { "v",     24, 6, MOTH_W_U64 },
};
static const moth_ctx_type packet = { packet_fields, 4, sizeof(struct packet) };

static uint32_t kept;

/* Keeps the function, and no block: a function that captured is refused. */
static uint64_t b_on_packet(moth_exec *x, uint64_t prog, uint64_t cap, uint64_t a3, uint64_t a4, uint64_t a5)
{
    if (cap != 0) {
        x->fault = MOTH_FAULT_HELPER;
        return 0;
    }
    kept = (uint32_t)prog;
    return 1;
}

static uint64_t b_quota(moth_exec *x, uint64_t port, uint64_t err, uint64_t a3, uint64_t a4, uint64_t a5)
{
    if (port == 0) {
        moth_fail(err, 1);
        return 0;
    }
    return 1200;
}

static const moth_hostfn fns[] = {
    { .name = "net.on_packet", .fn = b_on_packet, .cost = 10, .params = { MOTH_P_FN },
      .result = MOTH_V_HANDLE, .flags = MOTH_AT_TOP, .ctx = &packet },
    { .name = "net.quota", .fn = b_quota, .cost = 4, .params = { MOTH_V_U64 },
      .result = MOTH_V_U64, .flags = MOTH_AT_FN | MOTH_FAILS },
};
static const moth_const consts[] = { { "TCP", 6 } };
static const moth_provider net = { fns, 2, consts, 1 };

/* The README's chunk. */
static const char hook_src[] =
    "global seen: u64\n"
    "percpu bytes: u64\n"
    "global dropped: u64\n"
    "fn jumbo(n: u64) -> bool { return n > 1500 }\n"
    "global hook = net.on_packet(fn(p) {\n"
    "    seen += 1\n"
    "    bytes += p.len\n"
    "    if p.proto != TCP { return 0 }\n"
    "    let quota = net.quota(p.port) else return 0\n"
    "    if jumbo(p.len) || p.len > quota {\n"
    "        dropped += 1\n"
    "        return 1\n"
    "    }\n"
    "    return 0\n"
    "})\n";

/* A callback with no shared write: a loop over the context into an array on
   its stack, and the lane's own sum. */
static const char loop_src[] =
    "percpu total: u64\n"
    "net.on_packet(fn(p) {\n"
    "    let h: u64[4]\n"
    "    for i in 0..6 max 6 { h[p.v(i) & 3] += p.v(i) }\n"
    "    let s = 0\n"
    "    for j in 0..4 max 4 { s = s * 31 + h[j] }\n"
    "    total += s\n"
    "    return s\n"
    "})\n";

static const char unroll_src[] =
    "net.on_packet(fn(p) {\n"
    "    let s = 0\n"
    "    for i in 0..60 max 60 { s += i }\n"
    "    return s\n"
    "})\n";

static const char rolled_src[] =
    "net.on_packet(fn(p) {\n"
    "    let s = 0\n"
    "    let n = 60\n"
    "    for i in 0..n max 300 { s += i }\n"
    "    return s\n"
    "})\n";

static const char adds_src[] =
    "percpu hits: u64[8]\n"
    "net.on_packet(fn(p) {\n"
    "    hits[p.proto & 7] += 1\n"
    "    hits[(p.port >> 3) & 7] += p.len\n"
    "    hits[p.port & 7] += 1\n"
    "    hits[(p.len >> 4) & 7] -= 1\n"
    "})\n";

static void lang_case(const char *name, const char *what, const char *src, uint32_t flags)
{
    static struct packet pk[4] = {
        { 100, 6, 80, { 1, 2, 3, 4, 5, 6 } },
        { 1600, 6, 80, { 7, 8, 9, 10, 11, 12 } },
        { 300, 17, 53, { 0, 0, 0, 0, 0, 0 } },
        { 1300, 6, 443, { 3, 1, 4, 1, 5, 9 } },
    };
    static const void *ctx[4] = { &pk[0], &pk[1], &pk[2], &pk[3] };
    moth_state *s;
    moth_chunk *c;
    moth_lang_error e;
    moth_result r;

    if (moth_state_new(&s, &(moth_state_config){ .provider = &net, .globals = 16, .percpu = 16,
                                                 .lanes = 4, .flags = flags }, &A) != 0)
        exit(1);
    if (moth_compile(&c, s, 0, src, strlen(src), 0, &A, &e) != 0) {
        printf("%s: %u:%u: %s\n", name, e.line, e.col, e.what);
        exit(1);
    }
    if (moth_chunk_run(c, 0, &r) != 0)
        exit(1);
    report(name, what, moth_chunk_prog(c, kept), time_runs(moth_chunk_prog(c, kept), ctx, 4));
    moth_chunk_free(c, &A);
    moth_state_free(s, &A);
}

/* ---- adds from several threads at once ------------------------------------ */

#define THREADS     4
#define T_RUNS      200000

static const char global_adds_src[] =
    "global gadds: u64\n"
    "net.on_packet(fn(p) { gadds += 1; gadds += 1; gadds += 1; gadds += 1 })\n";

static const char percpu_adds_src[] =
    "percpu padds: u64\n"
    "net.on_packet(fn(p) { padds += 1; padds += 1; padds += 1; padds += 1 })\n";

typedef struct t_job {
    const moth_prog *prog;
    int cpu;
    uint32_t lane;
    pthread_barrier_t *start;
    double ns;
} t_job;

static void *t_runs(void *arg)
{
    static struct packet pk = { 100, 6, 80, { 0, 0, 0, 0, 0, 0 } };
    t_job *j = arg;
    cpu_set_t set;
    moth_exec x;
    uint64_t r;
    double t0;
    int i;

    CPU_ZERO(&set);
    CPU_SET(j->cpu, &set);
    sched_setaffinity(0, sizeof(set), &set);
    pthread_barrier_wait(j->start);
    t0 = now_ns();
    for (i = 0; i < T_RUNS; i++) {
        memset(&x, 0, sizeof(x));
        x.prog = j->prog;
        x.ctx = &pk;
        x.lane = j->lane;
        if (moth_run(&x, &r) != 0)
            exit(1);
    }
    j->ns = (now_ns() - t0) / T_RUNS;
    return 0;
}

/* ns a run with one thread on each of cpus[n], the slowest thread's, the
   fastest of the rounds: on a lane each, or on lane 0 every one; and how
   many of the adds landed, out of how many. */
static void threads_case(const char *name, const char *what, const char *src, uint32_t flags,
                         int one_lane, const int *cpus, int n)
{
    moth_state *s;
    moth_chunk *c;
    moth_lang_error e;
    moth_result r;
    moth_name nm;
    pthread_t th[THREADS];
    pthread_barrier_t start;
    t_job jb[THREADS];
    double best = 0;
    int round, i;

    if (moth_state_new(&s, &(moth_state_config){ .provider = &net, .globals = 4, .percpu = 4,
                                                 .lanes = THREADS, .flags = flags }, &A) != 0 ||
        moth_compile(&c, s, 0, src, strlen(src), 0, &A, &e) != 0 || moth_chunk_run(c, 0, &r) != 0)
        exit(1);
    for (round = 0; round < ROUNDS; round++) {
        double worst = 0;

        pthread_barrier_init(&start, 0, (unsigned)n);
        for (i = 0; i < n; i++) {
            jb[i].prog = moth_chunk_prog(c, kept);
            jb[i].cpu = cpus[i];
            jb[i].lane = one_lane ? 0 : (uint32_t)i;
            jb[i].start = &start;
            if (pthread_create(&th[i], 0, t_runs, &jb[i]) != 0)
                exit(1);
        }
        for (i = 0; i < n; i++) {
            pthread_join(th[i], 0);
            worst = jb[i].ns > worst ? jb[i].ns : worst;
        }
        pthread_barrier_destroy(&start);
        if (round == 0 || worst < best)
            best = worst;
    }
    moth_state_name(s, 0, &nm);
    printf("%-10s %5u %6llu %9.1f %8.2f   %s, %d threads", name, moth_chunk_prog(c, kept)->n,
           (unsigned long long)moth_chunk_prog(c, kept)->cost, best,
           best / (double)moth_chunk_prog(c, kept)->cost, what, n);
    if (nm.value != 4ull * T_RUNS * ROUNDS * (uint64_t)n)
        printf(": %.0f%% of the adds kept", 100.0 * (double)nm.value / (4.0 * T_RUNS * ROUNDS * n));
    printf("\n");
    moth_chunk_free(c, &A);
    moth_state_free(s, &A);
}

static void threads_cases(void)
{
    cpu_set_t set;
    int cpus[THREADS], n = 0, i;

    if (sched_getaffinity(0, sizeof(set), &set) != 0)
        return;
    for (i = 0; i < CPU_SETSIZE && n < THREADS; i++)
        if (CPU_ISSET(i, &set))
            cpus[n++] = i;
    if (n < 2)
        return;
    threads_case("t-global", "4 adds to one global", global_adds_src, 0, 0, cpus, n);
    threads_case("t-percpu", "4 percpu adds, a lane each: atomics", percpu_adds_src, 0, 0, cpus, n);
    threads_case("t-owned", "the same, lanes owned: plain", percpu_adds_src, MOTH_LANES_OWNED, 0,
                 cpus, n);
    threads_case("t-onelane", "atomics, every thread on lane 0", percpu_adds_src, 0, 1, cpus, n);
    threads_case("t-race", "lanes owned, plain, every thread on lane 0", percpu_adds_src,
                 MOTH_LANES_OWNED, 1, cpus, n);
}

/* ---- finding the functions an event is for ------------------------------- */

/* The fastest round's ns to find, among n functions on one event each with
   `when p.port == 1000 + i && p.proto == TCP`, the ones a packet is for: by
   testing each with moth_when_pass, or through a moth_hook. */
static double time_find(const moth_hook *h, const moth_hook_entry *e, uint32_t n,
                        const struct packet *pk, uint32_t npk)
{
    double best = 0;
    uint64_t reps = 1024, i, acc = 0;
    void *out[4];
    uint32_t j;
    int round;

    for (;;) {
        double t0 = now_ns(), t;

        for (i = 0; i < reps; i++) {
            const struct packet *q = &pk[i % npk];

            if (h != 0) {
                acc += moth_hook_match(h, q, out, 4);
            } else {
                for (j = 0; j < n; j++)
                    acc += (uint64_t)moth_when_pass(e[j].t, e[j].nt, q);
            }
        }
        t = now_ns() - t0;
        if (t >= MIN_NS / 8)
            break;
        reps *= 2;
    }
    for (round = 0; round < ROUNDS; round++) {
        double t0 = now_ns(), t;

        for (i = 0; i < reps; i++) {
            const struct packet *q = &pk[i % npk];

            if (h != 0) {
                acc += moth_hook_match(h, q, out, 4);
            } else {
                for (j = 0; j < n; j++)
                    acc += (uint64_t)moth_when_pass(e[j].t, e[j].nt, q);
            }
        }
        t = (now_ns() - t0) / (double)reps;
        if (round == 0 || t < best)
            best = t;
    }
    sink = acc;
    return best;
}

static void hook_cases(void)
{
    static moth_test t[1000][2];
    static moth_hook_entry e[1000];
    static const uint32_t sizes[] = { 1, 10, 100, 1000 };
    struct packet pk[8];
    moth_hook *h;
    uint32_t i, k;

    for (i = 0; i < 1000; i++) {
        memset(t[i], 0, sizeof(t[i]));
        t[i][0].off = 16;               /* p.port == 1000 + i */
        t[i][0].type = MOTH_V_U64;
        t[i][0].cmp = MOTH_EQ;
        t[i][0].mask = ~0ULL;
        t[i][0].k = 1000 + i;
        t[i][1] = t[i][0];              /* p.proto == TCP */
        t[i][1].off = 8;
        t[i][1].k = 6;
        e[i].t = t[i];
        e[i].nt = 2;
        e[i].user = &e[i];
    }
    memset(pk, 0, sizeof(pk));
    for (i = 0; i < 8; i++) {
        pk[i].port = 1000 + i * 131 % 1000;
        pk[i].proto = i & 1 ? 17 : 6;
    }
    printf("\n%-10s %9s %9s   %s\n", "functions", "linear", "indexed",
           "ns to find the ones a packet is for, each when p.port == K && p.proto == TCP");
    for (k = 0; k < sizeof(sizes) / sizeof(sizes[0]); k++) {
        if (moth_hook_build(&h, e, sizes[k], &A) != 0)
            exit(1);
        printf("%-10u %9.1f %9.1f\n", sizes[k], time_find(0, e, sizes[k], pk, 8),
               time_find(h, e, sizes[k], pk, 8));
        moth_hook_free(h, &A);
    }
}

int main(void)
{
    printf("%-10s %5s %6s %9s %8s\n", "case", "insns", "cost", "ns/run", "ns/step");
    vm_cases();
    lang_case("hook", "README's callback: two atomics, a helper", hook_src, 0);
    lang_case("loop", "two unrolled loops, an array, a percpu add", loop_src, 0);
    lang_case("unroll", "60 copies of s += i", unroll_src, 0);
    lang_case("rolled", "s += i, 60 times of 300, the VM repeating it", rolled_src, 0);
    lang_case("adds", "4 percpu adds: 4 atomics", adds_src, 0);
    lang_case("owned", "the same, lanes owned: plain", adds_src, MOTH_LANES_OWNED);
    threads_cases();
    hook_cases();
    return 0;
}
