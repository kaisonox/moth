# Security

moth runs text a host may not trust in a kernel, under an interrupt or on a
packet path. A promise it breaks there can crash the machine, leak memory or
let a chunk write where it should not, so a bug that breaks one is treated as
a vulnerability.

## Reporting

Report it privately, through **Report a vulnerability** on the repository's
[Security tab](https://github.com/kaisonox/moth/security/advisories/new). Do
not open a public issue for it.

A report is most useful with the smallest input that shows it: the chunk's
text, or the program's instructions, and the provider and limits it was
compiled or loaded with. A crash the fuzzers found can be attached as it is.

There are no releases yet. A fix goes to `main`, and the advisory names the
commit that has it.

## What counts

A vulnerability is a way for a chunk of text, or a program handed to
`moth_load`, to break what moth promises a host that keeps its own side of
the contract (the table under "Embedding" in `README.md`):

| moth promises | Where it is stated |
|---|---|
| a program the load accepts runs to `EXIT` or to a fault, and no backward jump or call lets it hang | `docs/DESIGN.md` §2, §8 invariant 1 |
| a run touches only its stack, its context, its block and its maps, and every other address ends it with a fault | `docs/DESIGN.md` §3, §8 invariants 2 and 8 |
| a run takes no more steps than the cost the load reported, and that cost is no more than the env's `max_cost` | `docs/DESIGN.md` §7, §8 invariants 7 and 10 |
| a run allocates nothing and takes no lock | `docs/DESIGN.md` §8 invariant 3 |
| a run on one lane does not reach another lane's copy of a percpu map | `docs/DESIGN.md` §8 invariant 4 |
| the context and the block are read-only | `docs/DESIGN.md` §3 |
| the compiler is bounded in depth and memory whatever the text, and a refused chunk changes no state | `docs/LANGUAGE.md` §13 L2, L8 |
| a function that writes no global writes no line another CPU writes | `docs/LANGUAGE.md` §13 L3 |
| a call that may fail without `else`, or one where it may not run, does not compile | `docs/LANGUAGE.md` §13 L4, L5 |

A crash, a hang, an out-of-bounds read or write, or a stack overflow in
`moth_compile`, `moth_load` or `moth_run` on any input is one of these.

## What does not

- A host function that misbehaves: moth trusts the C the host writes, its
  declared `cost` included. Nothing measures a helper.
- A host that breaks its side of the contract: one that frees a chunk while a
  run is inside it, runs two programs on one lane of a state made with
  `MOTH_LANES_OWNED`, or does not serialize compiles.
- A packed function made or changed by someone the host does not trust, where
  its program hands a host function an address: `moth_fn_unpack` trusts its
  bytes as it does the compiler (`docs/LANGUAGE.md` §10). Bytes that make
  moth itself, unpacking or running them, leave its regions are one of the above.
- A chunk that is refused, or a run that ends with a fault, when it should
  have compiled or answered. That is a bug, not a vulnerability: open an
  issue.
- Code under `test/`, `fuzz/` and `bench/`, which no host links.
