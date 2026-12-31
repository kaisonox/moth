/* SPDX-License-Identifier: GPL-2.0-only */
/* A Linux kernel module that embeds moth: the host of examples/user/net.c,
   with the kernel's allocator, its errno and its CPUs as the lanes. On load
   it compiles the chunk, runs its top level, and runs the callback the chunk
   handed it on a few packets, each on the CPU it is on with preemption off,
   so the state owns its lanes. It prints what it saw and stays loaded; it
   frees everything on unload.

   The library is built from its own sources, unchanged, by Kbuild: make
   linux-kernel, from the top of the tree, against KDIR. The kernel builds
   with -nostdinc, so platform/linux/include gives the two headers moth asks
   for, <stdint.h> and <stddef.h>, from the kernel's own. */
#include <linux/errno.h>
#include <linux/module.h>
#include <linux/preempt.h>
#include <linux/slab.h>
#include <linux/smp.h>

#include "moth.h"

/* ---- the host's world ---------------------------------------------------- */

struct packet {
    u16 len;
    u8 proto, ttl;
    __be16 port;
};

static void *k_alloc(void *ud, size_t n) { return kmalloc(n, GFP_KERNEL); }
static void k_free(void *ud, void *p) { kfree(p); }
static const moth_alloc alloc = { k_alloc, k_free, NULL };

static moth_state *state;
static moth_chunk *chunk;
static moth_fn *hook;

/* ---- the provider -------------------------------------------------------- */

static uint64_t net_on_packet(moth_exec *x, uint64_t prog, uint64_t cap,
                          uint64_t a3, uint64_t a4, uint64_t a5)
{
    if (hook || moth_fn_keep(&hook, x, prog, cap, &alloc) != 0)
        x->fault = MOTH_FAULT_HELPER;
    return 1;
}

static uint64_t net_quota(moth_exec *x, uint64_t port, uint64_t err,
                      uint64_t a3, uint64_t a4, uint64_t a5)
{
    if (port >= 1024) {
        moth_fail(err, EPERM);
        return 0;
    }
    return 1500;
}

static const moth_field net_packet_fields[] = {
    { "len",   0, 0, MOTH_W_U16 },
    { "proto", 2, 0, MOTH_W_U8 },
    { "port",  4, 0, MOTH_W_U16 | MOTH_BE },
};
static const moth_ctx_type net_packet = { net_packet_fields, 3, sizeof(struct packet) };

static const moth_hostfn net_fns[] = {
    { .name = "net.on_packet", .fn = net_on_packet, .cost = 10, .params = { MOTH_P_FN },
      .result = MOTH_V_HANDLE, .flags = MOTH_AT_TOP, .ctx = &net_packet },
    { .name = "net.quota", .fn = net_quota, .cost = 4, .params = { MOTH_V_U64 },
      .result = MOTH_V_U64, .flags = MOTH_AT_FN | MOTH_FAILS },
};
static const moth_const net_consts[] = { { "TCP", 6 } };
static const moth_provider net_provider = { net_fns, 2, net_consts, 1 };

static const char filter[] =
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

/* ---- load and unload ----------------------------------------------------- */

static uint64_t global(const char *name)
{
    moth_name nm;
    return moth_state_find(state, 0, name, strlen(name), &nm) >= 0 ? nm.value : 0;
}

static int __init moth_net_init(void)
{
    static const struct packet in[] = {
        { 1400, 6, 64, cpu_to_be16(80) },
        { 9000, 6, 64, cpu_to_be16(443) },
        {   64, 17, 64, cpu_to_be16(53) },
        { 1400, 6, 64, cpu_to_be16(8080) },
    };
    /* The compiler's recursion stays inside 8 KiB of a kernel stack. */
    static const moth_lang_limits lim = { .stack = 8192 };
    moth_state_config cfg = {
        .provider = &net_provider, .globals = 16, .percpu = 16,
        .lanes = nr_cpu_ids, .flags = MOTH_LANES_OWNED,
    };
    moth_lang_error err;
    moth_result r;
    unsigned int i;

    if (moth_state_new(&state, &cfg, &alloc) != 0)
        return -ENOMEM;
    if (moth_compile(&chunk, state, 0, filter, sizeof(filter) - 1, &lim, &alloc, &err) != 0) {
        pr_err("moth_net: %u:%u: %s\n", err.line, err.col, err.what);
        moth_state_free(state, &alloc);
        return -EINVAL;
    }
    if (moth_chunk_run(chunk, NULL, &r) != 0 || !hook) {
        pr_err("moth_net: the top level ended with fault %d\n", r.fault);
        goto fail;
    }

    for (i = 0; i < ARRAY_SIZE(in); i++) {
        moth_input run = { .ctx = &in[i] };
        int rc;

        preempt_disable();                      /* this CPU's lane is this run's alone */
        run.lane = smp_processor_id();
        rc = moth_fn_run(hook, &run, &r);
        preempt_enable();
        if (rc != 0) {
            pr_err("moth_net: packet %u: fault %d at %u:%u\n", i, r.fault, r.line, r.col);
            goto fail;
        }
        pr_info("moth_net: packet %u: len %u -> %s, %llu steps\n", i, in[i].len,
                r.answer == 1 ? "drop" : "pass", r.steps);
    }
    pr_info("moth_net: seen %llu, dropped %llu\n", global("seen"), global("dropped"));
    return 0;

fail:
    if (hook)
        moth_fn_free(hook, &alloc);
    moth_chunk_free(chunk, &alloc);
    moth_state_free(state, &alloc);
    return -EINVAL;
}

static void __exit moth_net_exit(void)
{
    moth_fn_free(hook, &alloc);
    moth_chunk_free(chunk, &alloc);
    moth_state_free(state, &alloc);
}

module_init(moth_net_init);
module_exit(moth_net_exit);
MODULE_DESCRIPTION("moth embedded in a module: a packet filter compiled from text");
MODULE_LICENSE("GPL");
