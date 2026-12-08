# moth

A subset of the BPF instruction set ([RFC 9669](https://www.rfc-editor.org/rfc/rfc9669)),
checked when it is loaded and run with no heap. Freestanding C99, for an
embedder that may not sleep, may not take a lock, and must know what a run
costs before it starts. GPL-2.0.

The design is [`docs/DESIGN.md`](docs/DESIGN.md). The language that
compiles onto it is [`docs/LANGUAGE.md`](docs/LANGUAGE.md); `moth_lang.h`
builds the part below.

## State

| | |
|---|---|
| runs | RFC 9669 base32, base64, divmul32, divmul64, atomic32, atomic64 |
| refuses | backward jumps, program-local calls, the legacy packet loads, every 64-bit immediate but an integer and a map value |
| maps | array, per-CPU array |
| compiles | `s64` `u64` `bool` `handle`, `let`, `if`/`else`, arithmetic, comparison, `&&` `||`, `u8`…`s64()`, `global` with `=` and `+=` `-=` `\|=` `&=` `^=` (a function may not both read one and set it with `=`), `swap(g, v)` and `cas(g, old, new)`, `percpu` with `+=` `-=` in a function and read summed at top level, a state cut into spaces, where a later chunk in one sees its names and a name declared again keeps its value, a call to a host function, `else` on one that can fail (a value, `return`, or a block that leaves, with `err`), `let a: w[N]` of any width, indexed with `a[i]` and written with `a[i] = e` and `+=` and the rest, a `u8[N]` of it passed to one and tested with `b == "…"` and `starts(b, "…")`, a function literal passed to one, `fn(e) { … }` or `fn(e) => …`, the fields of its parameter, `fn` with a name at top level, its parameters and result typed, called at top level or inside a function the host runs with its body compiled at the call, `for i in a..b max N` and `while e max N` unrolled, with `break`, `continue` and an `else` the bound falls into, `return`, a chunk that is one expression |
| refuses | the rest of the language, at its line and column |
| exercised | host: every class, every refusal, every fault; the language's forms and refusals, under ASan and UBSan. libFuzzer: any bytes as a program, any bytes as a chunk |
| not built | a hash map, and not meant to be: its helpers are the table, so a provider's own costs the same call and leaves `DESIGN.md` §4 alone — `LANGUAGE.md` §12 says why. Also a keyed percpu value, reading a percpu value in a function, walking a table or an array with `for`, an array built from others or outside a `let`, a function as a value or kept in the state for a later chunk, a capture, `drop` |

## Build

```sh
make test      # host tests, ASan and UBSan
make cross     # aarch64, -mgeneral-regs-only -ffixed-x18, no libc
make fuzz      # libFuzzer on programs, FUZZ_SECONDS=60
make fuzz-lang # libFuzzer on text
```

`make cross` fails if the object needs anything but `memset` and `memcpy`.

## Embedding

| The embedder | |
|---|---|
| allocates | through `moth_alloc`, at map creation and at load. A run allocates nothing |
| supplies | `memset` and `memcpy` |
| holds the CPU | for the whole of a run that reaches a per-CPU map. moth reads `cpu` once and does not check it again |
| keeps the env | alive for as long as any program loaded against it |
| keeps the state | `moth_state_new` fixes its globals, percpu values and CPUs. It outlives every chunk compiled against it. The host numbers its spaces and forgets one with `moth_state_forget`; compiles, forgetting and `moth_state_name` are the host's to serialize |
| bounds a helper | its `cost` is what the load counts it as; nothing measures it |
| bounds the compiler | `moth_lang_limits`: the bytes of its tree, and of stack below `moth_compile`. Each nesting is also counted |

## Not solved

| | |
|---|---|
| a loop that is not unrolled | no jump goes backward, so a loop is as many copies as its `max`: one a chunk cannot bound, or whose copies pass `MOTH_MAX_INSNS`, cannot be written |
| the cost of a memory check | every load and store scans the stack, the context and each map. A pass at load could prove most of them; it is not written |
| a long chain | `a + b + c …` is compiled by recursing once per operator, so it is a nesting like any other: past 32 operators it is refused, and the stack an embedder gives may refuse it sooner |
