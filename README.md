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

```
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
reads before running it: 48 steps, `net.quota` counted at the cost the host
declared. A later chunk reads what this one left behind:

```
return bytes                              // summed over every lane
```

Running the first chunk again replaces the callback and keeps `seen`,
`dropped` and `bytes` counting where they were.

## What a run is promised

| | What the host can rely on | Because |
|---|---|---|
| **Bounded** | the steps of the longest path, known when the program is loaded and refused past what the host allows; a run executes no more, and `x->steps` says what it took | no jump goes backward: a loop is written `for … max N` or `while … max N`, and is unrolled or run by the VM up to N times |
| **Wait-free** | a run finishes in those steps, whatever other threads are doing | no lock, no retry loop: a shared write is one atomic, and `cas` answers whether it won instead of trying again. A host function is as wait-free as the host wrote it |
| **No heap** | a run allocates nothing and needs nothing from its embedder but `memset` and `memcpy` | a run touches its 512-byte stack, its read-only context and block, and the state, and nothing else; every other address ends it with a fault |
| **Race-free by declaration** | a callback that writes no `global` writes no memory another thread writes | where a name lives says how it may be written: `let` on the stack, `percpu` one copy per lane, `global` shared and written only by an atomic. Reading a `global` and setting it with `=` in one callback is refused |
| **Checked before anything runs** | a call to the wrong place, a fallible call with no `else` or a field the context does not have is a compile error at its line and column | the host declares every name the language may reach, its types and where it may be called |

A *lane* is the index of a percpu value's copy, `moth_input.lane`: a CPU, a worker
thread, or a hash of a thread. Each copy has a cache line of its own, and a
percpu add is one atomic, so a run may be preempted, moved to another CPU
or share its lane with a nested hook and lose nothing; what the lanes save
is the line every CPU would otherwise pass around. A host that holds each
lane alone for a run, a CPU with preemption off, may make its state with
`MOTH_LANES_OWNED` for plain adds (`LANGUAGE.md` §7).

## What it is for, and what it is not

moth is for code that runs on someone else's schedule and must not cost
more than it was given:

- packet and connection rules, in a kernel or a userspace data path
- probes and counters in a kernel, an RTOS or a runtime that is not Linux
- policy, admission and rate limits that change without a restart
- hooks in a storage engine, a scheduler or a game loop with a frame budget

It is not a general-purpose scripting language, and it does not try to be
one:

- **No floating point.** Integers only: a kernel does not want its FPU touched, and moth builds with `-mgeneral-regs-only`.
- **No strings to speak of.** A `u8[N]` buffer can be filled from a literal or by a host function, and compared with a literal or a prefix of one. Nothing more.
- **No heap and no unbounded loop.** That rules out data structures that grow and algorithms that iterate until done.

## Next to what exists

| | Lua | WebAssembly | eBPF in Linux | moth |
|---|---|---|---|---|
| memory at run time | a garbage-collected heap | linear memory, which may grow | maps, mostly made before it runs | none allocated |
| worst-case cost before running | no | no; some runtimes meter fuel as it runs | the verifier proves termination | the longest path, computed at load |
| where it embeds | a process | a process, with a runtime | the Linux kernel | anywhere C99 compiles freestanding |
| sharing between threads | one state per thread, or the host's lock | shared memory and atomics | maps, per-CPU maps, atomics, `bpf_spin_lock` | `let`, `percpu`, `global`, checked by the compiler |
| what a script may call | any function the host registers | imports | the kernel's helpers | the host's functions, with their types, cost, failure and where each may run |

moth is closest in spirit to DTrace's D: a small language with bounded
clauses and per-CPU aggregation. moth is not tied to tracing or to one
kernel, and the host decides what the world looks like.

## Binding your library

The language has no standard library: the host's functions are it. A name
may hold dots, `net.on_packet`, which are part of the name and not a path
through anything: nothing is named `net`. A *provider* declares each one
with its parameter and result types, its cost,
whether it can fail, and whether it may be called at top level, in a
callback, or both. It also declares the context record a callback reads
and any constants:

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
helper is; moth numbers them itself. A type is named for where it stands:
`MOTH_V_` a value, `MOTH_P_` a parameter's kind, `MOTH_W_` a field's width.
One that can fail, `MOTH_FAILS`, takes at most four, and reports its error
through the register after them:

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
it captured from the code around it; the host runs it when it chooses:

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

/* on each packet, on lane `cpu` */
moth_input in = { pkt, cpu, 0 };
if (moth_fn_run(hook, &in, &r) == 0 && r.answer == 1)   /* the host's meaning: 1 is drop */
    drop(pkt);
else if (r.lang != MOTH_LANG_NONE)                      /* a / 0, or a[i] past its end */
    count_fault(r.line, r.col);
```

A callback may say which runs it is for, as a test of its context that
the host reads as data:

```
net.on_packet(fn(p) when p.proto == TCP && (p.port == 80 || p.port == 443) { … })
```

The program tests it first and answers 0 when it fails. A host may test it
itself with `moth_when_pass` and not start the run at all, or index the
callbacks of one event by a clause of `==`, such as a port or a process,
with `moth_hook`; the callback means the same either way. A test compares a field, through a
conversion or a mask, with a constant: no call and no global, which is what
lets a host make it in a few instructions of C. Or with a `let` the callback
captured, a value the chunk learns as it runs, `when p.tgid == pid`:
`moth_fn_when` gives the tests of a kept function with the value it took,
which the host tests and indexes as one of a constant, and `moth_fn_reads`
every field of the context the function may read, so a host fills a field
that costs it a lookup only for a run that reads it. Tests nest with `&&`, `||`
and `!` as in an `if`; the compiler hands the host the clauses they make,
all of them when they fit in 16 tests, and otherwise the fewest-test ones,
which the program then completes.

[`include/moth.h`](include/moth.h) is the whole API; it includes
[`include/moth_vm.h`](include/moth_vm.h), the VM, which a host that loads
programs of its own, written as BPF, includes alone.

The host above is whole, built and run, in
[`examples/host/net.c`](examples/host/net.c), and as a Linux kernel module
in [`examples/linux`](examples/linux): `make examples` and `make linux`.

## Embedding

| The embedder | |
|---|---|
| allocates | through `moth_alloc`, at map creation and at load. A run allocates nothing |
| supplies | `memset` and `memcpy` |
| holds the CPU | for the whole of a run that reaches a per-lane map. moth reads `lane` once and does not check it again |
| keeps the env | alive for as long as any program loaded against it |
| keeps the state | `moth_state_new`, from a `moth_state_config`, fixes its provider, globals, percpu values and lanes, and whether two runs may hold one lane at once. It outlives every chunk compiled against it. The host numbers its spaces and forgets one with `moth_state_forget`; compiles, forgetting, and reading names with `moth_state_find`, `moth_state_name` and `moth_state_elem` are the host's to serialize. A slot no name and no chunk holds goes to a new name once the table is full, so a host that loads and unloads units, each freeing its chunks and forgetting its space, does not run out. `moth_chunk_free` may run in any thread, at the same time as a compile, once no run is inside the chunk |
| bounds a helper | its `cost` is what the load counts it as; nothing measures it |
| bounds the compiler | `moth_lang_limits`: the bytes of its tree, of stack below `moth_compile`, the instructions in one program, 4096 unless it allows up to 32768, and the steps of a program's longest run, 2²⁰ unless it says. Each nesting is also counted |

## Under the hood

A chunk compiles to BPF: the instruction set of
[RFC 9669](https://www.rfc-editor.org/rfc/rfc9669), a subset of it, run by
an interpreter in this repository. Every check a run relies on is made when
a program is loaded. A run then checks one thing: where a load or a store
lands, for the ones the load could not prove. The VM is
[`docs/DESIGN.md`](docs/DESIGN.md). The language, including what is
specified and not yet built, is [`docs/LANGUAGE.md`](docs/LANGUAGE.md).

Freestanding C99. GPL-2.0-only.

## State

The VM:

| | |
|---|---|
| runs | RFC 9669 base32, base64, divmul32, divmul64, atomic32, atomic64 |
| calls | a helper by id, and a function of the program's own, forward, with the loops open at most 8 deep, each with a frame of the 512-byte stack |
| loops | moth's own: a `LOOP` and its `NEXT`, which the VM runs up to the `LOOP`'s bound, so a loop runs with no jump back in the program as written |
| refuses | backward jumps and calls, a jump into a loop, the legacy packet loads, every 64-bit immediate but an integer and a map value |
| maps | array, per-CPU array |

The language:

| | |
|---|---|
| values | `s64` `u64` `bool` `handle`; `u8`…`s64()`, `log2()`; `let a: w[N]` of any width, zeros or filled from a list, `= [1, x, 3]`, indexed with `a[i]` and written with `a[i] = e` and `+=` and the rest |
| storage | `let`; `global` with `=` and `+=` `-=` `\|=` `&=` `^=` (a function may not both read one and set it with `=`); `swap(g, v)` and `cas(g, old, new)`; `percpu` with `+=` `-=` in a function, by an atomic, plainly in a state made with `MOTH_LANES_OWNED`, read summed at top level, and in a function its lane's copy read with `lane(x)` and `lane(h[i])`; `global a: u64[N]` and `percpu h: u64[N]`, N slots read and written an element at a time as one name would be; a state cut into spaces, where a later chunk in one sees its names and a name declared again keeps its value, and a slot nothing holds any more, its names forgotten and its chunks freed, goes to a new name |
| control | `if`/`else`, arithmetic, comparison, `&&` `\|\|`, `e in [a, b, c]`; `for i in a..b max N`, `for x in a` over an array or a list, `[1, x, 3]`, and `while e max N`, unrolled when small and repeated by the VM when not, with `break`, `continue` and an `else` the bound falls into; `return`; a chunk that is one expression |
| functions | `fn` with a name at top level, its parameters and result typed, called at top level or inside a function the host runs, inlined when it is small and has no loop, otherwise compiled once for each program and called |
| the host's | a call to a host function; `else` on one that can fail (a value, `return`, or a block that leaves, with `err`); a `u8[N]` filled with `let b: u8[N] = "…"` or `b = "…"`, passed to one, and tested with `b == "…"` and `starts(b, "…")`; a function literal passed to one, `fn(e) { … }`, which reads a `let` of the code around it as the host function took it, a constant in a copy of an unrolled loop that knows it and otherwise a value of a block of up to 8 the host copies and gives each run, and the fields of its parameter, of any width and sign, big-endian or not, one of `u8` that takes an index also compared whole with a string by `==` and `starts`; its `when`, tests of those fields against constants or captured names, nested with `&&` `||` `!`, that the host reads as clauses with `moth_fn_when`, each captured name given the value its function took, and may make before the run with `moth_when_pass`, or index across every function on one event with `moth_hook`, which finds the ones a context passes in about 20 ns for 100 of them and 50 for 1000; the fields of its context a function may read, by `moth_fn_reads`; a function kept with `moth_fn_keep` and run with `moth_fn_run`, whose `moth_result` holds its answer, steps, fault, and for a fault the language names the line and column of what made it |
| refuses | the rest of the language, at its line and column |

Both:

| | |
|---|---|
| exercised | host: every class, every refusal, every fault; the language's forms and refusals, under ASan and UBSan. libFuzzer: any bytes as a program, any bytes as a chunk |
| not built | a hash map, and not meant to be: its helpers are the table, so a provider's own costs the same call and leaves `DESIGN.md` §4 alone — `LANGUAGE.md` §12 says why. Also a keyed percpu value, walking a table with `for`, an array built from others, or narrower than `u64` in the state, a function as a value, an array captured (`LANGUAGE.md` §14), `drop`. A function a later chunk can call is not meant to be either: a function is code each program copies, so the state holding one as a name to call would hand out versions where a global hands out a value — `LANGUAGE.md` §4 says why |

## Not solved

| | |
|---|---|
| a loop with no bound | no jump goes backward: a long loop is repeated by the VM up to its `max`, at about one and a half times the time of an unrolled copy, and its count is a value, so an index by it is checked when it runs. A loop a chunk cannot bound cannot be written, and one whose bound times its body passes what a run may take is refused |
| the cost of a memory check | the load proves an access through `r10`, a map's value, the context or the block at a constant offset, and a run makes it unchecked. One at an index that is not a constant still scans the stack, the context and each map, at 1.5 to 2 times a proved one |

## Build

```sh
make test      # host tests, ASan and UBSan
make cross     # aarch64, -mgeneral-regs-only -ffixed-x18, no libc
make fuzz      # libFuzzer on programs, FUZZ_SECONDS=60
make fuzz-lang # libFuzzer on text
make bench     # time per run and per step, -O2, no sanitizer; taskset picks the threads' CPUs
make examples  # examples/host, README's host, under ASan and UBSan; it checks its answers
make linux     # examples/linux, a kernel module, by Kbuild against KDIR (this kernel's)
make spdx      # every source, build and CI file names its license
```

`make cross` fails if the object needs anything but `memset` and `memcpy`.

### Linux

`examples/linux` builds the library's sources, unchanged, into a module with
the kernel's own Kbuild, compiler and flags: gcc for a distribution's kernel,
or `make linux KBUILD_FLAGS=LLVM=1` for one clang built. The kernel builds
with `-nostdinc`, so `examples/linux/include` gives `<stdint.h>` and
`<stddef.h>` from the kernel's headers. On x86, `vm.c` is built with
`MOTH_JUMP_TABLE` defined as `__annotate_jump_table`, so that objtool reads
the table `moth_run` dispatches through, as it reads the one of the kernel's
own BPF interpreter. The module compiles README's chunk when it is loaded,
runs its callback on a few packets, each on its CPU with preemption off, and
prints what it saw.

### Windows

`platform/windows` holds the Windows build. The library builds with the flags
in `platform/windows/flags`, the same on Linux and on Windows:

```sh
make win                 # moth.lib, and a DLL of embed.c with no C runtime; WIN_ARCH=x64|arm64
make win-kernel          # moth.lib built with /kernel, the objects a driver links
make win-test            # test.c for MinGW, run by wine: the library, and the DLL loaded
```

```powershell
./platform/windows/build.ps1        # on Windows: the library, then test.c
./platform/windows/build.ps1 -Dll   # and the DLL with no C runtime, which test.c loads and calls
```

`make win` needs only clang and lld: the library and the DLL need no Windows
SDK. It checks that the objects ask for nothing but `memset` and `memcpy`,
links `platform/windows/embed.c` with `/NODEFAULTLIB /NOENTRY`, and checks
that the DLL imports nothing at all. `make win-test` needs MinGW (on Fedora,
`mingw64-gcc`) and wine; it runs `platform/windows/test.c`, which runs a
program, compiles a chunk and runs its function on an event, then loads the
DLL and calls its export, which compiles and runs a chunk with no C runtime
under it: what an injected DLL or a driver does. `build.ps1` does the same on
Windows with MSVC's linker and `dumpbin`.

It builds with **clang-cl, not cl.exe**, and that is not a preference. `vm.c`
dispatches through a computed goto (`goto *ops[in->op]`), takes the address of
a label (`&&bad`), initialises a range of an array (`[0 ... 255]`) and holds an
empty `__asm__` that keeps the handlers' jumps apart; MSVC compiles none of the
four. clang-cl compiles all of them and emits objects that link with MSVC's, so
a host built by `cl.exe` links these in unchanged. `-Compiler cl` is there to
see the refusal rather than take it on trust. Which compiler builds the library
is the whole of what Windows asks for: no `#ifdef _MSC_VER`, and no second
dispatch loop to keep in step with the first.

## Security

A way for text or a program to break what a run is promised is a
vulnerability: [`SECURITY.md`](SECURITY.md) says what counts and how to
report it privately.
