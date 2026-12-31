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
helper is. A type is named for where it stands: `MOTH_V_` a value,
`MOTH_P_` a parameter's kind, `MOTH_W_` a field's width. One that can fail,
`MOTH_FAILS`, takes at most four, and reports its error through the
register after them:

```c
static uint64_t quota(moth_exec *x, uint64_t port, uint64_t err,
                      uint64_t a3, uint64_t a4, uint64_t a5)
{
    if (port >= 1024) {
        moth_fail(err, EPERM);                  /* the call's else runs, with err */
        return 0;
    }
    return 1500;
}
```

A context field is an integer of 1, 2, 4 or 8 bytes, signed or not, little-
or big-endian, at its offset in the host's own struct, so the host copies
nothing to run a callback. A host function that takes a function, as
`net.on_packet` does, keeps it with `moth_fn_keep`, which copies the values
it captured; the host runs it when it chooses:

```c
static uint64_t on_packet(moth_exec *x, uint64_t prog, uint64_t cap,
                          uint64_t a3, uint64_t a4, uint64_t a5)
{
    if (moth_fn_keep(&hook, x, prog, cap, &alloc) != 0)
        x->fault = MOTH_FAULT_HELPER;                   /* no memory */
    return 0;
}

moth_state *s;
moth_chunk *c;
moth_lang_error err;
moth_result r;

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

A callback may say which runs it is for, with a `when` the host reads as
data:

```rust
net.on_packet(fn(p) when p.proto == TCP && (p.port == 80 || p.port == 443) { … })
```

The program tests it first and answers 0 when it fails, so the callback
means the same whether the host tests it or not. A test compares a field,
through a conversion or a mask, with a constant or with a `let` the
callback captured (`when p.tgid == pid`). It calls nothing and reads no
global, so a host can make it in a few instructions of C:

- `moth_when_pass` tests it before a run starts.
- `moth_hook` indexes the callbacks of one event by a clause of `==`, such as a port or a process.
- `moth_fn_when` gives a kept function's clauses, each captured name as the value it took: all of them when they fit in 16 tests, otherwise the fewest-test ones, which the program completes.
- `moth_fn_reads` names every field the function may read, so a host fills a field that costs it a lookup only for a run that reads it.

### Compiled here, run there

A host whose compiler is in one address space, a kernel, and whose
callbacks also run in another, a process, links no compiler in the second:
`vm.c`, `load.c`, `map.c`, `state.c`, `fn.c`, `image.c` and `when.c`, about a third
of the library. A callback crosses as bytes, after the top level has run and
given it what it captured:

```c
/* each side: a state over the same memory, mapped where it likes, 0 at first */
moth_state_config cfg = { .provider = &net, .globals = 64, .percpu = 64, .lanes = ncpu,
                          .tables = shared };           /* moth_state_tables(&cfg) bytes */

/* the side that compiles: in on_packet, once it is kept */
uint32_t n = moth_fn_pack(hook, buf, sizeof(buf));      /* what it takes: more than buf holds, and nothing is written */

/* the other: its provider has net.quota, and no net.on_packet */
moth_fn *f;
if (moth_fn_unpack(&f, s, buf, n, 0, &alloc, &err) != 0)
    printf("%s: %.*s\n", err.what, (int)err.namelen, err.name ? err.name : "");
moth_fn_run(f, &in, &r);                                /* counts in the same seen and bytes */
```

The program is checked and loaded again there, and host functions are found
by name. A callback that hands others to a host function takes them along, so
a hook only the other side has is called from a callback that runs there. The
side that compiled keeps the chunk until the other has freed the function and
those. The bytes are trusted as the compiler is (`LANGUAGE.md` §10).

[`include/moth.h`](include/moth.h) is the whole API. It includes
[`include/moth_vm.h`](include/moth_vm.h), the VM, which a host that loads
BPF programs of its own includes alone. The host above is whole in
[`examples/user/net.c`](examples/user/net.c), and as a Linux kernel module
in [`examples/linux-kernel`](examples/linux-kernel). Beside it,
[`probe.c`](examples/linux-kernel/probe.c) times syscalls and waits for a CPU, and
counts them as a chunk written to `/proc/moth_probe` says.

## Embedding

| The embedder | |
|---|---|
| allocates | through `moth_alloc`, at map creation and at load. A run allocates nothing |
| supplies | `memset` and `memcpy` |
| holds the CPU | for the whole of a run that reaches a per-lane map. moth reads `lane` once |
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
the load could not prove. [`docs/DESIGN.md`](docs/DESIGN.md) is the VM.
[`docs/LANGUAGE.md`](docs/LANGUAGE.md) is the language, including what is
specified and not yet built.

## State

The VM:

| | |
|---|---|
| runs | RFC 9669 base32, base64, divmul32, divmul64, atomic32, atomic64 |
| calls | a helper by id, and a function of the program's own, forward, with calls and loops open at most 8 deep, each with a frame of the 512-byte stack |
| loops | moth's own `LOOP` and `NEXT`, which the VM runs up to the `LOOP`'s bound, so the program as written has no jump back |
| refuses | backward jumps and calls, a jump into a loop, the legacy packet loads, every 64-bit immediate but an integer and a map value |
| maps | array, per-CPU array |

The language:

| | |
|---|---|
| values | `s64` `u64` `bool` `handle`; `u8()`…`s64()`, `log2()`; `let a: w[N]` of any width, zeroed or from a list, `= [1, x, 3]`, read with `a[i]` and written with `a[i] = e`, `+=` and the rest |
| storage | `let`; `const N = 16`, a value the compiler knows, which a `when`, a loop's `max` and an array's `N` take by name; `global` with `=` `+=` `-=` `\|=` `&=` `^=`, `swap(g, v)` and `cas(g, old, new)`; `percpu` with `+=` `-=` in a function, read summed at top level and as this lane's copy with `lane(x)` in a function; `global a: u64[N]` and `percpu h: u64[N]`, an element at a time |
| spaces | a state cut into spaces: a later chunk in one sees its names, a name declared again keeps its value, and a slot whose names are forgotten and chunks freed goes to a new name |
| control | `if`/`else`, `&&` `\|\|`, `e in [a, b, c]`; `for i in a..b max N`, `for x in a` over an array or a list, `while e max N`, unrolled when small and repeated by the VM when not, with `break`, `continue` and an `else` the bound falls into; `return`; a chunk that is one expression |
| functions | `fn` with a name at top level, typed, inlined when small with no loop, otherwise compiled once per program and called |
| host functions | a call; `else` on one that can fail (a value, `return`, or a block that leaves, with `err`); a `u8[N]` filled with `"…"`, passed to one, and tested with `==` and `starts`; an `s64[N]` or `u64[N]` passed to one, so a call carries up to 32 numbers |
| callbacks | `fn(e) { … }` passed to a host function, its `let`s in registers as far as they fit; a captured `let` is a constant in an unrolled copy, otherwise a value of a block of up to 8 the host copies per run; its context's fields, any width, sign or byte order, a `u8` array compared with a string; kept with `moth_fn_keep`, run with `moth_fn_run`, whose `moth_result` holds the answer, steps, fault, and the line and column of a fault the language names |
| another address space | a kept callback packed with `moth_fn_pack` and run with no compiler, `moth_fn_unpack`, on a state over the same memory, with every callback it hands to a host function |
| `when` | tests of fields against constants or captured names, with `&&` `\|\|` `!`; read with `moth_fn_when`, tested with `moth_when_pass`, indexed with `moth_hook` (about 20 ns for 100 functions, 50 for 1000); the fields a function may read, by `moth_fn_reads` |
| refuses | the rest of the language, at its line and column |

Both:

| | |
|---|---|
| exercised | every instruction class, refusal and fault, and the language's forms and refusals, under ASan and UBSan; libFuzzer on any bytes as a program and any bytes as a chunk |
| not built | a keyed percpu value, `for` over a table, an array built from others or narrower than `u64` in the state, a function as a value, a captured array, `drop` (`LANGUAGE.md` §14) |
| not meant to be | a hash map: its helpers would be the table, so a provider's own costs the same call (`LANGUAGE.md` §12). A function a later chunk calls: each program copies its functions, so the state would hand out versions of code (`LANGUAGE.md` §4) |

## Not solved

| | |
|---|---|
| a loop with no bound | cannot be written. A long loop is repeated by the VM up to its `max`: each pass takes about 3 ns on one machine that an unrolled copy does not, and an index by its count is checked as it runs. One whose bound times its body passes what a run may take is refused |
| the cost of a memory check | an access through `r10`, a map's value, the context or the block at a constant offset is proved at load and runs unchecked. One at an index that is not a constant scans the stack, the context and each map, at 1.5 to 2 times a proved one |

## Build

clang and the LLVM tools (`ld.lld`, `llvm-nm`, libFuzzer):

```sh
make test       # host tests, ASan and UBSan, by the jump table and without it
make tsan       # the same tests under TSan
make cross      # aarch64, kernel-module flags, no libc; fails on any symbol but memset and memcpy
make fuzz       # libFuzzer on programs, FUZZ_SECONDS=60
make fuzz-lang  # libFuzzer on text
make fuzz-image # libFuzzer on packed callbacks
make bench      # time per run and per step, -O2, no sanitizer; bench-tree, without the jump table
make examples   # README's host, which checks its answers
make linux-kernel # examples/linux-kernel, two modules, by Kbuild against KDIR
make win        # moth.lib and a DLL with no C runtime, by clang-cl; also win-kernel, win-test
make spdx       # every source names its license
```

Each kernel module is the library's sources, unchanged, built by the
kernel's own Kbuild; `make linux-kernel KBUILD_FLAGS=LLVM=1` for a kernel clang
built. On x86 they run with no indirect jump for each instruction, which the
kernel's mitigations make slow: a module of your own defines
`MOTH_DISPATCH_TREE` as theirs does (`docs/DESIGN.md` §7).

Windows builds with clang-cl, not cl.exe: `vm.c` dispatches through a
computed goto that MSVC cannot compile, and clang-cl's objects link into a
host that cl.exe builds. The header of
[`platform/windows/build.ps1`](platform/windows/build.ps1) has the rest.

Freestanding C99. GPL-2.0-only.

## Security

A way for text or a program to break what a run is promised is a
vulnerability: [`SECURITY.md`](SECURITY.md) says what counts and how to
report it privately.
