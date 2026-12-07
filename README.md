# moth

A subset of the BPF instruction set ([RFC 9669](https://www.rfc-editor.org/rfc/rfc9669)),
checked when it is loaded and run with no heap. Freestanding C99, for an
embedder that may not sleep, may not take a lock, and must know what a run
costs before it starts. GPL-2.0.

The design is [`docs/DESIGN.md`](docs/DESIGN.md). The language meant to
compile onto it, not built, is [`docs/LANGUAGE.md`](docs/LANGUAGE.md).

## State

| | |
|---|---|
| runs | RFC 9669 base32, base64, divmul32, divmul64, atomic32, atomic64 |
| refuses | backward jumps, program-local calls, the legacy packet loads, every 64-bit immediate but an integer and a map value |
| maps | array, per-CPU array |
| exercised | host: every class, every refusal, every fault, under ASan and UBSan. libFuzzer: any bytes as a program |
| not built | a compiler, a hash map, a loop |

## Build

```sh
make test      # host tests, ASan and UBSan
make cross     # aarch64, -mgeneral-regs-only -ffixed-x18, no libc
make fuzz      # libFuzzer, FUZZ_SECONDS=60
```

`make cross` fails if the object needs anything but `memset` and `memcpy`.

## Embedding

| The embedder | |
|---|---|
| allocates | through `moth_alloc`, at map creation and at load. A run allocates nothing |
| supplies | `memset` and `memcpy` |
| holds the CPU | for the whole of a run that reaches a per-CPU map. moth reads `cpu` once and does not check it again |
| keeps the env | alive for as long as any program loaded against it |
| bounds a helper | its `cost` is what the load counts it as; nothing measures it |

## Not solved

| | |
|---|---|
| a loop | no jump goes backward, so a program that needs one cannot be written |
| the cost of a memory check | every load and store scans the stack, the context and each map. A pass at load could prove most of them; it is not written |
| a compiler | programs are written by hand |
