<p align="center">
  <img src="docs/moth.svg" width="112" height="112" alt="">
</p>

<h1 align="center">moth</h1>

<p align="center"><b>Scripts for the hot path.</b></p>

moth is a small scripting language that a host embeds to run callbacks
where scripts normally cannot run: in a kernel, under an interrupt, on a
packet path, or in a thread that has a deadline. The host takes a chunk of
text and compiles each callback in it into a program of its own. That
program's worst-case cost is known before it runs. It allocates nothing,
takes no lock and cannot hang.

```rust
global seen: u64                          // one copy, shared: each write is one atomic
percpu bytes: u64                         // one copy per lane, on a line no other lane writes
global dropped: u64

fn jumbo(n: u64) -> bool { return n > 1500 }

global hook = net.on_packet(fn(p) {       // compiled to a program of its own
    seen += 1
    bytes += p.len
    if p.proto != TCP { return 0 }
    let quota = net.quota(p.port) else return 0   // it may fail, so `else` is required
    if jumbo(p.len) || p.len > quota {
        dropped += 1
        return 1                          // the host's meaning: 1 is drop
    }
    return 0
})
```

The language owns none of `net.on_packet`, `net.quota`, `p.len` or `TCP`.
They are this host's: [binding](#binding-your-library) shows the C that
declares them. The callback compiles to one program whose cost the host
reads before running it: 33 steps, `net.quota` counted at the cost the host
declared. A later chunk reads what this one left behind:

```rust
return bytes                              // summed over every lane
```

Running the first chunk again replaces the callback and keeps `seen`,
`dropped` and `bytes` counting where they were.

## What a run is promised

| | What the host can rely on | Because |
|---|---|---|
| **Bounded** | the steps of the longest path are known at load, and a program past the host's limit is refused; `x->steps` says what a run took | no jump goes backward: every loop has a `max N`, and is unrolled or repeated by the VM up to N times |
| **Wait-free** | a run finishes in those steps, whatever other threads do | no lock and no retry: a shared write is one atomic, and `cas` answers whether it won. A host function is as wait-free as the host wrote it |
| **No heap** | a run allocates nothing; the library needs only `memset` and `memcpy` | a run touches its 512-byte stack, its read-only context and block, and the state; any other address is a fault |
| **Race-free by declaration** | a callback that writes no `global` writes no memory another thread writes | `let` is the run's own, in a register or on its stack, `percpu` one copy per lane, `global` shared and written only by an atomic. Reading a `global` and setting it with `=` in one callback is refused |
| **Checked before anything runs** | a call in the wrong place, a fallible call with no `else`, or a field the context lacks is a compile error at its line and column | the host declares every name the language may reach, its types and where it may be called |

A *lane* is which copy of a percpu value a run uses, `moth_input.lane`: a
CPU, a worker thread, or a hash of a thread. Each copy has a cache line of
its own and a percpu add is one atomic, so a run that is preempted, moved
or nested loses nothing. A host that holds each lane alone for a run, a CPU
with preemption off, may make its state with `MOTH_LANES_OWNED` for plain
adds (`LANGUAGE.md` §7).

## What it is for, and what it is not

moth is for code that runs on someone else's schedule and must not cost
more than it was given:

- packet and connection rules, in a kernel or a userspace data path
- probes and counters in a kernel, an RTOS or a runtime that is not Linux
- policy, admission and rate limits that change without a restart
- hooks in a storage engine, a scheduler or a game loop with a frame budget

It is not a general-purpose scripting language:

- **No floating point.** Integers only: a kernel does not want its FPU touched, and moth builds with `-mgeneral-regs-only`.
- **No strings to speak of.** A `u8[N]` buffer is filled from a literal or by a host function, and compared with a literal or a prefix of one.
- **No heap and no unbounded loop.** Nothing grows, and nothing iterates until done.

## Next to what exists

| | Lua | WebAssembly | eBPF in Linux | moth |
|---|---|---|---|---|
| memory at run time | a garbage-collected heap | linear memory, which may grow | maps, mostly made before it runs | none allocated |
| worst-case cost before running | no | no; some runtimes meter fuel as it runs | the verifier proves termination | the longest path, computed at load |
| where it embeds | a process | a process, with a runtime | the Linux kernel | anywhere C99 compiles freestanding |
| sharing between threads | one state per thread, or the host's lock | shared memory and atomics | maps, per-CPU maps, atomics, `bpf_spin_lock` | `let`, `percpu`, `global`, checked by the compiler |
| what a script may call | any function the host registers | imports | the kernel's helpers | the host's functions, with their types, cost, failure and where each may run |

moth is closest in spirit to DTrace's D: a small language with bounded
clauses and per-CPU aggregation, but not tied to tracing or to one kernel.

## Binding your library

The language has no standard library: the host's functions are it. A name
may hold dots, `net.on_packet`, which are part of the name: nothing is
named `net`. A *provider* declares each function with its parameter and
result types, its cost, whether it can fail, and whether it may be called
at top level, in a callback, or both. It also declares the context record a
callback reads, and any constants:

```c
struct packet {             /* the host's own: moth reads it where it lies */
    uint16_t len;
    uint8_t proto, ttl;
    uint16_t port;          /* network order */
};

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
```

A host function is a C function of up to five 64-bit arguments, as a BPF
helper is. One that can fail reports its error through the register after
its parameters, and the call's `else` runs:

```c
static uint64_t quota(moth_exec *x, uint64_t port, uint64_t err,
                      uint64_t a3, uint64_t a4, uint64_t a5)
{
    if (port >= 1024) {
        moth_fail(err, EPERM);
        return 0;
    }
    return 1500;
}
```

One that takes a function, as `net.on_packet` does, keeps it with
`moth_fn_keep(&hook, x, prog, cap, &alloc)`, which copies the values it
captured. The host then compiles a chunk, runs its top level once, and runs
the callback when it chooses:

```c
moth_state_config cfg = { .provider = &net, .globals = 64, .percpu = 64, .lanes = ncpu };

moth_state_new(&s, &cfg, &alloc);
if (moth_compile(&c, s, 0, src, len, 0, &alloc, &err) != 0)
    printf("%u:%u: %s\n", err.line, err.col, err.what);  /* and nothing has run */
moth_chunk_run(c, host, &r);                            /* the top level, once */
uint64_t most = moth_fn_cost(hook);                     /* 33: no run takes more steps */

/* on each packet, on lane `cpu` */
moth_input in = { pkt, cpu, 0 };
if (moth_fn_run(hook, &in, &r) == 0 && r.answer == 1)   /* the host's meaning: 1 is drop */
    drop(pkt);
else if (r.lang != MOTH_LANG_NONE)                      /* a / 0, or a[i] past its end */
    count_fault(r.line, r.col);
```

A callback may say which runs it is for:

```rust
net.on_packet(fn(p) when p.proto == TCP && (p.port == 80 || p.port == 443) { … })
```

The program tests its `when` first and answers 0 when it fails. The host can
read the same test as data, and skip the run without starting it or find,
among many callbacks on one event, the few a run is for.

A callback can also be compiled in one address space, a kernel, and run in
another, a process, which links about a third of the library and no
compiler: `moth_fn_pack` makes it bytes, `moth_fn_unpack` checks and loads
them, and two states over one memory count in the same globals.

[`docs/LANGUAGE.md`](docs/LANGUAGE.md) §10 has the whole of the provider,
`when` and packing. [`include/moth.h`](include/moth.h) is the whole API. It
includes [`include/moth_vm.h`](include/moth_vm.h), the VM, which a host that
loads BPF programs of its own includes alone.

Two hosts are here whole, the one above in userspace,
[`examples/user/net.c`](examples/user/net.c), and in a Linux module,
[`examples/linux-kernel`](examples/linux-kernel). Beside the second,
[`probe.c`](examples/linux-kernel/probe.c) times syscalls and waits for a
CPU, and counts them as a chunk written to `/proc/moth_probe` says.

## Embedding

| The embedder | |
|---|---|
| allocates | through `moth_alloc`, at map creation and at load. A run allocates nothing |
| supplies | `memset` and `memcpy` |
| holds a lane | for one run at a time only where its state is made with `MOTH_LANES_OWNED`, or a BPF program of its own writes a per-lane map with plain stores; an atomic add loses nothing either way. A run keeps the lane it was started on, whatever CPU it is moved to |
| keeps the env | alive for as long as any program loaded against it |
| shares the state | or not: its values lie in the allocator's memory, or in the host's `tables`, which another address space's state may lie over too |
| keeps the state | made by `moth_state_new` and outliving every chunk compiled against it. Compiling, `moth_state_forget` and reading names are the host's to serialize; `moth_chunk_free` may run in any thread, even during a compile, once no run is inside the chunk |
| bounds a helper | its `cost` is what the load counts it as; nothing measures it |
| bounds the compiler | `moth_lang_limits`: the bytes of its tree, its stack, the instructions in one program (4096, up to 32768), the steps of the longest run (2²⁰ by default), and each nesting |

## Under the hood

A chunk compiles to a subset of the BPF instruction set of
[RFC 9669](https://www.rfc-editor.org/rfc/rfc9669), run by an interpreter
in this repository. Every check a run relies on is made when a program is
loaded; a run then checks only where a load or a store lands, for the ones
the load could not prove. [`docs/DESIGN.md`](docs/DESIGN.md) is the VM:
what a load proves, what a run costs, and the invariants the tests and the
fuzzers hold it to. [`docs/LANGUAGE.md`](docs/LANGUAGE.md) is the language;
its §14 lists what it specifies and the compiler does not build yet.

## Build

clang and the LLVM tools (`ld.lld`, `llvm-nm`, libFuzzer):

```sh
make test          # host tests, ASan and UBSan
make examples      # README's host, which checks its answers
make fuzz-lang     # libFuzzer on text, FUZZ_SECONDS=60
make linux-kernel  # two Linux kernel modules, by Kbuild against KDIR
make win           # moth.lib and a DLL with no C runtime, by clang-cl
```

The top of the [`Makefile`](Makefile) lists the rest.
[`platform/`](platform) is how to build moth into a program or a kernel of
yours, on Linux, on Windows and elsewhere.

Freestanding C99. GPL-2.0-only.

## Security

A way for text or a program to break what a run is promised is a
vulnerability: [`SECURITY.md`](SECURITY.md) says what counts and how to
report it privately.
