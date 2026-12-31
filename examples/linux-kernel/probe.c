/* SPDX-License-Identifier: GPL-2.0-only */
/* A Linux kernel module whose probes are a chunk: how long each syscall
   takes, and how long a task that may run waits for a CPU. The chunk is
   text, written to /proc/moth_probe while the kernel runs, and says what is
   counted; reading the file gives what it counted.

       percpu hist: u64[64]
       sys.on_exit(fn(e) when e.nr == SYS_READ { hist[log2(e.ns)] += 1 })

   A chunk written replaces the functions of the one before it, and a name
   both declare keeps its value. An empty line leaves no function.

   A function runs where the kernel calls its tracepoint: in a syscall, which
   may be preempted, and under a run queue's lock with interrupts off, which
   may land on the first. So two runs can hold one CPU's lane at once, and the
   state does not own its lanes: each percpu add is an atomic. */
#include <linux/atomic.h>
#include <linux/errno.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/proc_fs.h>
#include <linux/sched.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/smp.h>
#include <linux/timekeeping.h>
#include <linux/tracepoint.h>
#include <linux/uaccess.h>
#include <linux/vmalloc.h>
#include <asm/syscall.h>
#include <asm/unistd.h>
#include <trace/events/sched.h>
#include <trace/events/syscalls.h>

#include "moth.h"

#define PROBE_FNS   16          /* the functions one chunk may hand each event */
#define PROBE_TEXT  8192        /* and the bytes of its text */
#define PROBE_TASKS 16384       /* the tasks timed at once, a power of two */
#define PROBE_COST  1000        /* the steps a function may take: one runs under a run queue's lock */

static void *k_alloc(void *ud, size_t n) { return kvmalloc(n, GFP_KERNEL); }
static void k_free(void *ud, void *p) { kvfree(p); }
static const moth_alloc alloc = { k_alloc, k_free, NULL };

/* ---- what a function reads ----------------------------------------------- */

struct ev {
    u64 ns;                     /* how long the syscall took, or the task waited */
    s64 ret;                    /* what the syscall answered; 0 for a wait */
    u32 nr;                     /* the syscall; 0 for a wait */
    u32 pid, tgid;              /* a thread and its process, as the first pid namespace has them */
    char comm[TASK_COMM_LEN];
};

static const moth_field sys_fields[] = {
    { "ns",   offsetof(struct ev, ns),   0, MOTH_W_U64 },
    { "ret",  offsetof(struct ev, ret),  0, MOTH_W_S64 },
    { "nr",   offsetof(struct ev, nr),   0, MOTH_W_U32 },
    { "pid",  offsetof(struct ev, pid),  0, MOTH_W_U32 },
    { "tgid", offsetof(struct ev, tgid), 0, MOTH_W_U32 },
    { "comm", offsetof(struct ev, comm), TASK_COMM_LEN, MOTH_W_U8 },
};
static const moth_field run_fields[] = {
    { "ns",   offsetof(struct ev, ns),   0, MOTH_W_U64 },
    { "pid",  offsetof(struct ev, pid),  0, MOTH_W_U32 },
    { "tgid", offsetof(struct ev, tgid), 0, MOTH_W_U32 },
    { "comm", offsetof(struct ev, comm), TASK_COMM_LEN, MOTH_W_U8 },
};
static const moth_ctx_type sys_ctx = { sys_fields, ARRAY_SIZE(sys_fields), sizeof(struct ev) };
static const moth_ctx_type run_ctx = { run_fields, ARRAY_SIZE(run_fields), sizeof(struct ev) };

/* ---- the chunk that is live ---------------------------------------------- */

enum { ON_EXIT, ON_RUN, NEVENTS };

/* A chunk and the functions it handed over, by the event each is for. */
struct unit {
    moth_chunk *chunk;
    u32 n[NEVENTS];
    moth_fn *fn[NEVENTS][PROBE_FNS];
};

static DEFINE_MUTEX(lock);      /* a write, a read of the names, load and unload */
static moth_state *state;
static struct unit *live;       /* a probe loads it once; a write swaps it and waits */

static atomic64_t runs, faults, lost;

/* Once no probe can be inside it. */
static void unit_free(struct unit *u)
{
    u32 e, i;

    if (!u)
        return;
    for (e = 0; e < NEVENTS; e++)
        for (i = 0; i < u->n[e]; i++)
            moth_fn_free(u->fn[e][i], &alloc);
    if (u->chunk)
        moth_chunk_free(u->chunk, &alloc);
    kvfree(u);
}

/* ---- the provider -------------------------------------------------------- */

static uint64_t keep(moth_exec *x, u32 e, uint64_t prog, uint64_t cap)
{
    struct unit *u = x->user;
    moth_fn *f;

    if (u->n[e] == PROBE_FNS || moth_fn_keep(&f, x, prog, cap, &alloc) != 0) {
        x->fault = MOTH_FAULT_HELPER;
        return 0;
    }
    if (moth_fn_cost(f) > PROBE_COST) {
        pr_err("moth_probe: a function may take %llu steps, past %u\n", moth_fn_cost(f), PROBE_COST);
        moth_fn_free(f, &alloc);
        x->fault = MOTH_FAULT_HELPER;
        return 0;
    }
    u->fn[e][u->n[e]] = f;
    return ++u->n[e];
}

static uint64_t sys_on_exit(moth_exec *x, uint64_t prog, uint64_t cap,
                            uint64_t a3, uint64_t a4, uint64_t a5)
{
    return keep(x, ON_EXIT, prog, cap);
}

static uint64_t sched_on_run(moth_exec *x, uint64_t prog, uint64_t cap,
                             uint64_t a3, uint64_t a4, uint64_t a5)
{
    return keep(x, ON_RUN, prog, cap);
}

static const moth_hostfn probe_fns[] = {
    { .name = "sys.on_exit", .fn = sys_on_exit, .cost = 10, .params = { MOTH_P_FN },
      .result = MOTH_V_HANDLE, .flags = MOTH_AT_TOP, .ctx = &sys_ctx },
    { .name = "sched.on_run", .fn = sched_on_run, .cost = 10, .params = { MOTH_P_FN },
      .result = MOTH_V_HANDLE, .flags = MOTH_AT_TOP, .ctx = &run_ctx },
};
static const moth_const probe_consts[] = {
    { "SYS_READ", __NR_read }, { "SYS_WRITE", __NR_write }, { "SYS_OPENAT", __NR_openat },
    { "SYS_FUTEX", __NR_futex }, { "SYS_CLOCK_NANOSLEEP", __NR_clock_nanosleep },
};
static const moth_provider provider = {
    probe_fns, ARRAY_SIZE(probe_fns), probe_consts, ARRAY_SIZE(probe_consts)
};

/* ---- when a task began --------------------------------------------------- */

/* A slot for each task by its pid's low bits. Whoever begins a time takes
   the slot, writes it and names the pid, so a pid found there has its own
   time beside it. Two tasks on one slot, or a time that began before the
   module did, is one lost and counted, never one wrong. */
#define SLOT_BUSY   U32_MAX
struct slot {
    u64 at;
    u32 pid;                    /* 0 for none */
};
static struct slot *in_sys, *in_wait;

static void begin(struct slot *t, u32 pid)
{
    struct slot *s = &t[pid & (PROBE_TASKS - 1)];
    u32 was = READ_ONCE(s->pid);

    if (was == SLOT_BUSY || cmpxchg(&s->pid, was, SLOT_BUSY) != was) {
        atomic64_inc(&lost);
        return;
    }
    if (was != 0 && was != pid)
        atomic64_inc(&lost);
    WRITE_ONCE(s->at, ktime_get_mono_fast_ns());
    smp_store_release(&s->pid, pid);
}

static bool end(struct slot *t, u32 pid, u64 *ns)
{
    struct slot *s = &t[pid & (PROBE_TASKS - 1)];
    u64 at, now;

    if (smp_load_acquire(&s->pid) != pid)
        return false;
    at = READ_ONCE(s->at);
    if (cmpxchg(&s->pid, pid, 0) != pid)
        return false;
    now = ktime_get_mono_fast_ns();
    *ns = now > at ? now - at : 0;
    return true;
}

/* ---- the probes ---------------------------------------------------------- */

static void fire(u32 e, const struct ev *ev)
{
    const struct unit *u = smp_load_acquire(&live);
    moth_input in = { .ctx = ev, .lane = raw_smp_processor_id() };
    u32 i;

    for (i = 0; u && i < u->n[e]; i++) {
        moth_result r;
        u32 n;
        const moth_test *t = moth_fn_when(u->fn[e][i], &n);

        if (!moth_when_pass(t, n, ev))
            continue;
        atomic64_inc(&runs);
        if (moth_fn_run(u->fn[e][i], &in, &r) != 0)
            atomic64_inc(&faults);
    }
}

static void who(struct ev *ev, struct task_struct *p)
{
    ev->pid = p->pid;
    ev->tgid = p->tgid;
    memcpy(ev->comm, p->comm, sizeof(ev->comm));
}

static void on_sys_enter(void *data, struct pt_regs *regs, long id)
{
    begin(in_sys, current->pid);
}

static void on_sys_exit(void *data, struct pt_regs *regs, long ret)
{
    struct ev ev = { .ret = ret, .nr = syscall_get_nr(current, regs) };

    if (!end(in_sys, current->pid, &ev.ns))
        return;
    who(&ev, current);
    fire(ON_EXIT, &ev);
}

static void on_wakeup(void *data, struct task_struct *p)
{
    begin(in_wait, p->pid);
}

static void on_switch(void *data, bool preempt, struct task_struct *prev,
                      struct task_struct *next, unsigned int prev_state)
{
    struct ev ev = { 0 };

    if (prev->pid != 0 && (preempt || prev_state == TASK_RUNNING))
        begin(in_wait, prev->pid);              /* it may still run, and waits again */
    if (next->pid == 0 || !end(in_wait, next->pid, &ev.ns))
        return;
    who(&ev, next);
    fire(ON_RUN, &ev);
}

/* A tracepoint is not a symbol a module may name, so each is found by its
   own name, and takes any function: what the kernel hands each probe is
   checked here instead, as this compiles. */
static inline void probes_check(void)
{
    check_trace_callback_type_sys_enter(on_sys_enter);
    check_trace_callback_type_sys_exit(on_sys_exit);
    check_trace_callback_type_sched_wakeup(on_wakeup);
    check_trace_callback_type_sched_wakeup_new(on_wakeup);
    check_trace_callback_type_sched_switch(on_switch);
}

static struct {
    const char *name;
    void *probe;
    struct tracepoint *tp;
    bool on;
} probes[] = {
    { "sys_enter", on_sys_enter },
    { "sys_exit", on_sys_exit },
    { "sched_wakeup", on_wakeup },
    { "sched_wakeup_new", on_wakeup },
    { "sched_switch", on_switch },
};

static void probe_find(struct tracepoint *tp, void *priv)
{
    u32 i;

    for (i = 0; i < ARRAY_SIZE(probes); i++)
        if (strcmp(tp->name, probes[i].name) == 0)
            probes[i].tp = tp;
}

static void probes_off(void)
{
    u32 i;

    for (i = 0; i < ARRAY_SIZE(probes); i++)
        if (probes[i].on)
            tracepoint_probe_unregister(probes[i].tp, probes[i].probe, NULL);
    tracepoint_synchronize_unregister();
}

/* ---- /proc/moth_probe ---------------------------------------------------- */

static ssize_t probe_write(struct file *f, const char __user *buf, size_t len, loff_t *pos)
{
    /* The compiler's recursion stays inside 8 KiB of a kernel stack. */
    static const moth_lang_limits lim = { .stack = 8192 };
    struct unit *u, *old;
    moth_lang_error err;
    moth_result r;
    char *text;
    int rc = -EINVAL;

    if (*pos != 0 || len > PROBE_TEXT)
        return -EFBIG;                          /* a chunk is one write */
    text = memdup_user(buf, len);
    if (IS_ERR(text))
        return PTR_ERR(text);
    u = kvzalloc(sizeof(*u), GFP_KERNEL);
    if (!u) {
        kfree(text);
        return -ENOMEM;
    }

    mutex_lock(&lock);
    if (moth_compile(&u->chunk, state, 0, text, len, &lim, &alloc, &err) != 0) {
        u->chunk = NULL;
        pr_err("moth_probe: %u:%u: %s%s%.*s\n", err.line, err.col, err.what,
               err.name ? ": " : "", err.name ? (int)err.namelen : 0, err.name ? err.name : "");
    } else if (moth_chunk_run(u->chunk, u, &r) != 0) {
        pr_err("moth_probe: the top level ended with fault %d at %u:%u\n", r.fault, r.line, r.col);
    } else {
        old = live;
        smp_store_release(&live, u);
        u = old;
        tracepoint_synchronize_unregister();    /* no probe is inside the old one now */
        *pos += len;
        rc = 0;
    }
    unit_free(u);
    mutex_unlock(&lock);
    kfree(text);
    return rc ? rc : len;
}

static int probe_show(struct seq_file *m, void *v)
{
    moth_name nm;
    u32 i, e;

    mutex_lock(&lock);
    for (i = 0; moth_state_name(state, i, &nm) == 0; i++) {
        if (nm.count == 0) {
            seq_printf(m, "%.*s %llu\n", (int)nm.len, nm.name, nm.value);
            continue;
        }
        for (e = 0; e < nm.count; e++) {
            uint64_t val;

            if (moth_state_elem(state, i, e, &val) == 0 && val != 0)
                seq_printf(m, "%.*s[%u] %llu\n", (int)nm.len, nm.name, e, val);
        }
    }
    mutex_unlock(&lock);
    seq_printf(m, "# runs %lld faults %lld lost %lld\n", atomic64_read(&runs),
               atomic64_read(&faults), atomic64_read(&lost));
    return 0;
}

static int probe_open(struct inode *inode, struct file *f)
{
    return single_open(f, probe_show, NULL);
}

static const struct proc_ops probe_ops = {
    .proc_open = probe_open,
    .proc_read = seq_read,
    .proc_lseek = seq_lseek,
    .proc_release = single_release,
    .proc_write = probe_write,
};

/* ---- load and unload ----------------------------------------------------- */

static int __init moth_probe_init(void)
{
    moth_state_config cfg = {
        .provider = &provider, .globals = 1024, .percpu = 4096, .lanes = nr_cpu_ids,
    };
    int rc = -ENOMEM;
    u32 i;

    in_sys = vzalloc(array_size(PROBE_TASKS, sizeof(*in_sys)));
    in_wait = vzalloc(array_size(PROBE_TASKS, sizeof(*in_wait)));
    if (!in_sys || !in_wait || moth_state_new(&state, &cfg, &alloc) != 0)
        goto no_state;
    for_each_kernel_tracepoint(probe_find, NULL);
    for (i = 0; i < ARRAY_SIZE(probes); i++) {
        rc = probes[i].tp ? tracepoint_probe_register(probes[i].tp, probes[i].probe, NULL) : -ENOENT;
        if (rc) {
            pr_err("moth_probe: no tracepoint %s: %d\n", probes[i].name, rc);
            goto no_probes;
        }
        probes[i].on = true;
    }
    rc = -ENOMEM;
    if (!proc_create("moth_probe", 0600, NULL, &probe_ops))
        goto no_probes;
    return 0;

no_probes:
    probes_off();
    moth_state_free(state, &alloc);
no_state:
    vfree(in_sys);
    vfree(in_wait);
    return rc;
}

static void __exit moth_probe_exit(void)
{
    remove_proc_entry("moth_probe", NULL);
    probes_off();
    unit_free(live);
    moth_state_free(state, &alloc);
    vfree(in_sys);
    vfree(in_wait);
}

module_init(moth_probe_init);
module_exit(moth_probe_exit);
MODULE_DESCRIPTION("moth embedded in a module: latency probes compiled from text");
MODULE_LICENSE("GPL");
