# moth — design

## 1. Nouns

| Noun | Is |
|---|---|
| **program** | RFC 9669 instructions, as `moth_insn` |
| **env** | what a program may reach: helpers, maps, and the size of the context; and how many instructions it may have, `MOTH_MAX_INSNS` (4096) unless the env allows up to `MOTH_INSNS_LIMIT` (32768), where a 16-bit jump offset still reaches the last |
| **load** | `moth_load`: every check a run relies on, and the program's own copy |
| **run** | `moth_run`: one execution, from the first instruction to `EXIT` or a fault |
| **context** | what `r1` points at on entry. Read-only |
| **map** | memory a program shares with its embedder and with other runs |
| **helper** | a function of the embedder's, called by id |
| **cost** | the steps on the longest path, a helper counted at its declared cost |
| **fault** | how a run ends when it does not reach `EXIT` |

## 2. What a run may assume, and who made it true

| A run assumes | Because the load |
|---|---|
| every opcode is one it implements | refuses any other, and any field the instruction does not use that is not 0 |
| no register past `r10`, and `r10` is never written | refuses it |
| every jump lands on an instruction | refuses a target outside the program or on the second slot of a 64-bit immediate |
| it ends | refuses a jump that does not go forward, and an instruction after which control would leave the program |
| every `CALL` names a helper | resolves the id into an index in its own copy, or refuses |
| every map index is in the env | refuses it otherwise |

So a run checks one thing: where a load or a store lands, and only where the
load could not prove it (§3).

## 3. Memory

A run reaches three kinds of memory, and nothing else:

| Region | Size | Writes |
|---|---|---|
| stack | `MOTH_STACK`, 512 bytes below `r10` | yes |
| context | `env->ctx_size` bytes at `r1` | no |
| a map | its whole array, or this CPU's copy | yes |

An access is checked against each, in that order. One that fits none ends the
run with `MOTH_FAULT_ADDR`, at the instruction and with the address. An atomic
also needs its address aligned to its size, or the run ends with
`MOTH_FAULT_ALIGN`.

Most accesses are proved at load instead, and a run does not look for their
region. No jump goes backward, so one walk from the first instruction to the
last sees each after every path into it, and knows which registers hold the
stack's top, a map's value or the context, plus a constant: `r10`, `LD_IMM64`
of a map value, `r1` on entry, a copy of any of them, moved by `ADD` or `SUB`
of a constant.
Paths that meet keep what they agree on; anything else claims nothing. An
access through such a register at its constant offset is inside its region
on every run or on none, and one inside is marked in the load's own copy of
the program, with a mode RFC 9669 leaves unused (`src/isa.h`), which a program
given to the load may not name. What is not proved is checked at run time as
above, so a proof changes how fast a run is and never what it does.

| Proved | Left to the run |
|---|---|
| the stack through `r10` and its copies, a map through its value, a read of the context through `r1` as it was on entry, at a constant offset | a write to the context, which faults; an address an index or a load made; one that paths into it disagree on |

A proved read of the context reads `x->ctx` as it is. So a program with one,
run with no context, ends with `MOTH_FAULT_ADDR` at address 0 before its first
instruction, with no step taken, and not at the read, which its path might
never have reached. `prog->needs_ctx` says which programs these are.

The proof reads each map's size at load: a map keeps the size it had when a
program was loaded against it, for as long as that program lives. An atomic's
alignment is still checked at run time.

The stack is zeroed when the program names `r10` at all. Registers start at 0,
but for `r1` and `r10`.

## 4. Maps

| Type | Copies | A run on `cpu` sees |
|---|---|---|
| `MOTH_MAP_ARRAY` | one | all of it; every CPU writes the same bytes |
| `MOTH_MAP_PERCPU_ARRAY` | one per CPU, 64-byte aligned apart | its own copy only |

A per-CPU copy is exact only if the run is not moved to another CPU while it
holds a pointer into it. That is the embedder's to guarantee. moth reads `cpu`
once, at entry.

`LD_IMM64` with `src_reg` 6 is `map_val(map_by_idx(imm)) + next_imm`, on this
CPU's copy. No other way to name a map exists.

## 5. Arithmetic

RFC 9669 §4.1, as written:

| | |
|---|---|
| overflow | wraps |
| `x / 0` | 0 |
| `x % 0` | `x`; for ALU, its upper 32 bits zeroed |
| `INT_MIN s/ -1` | `INT_MIN` |
| `INT_MIN s% -1` | 0 |
| shifts | by the operand masked to 63, or to 31 for ALU |

A language that wants a division by zero to fault emits the test itself.

## 6. Faults

| Fault | When |
|---|---|
| `MOTH_FAULT_ADDR` | an access outside every region |
| `MOTH_FAULT_ALIGN` | an atomic on an address its size does not divide |
| `MOTH_FAULT_CPU` | a per-CPU map with no copy for this `cpu` |
| `MOTH_FAULT_HELPER` | a helper set `x->fault` |
| `MOTH_FAULT_INSN` | an instruction the load should have refused. A bug in moth |

`moth_run` returns 0 and `r0`, or minus the fault with `fault_pc` and
`fault_addr` set. Whatever the run stored before the fault stays stored.

## 7. Cost

The load walks the program from the end back. Each instruction's cost is 1,
plus a helper's declared cost for a `CALL`, plus the larger of its successors'.
`prog->cost` is that of the first instruction. With no backward jump it is a
bound on the steps of any run, and a run executes no more.

A run counts its steps the same way, and leaves them in `x->steps` however
it ends: at `EXIT`, at a fault, or before its first instruction. So the bound
is checked and not only argued: every run of `make test` and of both fuzzers
fails if `x->steps` passes `prog->cost`.

A step is not a unit of time. `make bench` times each kind on its own; on
one laptop an instruction on registers is about 1.5 to 2 ns, and so is a load
or store the load proved, to the stack, the context or any map; one it did
not prove about 3, and an atomic about 3 to 4.

## 8. Invariants

| # | Invariant | Exercised by |
|---|---|---|
| 1 | A program the load accepts runs to `EXIT` or to a fault | `make fuzz` |
| 2 | No access outside the stack, the context or a map | `make fuzz`, under ASan |
| 3 | A run allocates nothing | the code: `moth_run` calls only helpers |
| 4 | A run on one CPU does not reach another's copy of a per-CPU map | `make test` |
| 5 | The object needs nothing from its embedder but `memset` and `memcpy` | `make cross` |
| 6 | No FPSIMD register and no `x18` in the aarch64 object | the build flags; and `llvm-objdump` of `make cross`, by hand |
| 7 | A run takes no more steps than `prog->cost` | `x->steps`, on every run of `make test`, `make fuzz` and `make fuzz-lang` |
| 8 | An access the load proved lands inside its region | `make test`; `make fuzz` under ASan, which sees the unchecked access, and which fails a proved access that faults |
