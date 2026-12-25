/* SPDX-License-Identifier: GPL-2.0-only */
/* A host in userspace: the one README.md's "Binding your library" shows,
   whole. It declares net.on_packet, net.quota, TCP and the record a packet
   is, compiles README's chunk against them, runs its top level once, and
   runs the callback that chunk handed it on a few packets, on four lanes. A
   second chunk then reads what the first left behind.

   make examples builds it with the library's sources and runs it; it exits
   0 when every answer is the one written here. */
#include "moth.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- the host's world ---------------------------------------------------- */

/* The host's own record: moth reads it where it lies, and copies nothing. */
struct packet {
    uint16_t len;
    uint8_t proto, ttl;
    uint16_t port;              /* network order */
};

static void *heap_alloc(void *ud, size_t n) { (void)ud; return malloc(n); }
static void heap_free(void *ud, void *p) { (void)ud; free(p); }
static const moth_alloc alloc = { heap_alloc, heap_free, 0 };

/* The callback the chunk handed net.on_packet: one, in this host. */
static moth_fn *hook;

/* ---- the provider -------------------------------------------------------- */

/* net.on_packet(fn(p) { … }): keeps the function, copying what it captured,
   to run on each packet. */
static uint64_t on_packet(moth_exec *x, uint64_t prog, uint64_t cap,
                          uint64_t a3, uint64_t a4, uint64_t a5)
{
    (void)a3; (void)a4; (void)a5;
    if (hook != 0 || moth_fn_keep(&hook, x, prog, cap, &alloc) != 0)
        x->fault = MOTH_FAULT_HELPER;           /* one hook, or no memory */
    return 1;                                   /* the handle the chunk keeps */
}

/* net.quota(port): bytes a packet to `port` may carry. It has no answer for
   a port past 1023, and the call's `else` runs. */
static uint64_t quota(moth_exec *x, uint64_t port, uint64_t err,
                      uint64_t a3, uint64_t a4, uint64_t a5)
{
    (void)x; (void)a3; (void)a4; (void)a5;
    if (port >= 1024) {
        moth_fail(err, EPERM);
        return 0;
    }
    return 1500;
}

static const moth_field packet_fields[] = {
    /* name, offset, count, type */
    { "len",   0, 0, MOTH_W_U16 },
    { "proto", 2, 0, MOTH_W_U8 },
    { "port",  4, 0, MOTH_W_U16 | MOTH_BE },
};
static const moth_ctx_type packet = { packet_fields, 3, sizeof(struct packet) };

static const moth_hostfn fns[] = {
    { .name = "net.on_packet", .fn = on_packet, .cost = 10, .params = { MOTH_P_FN },
      .result = MOTH_V_HANDLE, .flags = MOTH_AT_TOP, .ctx = &packet },
    { .name = "net.quota", .fn = quota, .cost = 4, .params = { MOTH_V_U64 },
      .result = MOTH_V_U64, .flags = MOTH_AT_FN | MOTH_FAILS },
};
static const moth_const consts[] = { { "TCP", 6 } };
static const moth_provider net = { fns, 2, consts, 1 };

/* ---- the chunks ---------------------------------------------------------- */

static const char filter[] =
    "global seen: u64\n"
    "percpu bytes: u64\n"
    "global dropped: u64\n"
    "\n"
    "fn jumbo(n: u64) -> bool { return n > 1500 }\n"
    "\n"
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

static const char report[] = "return bytes\n";

/* ---- running them -------------------------------------------------------- */

static uint16_t be16(uint16_t v) { return (uint16_t)((v >> 8) | (v << 8)); }

static moth_chunk *compile(moth_state *s, const char *src, size_t len)
{
    moth_chunk *c;
    moth_lang_error err;

    if (moth_compile(&c, s, 0, src, len, 0, &alloc, &err) != 0) {
        fprintf(stderr, "%u:%u: %s\n", err.line, err.col, err.what);    /* and nothing has run */
        return 0;
    }
    return c;
}

static uint64_t global(const moth_state *s, const char *name)
{
    moth_name nm;
    return moth_state_find(s, 0, name, (uint32_t)strlen(name), &nm) >= 0 ? nm.value : 0;
}

int main(void)
{
    static const struct { uint16_t len, port; uint8_t proto; int drop; } in[] = {
        { 1400,   80,  6, 0 },      /* TCP, within the quota */
        { 9000,  443,  6, 1 },      /* TCP, jumbo: dropped */
        {   64,   53, 17, 0 },      /* UDP: not looked at */
        { 1400, 8080,  6, 0 },      /* TCP, a port with no quota: the else */
        { 1600,   22,  6, 1 },      /* TCP, past the quota: dropped */
    };
    moth_state_config cfg = { .provider = &net, .globals = 64, .percpu = 64, .lanes = 4 };
    moth_state *s;
    moth_chunk *c, *r;
    moth_result res;
    uint64_t sum = 0;
    unsigned i, bad = 0;

    if (moth_state_new(&s, &cfg, &alloc) != 0 || (c = compile(s, filter, sizeof(filter) - 1)) == 0)
        return 1;
    if (moth_chunk_run(c, 0, &res) != 0 || hook == 0) {
        fprintf(stderr, "top level: fault %d\n", (int)res.fault);
        return 1;
    }

    /* Known before it runs: a host with less to spare refuses it here. */
    printf("the callback: at most %llu steps\n", (unsigned long long)moth_fn_cost(hook));
    bad += moth_fn_cost(hook) != 33;            /* as README says */

    for (i = 0; i < sizeof(in) / sizeof(in[0]); i++) {
        struct packet p = { in[i].len, in[i].proto, 64, be16(in[i].port) };
        moth_input run = { &p, i % cfg.lanes, 0 };     /* the lane: a CPU, in a kernel */

        if (moth_fn_run(hook, &run, &res) != 0) {
            fprintf(stderr, "packet %u: fault %d at %u:%u\n", i, (int)res.fault, res.line, res.col);
            return 1;
        }
        printf("packet %u: len %u port %u -> %s, %llu steps\n", i, in[i].len, in[i].port,
               res.answer == 1 ? "drop" : "pass", (unsigned long long)res.steps);
        bad += (res.answer == 1) != in[i].drop || res.steps > moth_fn_cost(hook);
        sum += in[i].len;
    }

    /* A later chunk in the same space reads what this one left: bytes, summed over every lane. */
    if ((r = compile(s, report, sizeof(report) - 1)) == 0 || moth_chunk_run(r, 0, &res) != 0)
        return 1;
    printf("seen %llu, dropped %llu, bytes %llu\n", (unsigned long long)global(s, "seen"),
           (unsigned long long)global(s, "dropped"), (unsigned long long)res.answer);
    bad += global(s, "seen") != 5 || global(s, "dropped") != 2 || res.answer != sum;

    moth_chunk_free(r, &alloc);
    moth_fn_free(hook, &alloc);
    moth_chunk_free(c, &alloc);
    moth_state_free(s, &alloc);
    return bad != 0;
}
