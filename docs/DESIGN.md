# moth — design

## 1. Nouns

| Noun | Is |
|---|---|
| **program** | RFC 9669 instructions, as `moth_insn` |
| **env** | what a program may reach: helpers, maps, and the sizes of the context and the block; how many instructions it may have, `MOTH_MAX_INSNS` (4096) unless the env allows up to `MOTH_INSNS_LIMIT` (32768), where a 16-bit jump offset still reaches the last; and the most steps its longest run may take, `MOTH_MAX_COST` (2²⁰, about 2 ms) unless the env says |
| **load** | `moth_load`: every check a run relies on, and the program's own copy |
| **run** | `moth_run`: one execution, from the first instruction to `EXIT` or a fault |
| **context** | what `r1` points at on entry. Read-only |
| **block** | what `r2` points at on entry: the values a function of the language captured, which the host keeps for it. Read-only |
| **map** | memory a program shares with its embedder and with other runs |
| **helper** | a function of the embedder's, called by id |
| **function** | a part of the program a call of its own enters, `CALL` with `src_reg` 1, and which `EXIT` returns from (§4a). The first instruction starts the first |
| **loop** | moth's own `LOOP` and `NEXT`: the instructions between them, which the VM runs up to a bound the `LOOP` holds (§4b). How a loop runs with no jump back in the program as written |
| **cost** | the steps on the longest path, a helper counted at its declared cost |
| **fault** | how a run ends when it does not reach `EXIT` |

The instructions are RFC 9669's conformance groups base32, base64, divmul32,
divmul64, atomic32 and atomic64, and moth's `LOOP` and `NEXT`. Not the legacy
packet loads, nor a 64-bit immediate but an integer and a map's value.

## 2. What a run may assume, and who made it true

| A run assumes | Because the load |
|---|---|
| every opcode is one it implements | refuses any other, and any field the instruction does not use that is not 0 |
| no register past `r10`, and `r10` is never written | refuses it |
| every jump lands on an instruction | refuses a target outside the program or on the second slot of a 64-bit immediate |
| it ends | refuses a jump or a call that does not go forward, and an instruction after which control would leave its function |
| every `CALL` names a helper or enters a function | resolves a helper's id into an index in its own copy; a call of its own goes forward to an instruction, which starts a function; else refuses |
| a jump stays in its function | refuses one that lands outside it |
| calls nest no deeper than `MOTH_MAX_CALLS` (8), and frames fit the stack | refuses a program whose deepest way into a function passes either |
| it ends soon enough | refuses a program whose cost (§7) passes the env's `max_cost` |
| every map index is in the env | refuses it otherwise |

So a run checks one thing: where a load or a store lands, and only where the
load could not prove it (§3).

## 3. Memory

A run reaches four kinds of memory, and nothing else:

| Region | Size | Writes |
|---|---|---|
| stack | `MOTH_STACK`, 512 bytes below `r10`, for a program that names it | yes |
| context | `env->ctx_size` bytes at `r1` | no |
| block | `env->cap_size` bytes at `r2` | no |
| a map | its whole array, or this CPU's copy | yes |

An access is checked against each, in that order. One that fits none ends the
run with `MOTH_FAULT_ADDR`, at the instruction and with the address. An atomic
also needs its address aligned to its size, or the run ends with
`MOTH_FAULT_ALIGN`. A load or a store may be at any address: where its size
divides the address it is one relaxed access, so another CPU sees the value
or the one before it and never a part of each, and elsewhere it may be made
in parts. An atomic without `FETCH` answers nothing and is only whole:
nothing after it in the run waits for it, and two of them, or two stores, to
two addresses, may reach another CPU in either order. One with `FETCH`,
`XCHG` or `CMPXCHG` answers what it found and is sequentially consistent
with every other CPU's. On arm64 the first is an `ldadd`, where an ordered one is
an `ldaddal` that holds back the loads after it: four adds to one place took
about 280 ns ordered and 220 relaxed on a Cortex-A715, and four threads
adding to one global 710 and 440.

Most accesses are proved at load instead, and a run does not look for their
region. No jump goes backward, so one walk from the first instruction to the
last sees each after every path into it, and knows which registers hold the
stack's top, a map's value or the context, plus a constant: `r10`, `LD_IMM64`
of a map value, `r1` and `r2` on entry, a copy of any of them, moved by `ADD`
or `SUB` of a constant.
Paths that meet keep what they agree on; anything else claims nothing. An
access through such a register at its constant offset is inside its region
on every run or on none, and one inside is marked in the load's own copy of
the program, with a mode RFC 9669 leaves unused (`src/isa.h`), which a program
given to the load may not name. What is not proved is checked at run time as
above, so a proof changes how fast a run is and never what it does.

| Proved | Left to the run |
|---|---|
| the stack through `r10` and its copies, a map through its value, a read of the context or the block through `r1` or `r2` as it was on entry, at a constant offset | a write to the context or the block, which faults; an address an index or a load made; one that paths into it disagree on |

A proved read of the context reads `x->ctx` as it is. So a program with one,
run with no context, ends with `MOTH_FAULT_ADDR` at address 0 before its first
instruction, with no step taken, and not at the read, which its path might
never have reached. `prog->needs_ctx` says which programs these are. A proved
read of the block is the same, with `x->cap` and `prog->needs_cap`.

The load writes its proofs, a helper's index, a loop's level and a frame's
size over fields a program given to it must leave 0, or that say on their
own what they were. So its copy reads back, an instruction at a time, as the
program it was given: `moth_prog_insn`. The copy holds indexes into one env
and is no program to load; what it reads back as is, against another env,
in another address space.

The proof reads each map's size at load: a map keeps the size it had when a
program was loaded against it, for as long as that program lives. An atomic's
alignment is still checked at run time.

The stack is zeroed when the program names `r10` at all. One that does not has
no stack: the bytes are not cleared for it, and an access that lands there, at
an address worked out from the context's, faults as one outside every region.
Registers start at 0, but for `r1`, `r2` and `r10`.

## 4. Maps

| Type | Copies | A run on `lane` sees |
|---|---|---|
| `MOTH_MAP_ARRAY` | one | all of it; every run writes the same bytes |
| `MOTH_MAP_PERCPU_ARRAY` | one per lane, as a CPU has one, each on 64-byte lines of its own | its lane's copy only |

`moth_map_init` asks the allocator for a line more than the copies take and
starts the first on a line inside it, whatever the allocator aligns to, so
two lanes never write one line. A block 16 bytes past a line, as malloc
gives, put the last slot of one lane and the first of the next on one line:
four threads, each adding to `h[0]` and `h[7]` of its own lane, took 68 ns a
run, and take 40 once each lane has lines of its own, as long as threads
adding to one slot each take (`make bench`'s `t-percpu` with those adds and
that allocator, on one Ryzen 5 7535HS). Copies 128 bytes apart, for a
processor that fetches lines in pairs, took no less there.

`moth_map_over` makes the same map over memory of the embedder's, on a line
of its own, `moth_map_bytes` of it, which it neither clears nor frees. Two
maps over one memory, at one address or at two, are one map to the programs
on either: a program names a value by its map and its offset, and the run
adds them to where its own side has the data.

A lane's copy is written plainly only if no other run holds the lane while
this one holds a pointer into it, as a CPU with preemption off. That is the
embedder's to guarantee. A run keeps the `lane` it was started on to its end.

`LD_IMM64` with `src_reg` 6 is `map_val(map_by_idx(imm)) + next_imm`, on this
CPU's copy. No other way to name a map exists.

## 4a. Functions

RFC 9669's call of a program's own: `CALL` with `src_reg` 1 enters the
instruction at `pc + 1 + imm`, which starts a function; the function runs to
where the next starts. `EXIT` inside one returns to the instruction after the
call; in the first it ends the run.

| | |
|---|---|
| a call | goes forward, as a jump does: a function calls only ones after it, so nothing calls itself, however far round, and the program is still walked once, from the end back |
| arguments and answer | `r1` to `r5` in, `r0` out. The callee may change `r0` to `r5`; the load assumes it does |
| kept | `r6` to `r9`, and `r10`, are the caller's again after the call: a run keeps them, with where to return, in a fixed array of `MOTH_MAX_CALLS` entries, and allocates nothing |
| a frame | the deepest constant offset from `r10` a function makes, rounded up to 8. The callee's `r10` is the caller's less the caller's frame, so frames on a way in do not overlap. A pointer into a caller's frame, passed in a register, reaches it |
| the stack | still 512 bytes, zeroed once at the run's start and not at each call: a function reads its frame as the last call left it, so it writes before it reads |
| refused | a call backward or past the end, one onto the second slot of a 64-bit immediate, a jump out of its function, control running off a function's end, calls and loops (§4b) open at once past `MOTH_MAX_CALLS`, and a called function whose frame passes the stack's bottom on the deepest way into it |

An address not made from `r10` by constants is checked at run time against
the whole stack, not a frame: it cannot leave the stack, but a program can
write a caller's frame through one, as it can through a pointer it was given.
The first function's own frame is not refused, as before: an access past the
stack there faults when it runs.

## 4b. Loops

A loop is a jump back, and the load takes none as written: the walk from
the end back that costs a program, and the one forward that proves its
accesses, each see an instruction once. A language can unroll a loop, but
a loop of a thousand is then a thousand copies. Two jump codes RFC 9669
leaves unused keep the loop's body once, where it stands, and let the VM do
the counting:

```
LOOP dst, off, imm = max (1 to 32767)     {LOOP, K, JMP}, 0xe5
  … the loop's instructions …
NEXT dst                                  {NEXT, K, JMP}, 0xf5, at pc + 1 + off of its LOOP
```

| | |
|---|---|
| how many | `dst` at the `LOOP`, and `max` at most. None: on past the `NEXT`. The `LOOP` leaves `dst` 0 either way |
| each pass | from the instruction after the `LOOP`, with `dst` its number from 0, and the registers and the stack as the last pass left them otherwise. The frame is the function's own |
| the `NEXT` | goes back to the loop's first instruction with the next pass in `dst` while passes remain, and on past itself after the last. It names its `LOOP`'s `dst`, and every other field is 0 |
| out | a jump forward: past the `NEXT`, which leaves the loop, onto it, which ends the pass, or to `EXIT`. A jump lands inside the loop it is in or inside one around it, so a loop is entered at its `LOOP` alone |
| nesting | one inside another ends before it does, all inside one function. A loop's level is the loops open at its `LOOP`, its own included |
| the count | the VM's, in an entry of the fixed call array: a function's loop of level l takes the entry above the l − 1 around it, and a call made inside l loops the one above those, below the callee's own. So calls and loops open at once are `MOTH_MAX_CALLS` at most together, and a loop left by a jump holds nothing anyone gives back |
| the walk | enters a loop's first instruction claiming nothing of a register any of its instructions writes, a call's `r0` to `r5` among them, so what it claims there holds at every pass, and walks the loop once |
| cost | 1, plus `max` times a pass's, the longest way from the loop's first instruction to its `NEXT` or out of it, plus the longest way on: from past the `NEXT`, or from where a jump out lands |
| not RFC 9669 | `0xe5` and `0xf5` are moth's. A program that uses them does not load into Linux; one that does not is RFC 9669 as before |

So `max` does in the VM what it does in the language: a loop's bound is
written where the loop is, and the cost of a run is known before it runs.
What is lost against unrolling is that the count is a register: an access
indexed by it is left to the run.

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
| `MOTH_FAULT_LANE` | a per-lane map with no copy for this `lane` |
| `MOTH_FAULT_HELPER` | a helper set `x->fault` |
| `MOTH_FAULT_INSN` | an instruction the load should have refused. A bug in moth |

`moth_run` returns 0 and `r0`, or minus the fault with `fault_pc` and
`fault_addr` set. Whatever the run stored before the fault stays stored.

## 7. Cost

The load walks the program from the end back. Each instruction's cost is 1,
plus a helper's declared cost for a `CALL`, or the function's own cost for a
call of the program's own, plus the larger of its successors'; a `LOOP`'s is
its passes' and what follows, as §4b says. A function comes after every call
into it, and a loop's instructions after its `LOOP`, so what each costs is
known when the walk reaches them. `prog->cost` is that of the first
instruction. With no backward jump it is a bound on the steps of any run,
and a run executes no more. Sums and products saturate at `UINT64_MAX`:
loops inside loops can cost more than a run could ever take, and the bound
stays a bound.

With loops, cost is no longer bounded by length: five nested, each
of the most, are a program of a dozen instructions that would run for
longer than a host can wait. So the load refuses a program whose cost
passes the env's `max_cost`, `MOTH_MAX_COST` (2²⁰ steps) unless the env
says. A host that can wait longer says so; one that must answer in
microseconds says that.

A run counts its steps the same way, and leaves them in `x->steps` however
it ends: at `EXIT`, at a fault, or before its first instruction. So the bound
is checked and not only argued: every run of `make test` and of both fuzzers
fails if `x->steps` passes `prog->cost`.

A step is not a unit of time. `make bench` times each kind on its own; on
one laptop an instruction on registers is about 2 ns, and a load or store the
load proved, to the stack, the context or any map, about 1.7; one it did not
prove about 3, an atomic about 3, and a call of the program's own about 2 to
2.5, with as much again for the `EXIT` back. A loop the VM repeats takes a
`NEXT` more each pass than an unrolled one, and its name is a value where a
copy has a constant (`make bench`, `unroll` and `rolled`: 60 additions, about
1.2 ns each unrolled and 4 repeated on an i7-14700K), in a seventh of the
instructions.

What several CPUs share costs more than any instruction. The `t-` cases of
`make bench` run one program on four threads at once, each pinned to one of
the CPUs `taskset` leaves the process, two of which may be one core's
hyperthreads: four adds to one global every thread writes took about 285 ns
a run where four to a percpu value, on a lane each, took 60, plainly or by
an atomic; with every thread on one lane the atomics took as long as the
global's, and the plain adds kept a quarter of what was added.

The interpreter goes from one instruction to the next through a table of
the handlers' addresses, by the opcode, with a jump at the end of each
handler of its own. A processor then predicts each jump from the
instruction that makes it, where one jump shared by every opcode predicts
from them all: against a `switch`, a run of `make bench` takes a tenth to
two fifths less time, about a quarter on registers and three tenths in
loops, unrolled or repeated.

That holds where a processor may predict such a jump. A Linux kernel on x86
keeps it from doing so, against Spectre: by a mode of the processor's
(`BHI_DIS_S`), or by making each jump a retpoline. So an embedder may define
`MOTH_DISPATCH_TREE`, and build `vm.c` with `-fno-jump-tables`, to have
`moth_run` find each handler by comparing the opcode, in conditional jumps
alone, which are still predicted. The 16 opcodes that five chunks written
for `moth_probe` ran most are compared first, and the rest by a `switch`; the
table and the tree are made from one list, `VM_OPS`. A Linux module
takes the tree on x86 and the table elsewhere (`platform/linux/moth.kbuild`),
and `make linux-kernel DISPATCH=table` the table. A `getppid` with `moth_probe` loaded, in ns, in a virtual machine
on an i7-14700K, about 125 of them the system call and the module's own:

| | table | tree |
|---|---|---|
| a function that does nothing | 143 | 143 |
| a callback like README's | 231 | 168 |
| a count, a sum, a histogram and the largest seen | 368 | 211 |
| the same, retpolines | 569 | 223 |
| the same, no mitigation of branch history | 196 | 210 |
| 120 statements in a row, no branch | 398 | 614 |

So the tree is the slower for a long run of statements, whose jumps the
processor predicted even so, and wherever nothing keeps it from predicting:
in userspace README's callback takes 31 ns by the tree and 23 by the table,
and a loop of `make bench` twice as long (`make bench-tree`).

What a run pays before its first instruction is a few words written one by
one. Clearing the registers, the exec and the result whole cost 22 ns more
in the kernel, where gcc clears each with a `rep stos`; in userspace it
changed nothing that a change of the code's alignment did not.

The handlers lie one after another in one function, so a change to any of
them moves where the rest fall, and that alone moves a case of `make bench`
by as much as a tenth, one the change does not touch included. Giving a run
the block (§3) made `alu` and `lcall` about 6% slower: removing either half
of it, the check in the handlers that are not proved or the two steps at
entry, undid that, though neither is on `alu`'s path. So a change is timed
against the build before it, the two run in turn on one CPU several times,
and one case moving alone is read as where the code fell, not what it does.

## 8. Invariants

| # | Invariant | Exercised by |
|---|---|---|
| 1 | A program the load accepts runs to `EXIT` or to a fault | `make fuzz` |
| 2 | No access outside the stack, the context, the block or a map | `make fuzz`, under ASan |
| 3 | A run allocates nothing | the code: `moth_run` calls only helpers |
| 4 | A run on one CPU does not reach another's copy of a per-CPU map | `make test` |
| 5 | The object needs nothing from its embedder but `memset` and `memcpy` | `make cross` |
| 6 | No FPSIMD register and no `x18` in the aarch64 object | the build flags; and `llvm-objdump` of `make cross`, by hand |
| 7 | A run takes no more steps than `prog->cost` | `x->steps`, on every run of `make test`, `make fuzz` and `make fuzz-lang` |
| 8 | An access the load proved lands inside its region | `make test`; `make fuzz` under ASan, which sees the unchecked access, and which fails a proved access that faults |
| 9 | A call returns to the instruction after it, with `r6` to `r10` as they were; a `NEXT` goes back to its loop's first instruction only while passes remain, of as many as its `LOOP` allowed | `make test`; `make fuzz`, seeded with calls and loops (`fuzz/seed-vm`) |
| 10 | A program the load accepts costs no more than the env's `max_cost` | the load; `make test` at its edge |
| 11 | What the load made of a program reads back as the program it was given, whatever the load writes in its copy | `moth_prog_insn` on every instruction of every program `make test` and `make fuzz` load |
| 12 | A program runs the same by the table and by the tree (§7): to the same end, in as many steps, leaving the maps the same | `make test`, whose tests run by each; `make fuzz`, which runs each program by both and compares, but for one that names `r10`, as it can tell the two stacks apart; `make fuzz-lang`, which compares each chunk's runs, those with a stack too |
