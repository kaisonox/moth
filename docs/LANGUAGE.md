# moth — the language

The language compiled onto the VM of [`DESIGN.md`](DESIGN.md). The
compiler builds all of it but what §14 lists, which it refuses at its line
and column.

A small language for a host that embeds it. A chunk is a program like any
other: statements run top to bottom, and functions are defined and passed
around. A function passed to the host is compiled to a program of its own,
and the host runs it when it chooses, on any CPU, possibly on many at once.
The language leaves out what that cannot afford: a heap, a loop without a
bound, a lock, and a variable two CPUs write without saying so. The
compiler checks each of those before anything runs.

What the host does with a function — when it runs it, with what, how often —
is the host's. `host.later`, `host.read`, `e.x` and every other name not
defined here belong to a host, and are used as examples. The language owns
none of them — §10.

---

## 1. Nouns

| Noun | Is |
|---|---|
| **chunk** | the unit of submission: text, compiled, then its top level run once |
| **top level** | a chunk's statements outside any function. They run once, in the submitting thread |
| **function** | `fn`. Inlined where it is called; compiled to a program of its own where a host function takes it |
| **host** | the embedder. It compiles chunks, runs their programs, and declares what a chunk may call — its **provider** |
| **context** | the read-only record a host passes a function it runs, as the function's one parameter |
| **handle** | a value a host function answers to name something it made. The host says what it names |
| **capture** | a `let` of the code around a function literal that the literal reads: its value when the host function took the literal |
| **state** | the names a chunk leaves behind — globals, percpu values, tables, functions — which the next chunk compiles against and changes |
| **space** | a part of the state, named by a number the host chooses. A chunk compiles in one, and sees only its names |

---

## 2. A chunk

```rust
global seen: u64                                    // shared: written with one atomic
percpu big: u64                                     // one copy per lane, on a line no other lane writes

fn large(n: u64) -> bool { return n > 4096 }

global sizes = host.later(SIZES, fn(e) {
    if e.x == 0 { return }
    let n = host.read(e.v(1)) else return           // a read that may fail must say what then
    seen += 1
    if large(n) {
        big += 1
    }
})

global odd = host.later(SIZES, fn(e) { return e.x & 1 == 1 })  // one that answers a value
```

A later chunk in the same space works on what this one left, by name:

```rust
return big                                          // summed over every lane
```

```rust
global sizes = host.later(SIZES, fn(e) {            // the same name, assigned again
    seen += 2
})
```

Running the first chunk again, changed or not, is how a host's user updates
what it left: §11 says what each kind of name does when it meets itself.
What the host does with the handle a name held before — keep both, replace
one with the other — is the host's.

```rust
6 * 7                                               // a chunk that is an expression answers it
```

---

## 3. Where code runs

The same function can run in either place. The compiler checks each call
against the place it is compiled for.

| | top level | a function the host runs |
|---|---|---|
| runs | once, at submit | when the host chooses, on any CPU, possibly on many at once |
| in whose thread | the submitting one | the host's |
| may | call any host function marked for top level, read and write any name in the state, return an answer | read its context, read and write names as §7 allows, return a value to the host |
| may not | — | declare a name, read a percpu value, write a name it captured |
| may sleep | when the host says the submit may | never |

A host function says where it may run. Calling one marked for top level
inside a function, or one marked for functions at top level, is a compile
error naming the call.

---

## 4. Functions

```rust
fn add(a: u64, b: u64) -> u64 { return a + b }
host.later(1, fn(e) { … })
```

| | |
|---|---|
| a named function | `fn name(params) -> type { … }`. The chunk's own, visible from its definition to the end of it: a function is not in the state, so a later chunk does not see it. Not by the name of one of the language's own — `starts`, `swap`, `cas`, `u8` … `s64` — which a call by that name reaches first: such a declaration is refused rather than never called |
| a function literal | `fn(params) { … }` |
| its body | a block, for a function with a name and a literal alike: one expression is `{ return e }` |
| a parameter's type | written, except where the literal is passed straight to a host function, which gives its parameter the host's context type |
| what it answers | what its `return`s answer, one type. A function the host runs that answers nothing answers 0 |
| why a literal the host runs writes no type | its types are the host's, not its own: its parameter is the context the host function declares, and what it answers is one word whose meaning the host gives (`1` is drop). Writing them would repeat the host and could only disagree with it, so `fn(e: …)` and `fn(e) -> …` are refused. A function with a name is called from many places: its parameters and result are what each call is checked against, so it writes them |
| a call | to a small function, of no loop and a dozen nodes or fewer, inlined: its body compiled where it is called. To any other, a call: its body compiled once for each program that calls it, laid after that program's body, and entered with `CALL` as the VM's own (`DESIGN.md` §4a). Either way it means the same; the second keeps a function called in many places from being copied into each. A call graph with a cycle is refused, so there is no recursion |
| calls inside calls | at most 8 open at once, a loop the VM runs counted as one while it is open (§11), and their frames share the 512-byte stack: a chunk that passes either is refused at the function or loop that would |
| what a named function sees | its parameters, the chunk's constants, and the state's names and the provider's: not a `let` of the code around the call, and not the context of a function it is called inside — those are a capture, which is the literal's. So the same function called in two places reads the same names in both, and is checked against each place it is called |
| a function as a value | not built (§14): a literal is written where a host function takes it, and a function with a name is only called. It would be held in a `let` and passed to a function or a host function, and not stored in a global or a table: it is a program, not data |
| why a later chunk does not see it | a function's code is copied into each program that calls it, when that program compiles, so a chunk kept in the state as a name to call would hand out versions, not a value: changing it would leave every program already compiled against it running the body it had, and the callbacks a host holds for one event, which come from the chunks its units loaded, would run two bodies under one name with nothing to say so. A global is data — one slot every program names — so it cannot skew that way, and it is how chunks share. What a host wants every chunk to call it writes as a provider function; what one chunk's callbacks share is that chunk's own `fn` |
| a capture | a literal may read a `let` of the code around it, of `u64`, `s64`, `bool` or `handle`: not an array, which §14 leaves open. It reads the value **at the moment the host function took the function**, and may not write it. One literal captures at most eight names, counted the same however its loops compile, so its block fits in 64 bytes |
| how a capture is kept | a value known as the code around it compiles, the name of a loop in a copy of it that is unrolled (§11), is a constant in the literal. Any other is written, as the host function is called, into a block that goes to it beside the program (§10); the program copies the block onto its stack as it starts, so a captured name is read as a `let` is, at an instruction a value each run, and a second for one that finds no register (§11) |

A literal that captured `i` in a loop of three, passed to a host function
each time, is three functions the host holds, each with its own value: the
capture is per call, not per literal. Where the loop is unrolled they are
three programs, `i` a constant in each; where the VM repeats it, one program
and three blocks. A function that needs a value that changes after it was
taken reads a global.

### A literal's `when`

```rust
sys.hook.enter(56, fn(c) when (c.tgid == 1234 || c.tgid == 5678) && s32(c.arg(0)) == -100 {
    let b: u8[32]
    mem.str(c.arg(1), b) else return -13            // the costly part: the body's
    if starts(b, "/data/local/tmp/secret") { return -13 }
    return 0
})
sys.hook.exit(56, fn(c) when c.ret == -2 { return 1 })
```

A literal a host runs with a context may say which runs it is for: after
its parameters and result, `when` and a test of its context. A run whose
context fails the test answers 0 and changes nothing. The test is also data
the host reads (§10): it can skip such a run without starting it, or find,
among many functions on one event, the ones a run is for: `moth_hook_build`
indexes them by the field the most of them test with a clause of `==`, and
`moth_hook_match` reads it once and tests only the functions its value
lists and those with no such clause, in about the time of a few tests
however many there are: about 20 ns for 100 functions and 50 for 1000 on one
machine. Whether it does is the host's, and the function means the same
either way (L14).

| | |
|---|---|
| on what | a literal passed straight to a host function that gives it a context. On a literal it gives none, `when` is refused: there is nothing to test. A named function has none: what it answered when its test failed would be a 0 that a caller wanting a `bool` or a count cannot tell from an answer |
| its shape | tests joined by `&&`, `\|\|` and `!`, in any nesting, as in an `if`. The program tests it whole. The host is given it as clauses joined by `&&`, each one test or tests joined by `\|\|`, as a host can index them: a clause of `==` on one field is a set of keys. The compiler makes them: `a \|\| b && c` is `(a \|\| b) && (a \|\| c)`, and `!` turns each test under it to its opposite, `!(a == 1 && b < 2)` is `a != 1 \|\| b >= 2`. A test written twice is one test; a clause that holds a test and its opposite is dropped, since it always holds, and so is one another clause implies |
| what the host is given | every clause, when they fit in 16 tests, and the host's test then holds exactly when the `when` does. When they do not, as an `\|\|` of several `&&` can make many, as many of the clauses with the fewest tests as fit: a test every context that passes the `when` passes, so the host skips only runs the program would answer 0 for, and the program tests the rest. Parentheses are for grouping only: the test itself, like an `if`'s, takes none |
| a test | a field of the context and a constant, compared by `==` `!=` `<` `<=` `>` `>=`, the field on either side. The field is `c.f`, or `c.f(K)` with a constant index; it may be read through one conversion, `s32(c.f)`, and masked, `c.f & K != 0` — `&` binds tighter than a comparison (§6). Signed or not as §8 says for the same comparison in a body. Or a field of `u8` that takes an index and a string, `c.comm == "bash"`, `c.comm != "sh"` or `starts(c.comm, "ba")`, as a body compares them: the host is given the pieces a body loads, each a test of a word's bytes under a mask, or of a narrower width at the field's end, none of them past the field; `==` is a clause for each, `!=` one clause of them all turned to `!=`. Each counts among the 16 |
| a constant | an integer, a constant of the chunk's or the provider's, or an expression of them that folds. Or a name the literal captured, as it is: `when c.tgid == pid`. Its value is the one the host function took, which the host puts into the test then (§10), and from there the test holds still as one of a constant does. Not an expression of one, `pid + 1`, which a test of the host's cannot hold: a `let` around the literal can, `let p = pid + 1`. Not a global: the host may have read the test before a write the run would see. Not a `let` of the literal's own, whose value comes as the run does |
| not in it | a call. A host function's may fail and costs what the host declared: it is the work a run is for, and it belongs in the body. A named function's body is code the host cannot read. A string a field points at, which only a host function can copy, and which may fail to be: the body's, after the `when` has passed |
| how many | at most 16 tests, counting a test written twice, or its opposite, once |
| cost | the test is the program's first code, and counts toward its cost as any other does |

---

## 5. Lexical

| | |
|---|---|
| comment | `//` to the end of the line, `/* */` not nested |
| a statement ends | at a newline or `;`. Inside `( )` and `[ ]`, and after a binary operator, a newline is not an end |
| integer | decimal, `0x` hex, `'c'`. A literal is `s64` until context narrows it |
| string | `"..."` with `\n \t \\ \" \0 \xNN`, up to 256 bytes. It is compared with a `u8` array, or passed to `starts` |
| keyword | `fn let const global percpu drop if else for in while max break continue return true false when` |

---

## 6. Grammar

Recursive descent, with its depth counted: past 16 nested blocks or 32
nested expressions the chunk is refused. A chain of operators of one
precedence, `a + b - c …` or `a * b / c …`, or of `&&` or of `||`, is not a
nesting: the compiler walks it in a loop, so it may be as long as the compile
arena holds, and each operand nests on its own. Comparisons do not chain:
`a == b == c` is two levels.

```ebnf
chunk     = expr | { stmt }

stmt      = "let" NAME [ ":" type ] "=" expr
          | "const" NAME [ ":" type ] "=" expr
          | "global" NAME ( ":" type [ "=" expr ] | "=" expr )
          | "percpu" NAME ":" type
          | "drop" NAME
          | "fn" NAME "(" params ")" [ "->" type ] block
          | "if" expr block [ "else" ( block | "if" … ) ]
          | "for" NAME [ "," NAME ] "in" ( expr ".." expr "max" count | expr ) block [ "else" block ]
          | "while" expr "max" count block [ "else" block ]
          | "break" | "continue" | "return" [ expr ]
          | expr [ ( "=" | "+=" | "-=" | "|=" | "&=" | "^=" ) expr ]

params    = [ NAME [ ":" type ] { "," NAME [ ":" type ] } ]
block     = "{" { stmt } "}"

expr      = binary operators, loosest first: || && == != in < <= > >= | ^ & << >> + - * / %
            (== != in one level, < … >= the next, and so on), each left to right; no ?:, no ,;
            in takes a list after it, e in [a, b]
unary     = ( "-" | "!" | "~" ) unary | postfix
postfix   = primary { "." NAME | "(" [ exprs ] ")" | "[" exprs "]" } [ "else" alt ]
alt       = unary | "return" [ expr ] | "break" | "continue" | block
primary   = INT | STRING | "true" | "false" | NAME
          | "(" expr ")" | "[" exprs "]"
          | "fn" "(" params ")" [ "->" type ] [ "when" expr ] block

width     = "u8" | "u16" | "u32" | "u64" | "s8" | "s16" | "s32" | "s64"
type      = width | "bool" | "handle" | width "[" count "]"
          | "map" "[" type { "," type } "]" type "max" count
count     = INT | NAME          the name a constant's
```

The order is C's but for `&`, `^` and `|`, which C puts below the
comparisons and moth puts above them, as Rust and Go do: `x & 1 == 1` is
`(x & 1) == 1`, and `when c.flags & O_CREAT != 0` needs no parentheses. C's
reading would put a comparison under `&`, `^` or `|`, which moth refuses
(§8: a `bool` is not an integer), so the order changes what compiles and
never what a chunk that compiles means.

An expression statement followed by an assignment operator must be a name or
an index. `else` takes a unary, so `a + f(x) else 0` is `a + (f(x) else 0)`,
and it may follow only a call that can fail.

---

## 7. Storage

Where a value lives is how it is written, and it is the whole of the
concurrency model.

| Written as | Lives | Written by | Costs a run | Cannot do |
|---|---|---|---|---|
| `let x` | its block: one run's stack | the code it is in | nothing | outlive its block; be written by a function that captured it |
| `percpu x: u64` | one copy per lane, in the state | a function, by `+=` and `-=` on the copy of the lane it runs on | one atomic on a line no other lane writes; a load and a store in a state whose lanes the host owns | be read in a function; be assigned |
| `percpu h: u64[N]` | N slots per lane, one after another | the same, `h[i] += e` | the index's test and what `percpu x` costs | the same; be named but by an element |
| `percpu m: map[k] u64 max N` | one table per lane | the same, `m[k] += e` | a lookup and what `percpu x` costs | the same |
| `global x: u64` | one copy, in the state | top level; a function **only** by `+= -= \|= &= ^=`, `swap`, `cas`, and by `=` where it does not also read `x` | one atomic | read `x` and set it with `=` in one function: refused, with `+=`, `swap` and `cas` as the hint |
| `global a: u64[N]` | N slots, one after another | each element as a global is: `a[i] += e`, and `a[i] = e` where the function does not read `a` | the index's test and one atomic | be named but by an element; be given to `swap` or `cas` |
| `global m: map[k] v max N` | one table, in the state | any CPU, the value as a global is | a lookup that may insert | delete in a function |

The two of a `map` are not built (§14).

**A function that writes no global writes no line another CPU writes.** The
compiler knows which function writes which name, and reports it.

A `const` holds no place at all: `const N = 16` at top level is a name for
a value worked out as the chunk compiles, an integer, `true` or `false`, or
an expression of integers and constants, a condition included:
`const LOUD = LEVEL > 2 && !QUIET`. Each part of a condition is a constant
too, one that another part decides included. Its type is the value's unless
it says one, `const TOP: u64 = -1`. It goes wherever the value does and
compiles as it: in a `when`, where a `let` would be a capture; as a loop's
`max`; as an array's `N`, `global h: u64[N]`. It is the chunk's own, as a
named function is: seen from where it is declared to the end of the chunk,
named functions included, and not in the state, so a later chunk writes it
again. It shares one namespace with the chunk's functions, the state's
names and the provider's constants, and is refused by the name of any of
them.

A name means what the first of these that has it says, in the order they
nest: the context of the function the host runs; a `let` of the code it is
in; a `let` of the code around a literal, which is a capture; a name of the
state; a constant, the chunk's or the provider's. So a `let` hides a global
of its name from the code inside it, function literals included: there
`x += 1` is a write of the captured `let`, refused, and not an add to the
global. A name means the same however it is used — read, assigned, given to
`swap`, `cas` or `starts`, or with a dot after it, which reads a field of
the context where the name means the context and is refused where it means
anything else. A name of the provider's may hold a dot, and that is not a
name with a dot after it but one name, which §10 says how the compiler
reads. A named function's code is its own: its parameters, then the state,
wherever it is called (§4).

A `let` is 8 bytes of the 512 a run's stack has, or an array's rounded up
to 8, and a block gives back what it took: its names are out of scope after
it, so nothing can reach the bytes. So what a program needs is its deepest
path and not its longest — two arms of an `if` cost the larger, blocks one
after another cost the largest, and the copies of an unrolled loop cost one
of them; a loop the VM repeats has its lets in the same frame, below the
code around it. It is counted so wherever a `let` then lies: a function a
host function takes has those that fit in registers (§11). A chunk is
refused, naming the `let`, when a path of it asks for more than 512 bytes
at once.

Two built-ins change a global in one step, wherever they run:

| Call | Does, in one atomic | Answers | For |
|---|---|---|---|
| `swap(g, v)` | stores `v` | what `g` held | take a value and clear it: `let n = swap(seen, 0)` |
| `cas(g, old, new)` | stores `new` if `g` holds `old` | `bool`: whether it stored | the first write wins: `if cas(owner, 0, id) { … }`; a change only if no other came between: `let t = g; if t > 100 { cas(g, t, 0) }` |

Their first argument is a global, by name: not a `let`, and not a percpu
value, which only adds.

**Each write is whole, and nothing longer is.** What a function does to a
global in two steps, another CPU can come between:

| Written in a function | What can happen | Instead |
|---|---|---|
| `if g < N { g += 1 }` | CPUs that test at once all pass, and `g` ends past `N`: a soft bound | `let t = g; if t < N && cas(g, t, t + 1) { … }`: exact, and a CPU that loses the race does nothing |
| `sum += v` and `n += 1` | top level reads one changed and the other not yet | read the pair as close, not exact |
| `g = v` in two functions | the store that lands last wins | — |
| `data = v; ready = 1` | a CPU that reads `ready` as 1 may still read `data` as it was: writes to two globals, and reads of two, are seen in either order | `data = v; swap(ready, 1)`, and `if swap(ready, 0) == 1 { … data … }`: who takes the 1 reads what was written before it |
| `let t = g` | the value at that instant; the next instruction may see another | — |

At top level the same holds against every function running meanwhile:
`let t = g; g = t * 2` loses each add that lands between its read and its
store. A top level that sets a global functions add to is a reset, and the
adds around it land on either side.

The largest value seen, a longest wait or a largest packet, is a global and
a `cas` tried again while another CPU comes between:

```rust
global slowest: u64

fn keep_max(v: u64) {
    let t = slowest
    while t < v max 8 {
        if cas(slowest, t, v) { return }
        t = slowest
    }
}

sys.on_exit(fn(e) { keep_max(e.ns) })
```

A later chunk takes it and starts again with `return swap(slowest, 0)`: a
value given meanwhile counts before the swap or after it. A value that is
not the largest only reads the global, whose line then stays in every CPU's
cache, so it costs about what a copy for each lane would: four threads took
10 ns a run either way, with values in no order. One is given up only after 8
tries that each lost to a larger value or to a swap, and an `else` on the
loop counts it: with four threads and nearly every value the largest yet,
none of 4 million was, and 60 to 207 were at 4 tries. The 8 are what the
function's cost counts, about 90 steps here, where most runs take 10.

**A percpu value is a copy per lane, each on a line of its own.** A
*lane* is an index the host names in `moth_input.lane` as it starts a run, and a
lane past the copies the host asked for ends the run before its first
instruction. `percpu` is the kernel's name for such a value, and says what
it is for, a line each CPU writes alone: moth knows the lane and not the
CPU, and the host maps one to a CPU or to what stands for one. A percpu
add is one atomic, relaxed (`DESIGN.md` §3), an element of a percpu
array's too, so two runs may hold one lane at once and
no add is lost however the host picks the lane — the CPU, under a hook that
may nest; `sched_getcpu()` or `GetCurrentProcessorNumberEx()` on a thread
that may be preempted or moved mid-run; a worker's index; a hash of the
thread. What a percpu value saves is not the atomic but the sharing: a
global every CPU adds to moves its line from CPU to CPU on each add, and a
lane's copy stays in the cache of the CPU that writes it, so the lane the
host picks decides only how often two CPUs write one line. In the
interpreter the atomic costs no more than the load, the add and the store
it stands for, which are three instructions where it is one: four adds in
about 70 ns where the three would take 87 on one machine (`make bench`,
`adds` and `owned`), and a sixth less on each core of an arm64 phone, a
Cortex-X3, A715 and A510, with LSE or without.

A host that holds each lane alone for the length of a run may make its
state with `MOTH_LANES_OWNED`, and every chunk compiled against it adds
plainly, a load and a store; two runs on one lane at once can then lose an
add, though never write outside the state. What has to be the run's alone
is the lane, not the processor:

| The host | A lane that is one run's at a time |
|---|---|
| a kernel, hooks in one context | the CPU, with preemption off for the run |
| a kernel, hooks in task context and under an interrupt | the CPU and the context's level, `cpu * 4 + level`, with four times the copies; or a count per CPU of runs inside, and a nested hook that finds one not run, and counted |
| a process, its own workers | the worker's index, the copies as many as the workers |
| a process, hooks on threads it does not own | none it can name: a thread may be preempted, moved and run another hook from a signal handler mid-run |

Whether the lanes are owned changes nothing else: a percpu value is still
only added to, in a function, and read summed at top level, or as its lane's
copy with `lane(x)` in a function.

**An array in the state is N names in one.** `global a: u64[N]` and
`percpu h: u64[N]` take N slots one after another, `u64` or `s64` with 1 ≤ N
< 65536, every element 0 when the name enters the state; an initializer is
refused, and so is a narrower width, which a slot of 8 bytes would hold
whole anyway. Each element is written and read as the name would be if it
were one value, so a histogram is `h[bucket] += 1` in a function and
`for i in 0..N max N { t += h[i] }` at top level. An index is a constant,
which a load proves and an out-of-range one is refused, or a value tested
as it runs, which ends the run with `MOTH_LANG_RANGE` past the last
element, as `a[i]` of a `let` does. Declared again, an array keeps its
values only with the same element and N; any other is another type. The
host reads element `e` of the i-th name with `moth_state_elem`, and
`moth_state_name` gives N as `count` and element 0 as `value`.

At top level, `x` reads a percpu value summed over every lane: each copy
read whole, one after another, while functions may still be adding. The sum
is a moment's, as a host's own read is; it costs a run as many steps as the
state has lanes. Inside a function, `x` alone is refused: `lane(x)`, or
`lane(h[i])` for an element, reads this lane's copy, one load, what the runs
on this lane have added — a budget for each lane, `if lane(n) < 100 { n += 1
… }`, or a lane's own sequence. Another run on the lane may add as it reads,
and it sees the copy before the add or after; with the lanes owned none
can. At top level `lane` is refused, since a top level runs on no lane of
its own. `return m` answers a percpu table merged. `for k, v in m` walks a table at top
level, bounded by its `max`.

A key is a tuple of integers, `bool` and `u8[N]` with N ≤ 64, at most 128
bytes. A table declared without `max` holds 1024 keys.

A full table turns an insert away and counts it, in a count the host reads
for each table.

---

## 8. Values

| Type | Is |
|---|---|
| `s64`, `u64` | what arithmetic is done in. Wraps |
| `u8` … `s32` | a width at a store. A load widens, signed or not as declared |
| `bool` | `true`, `false`. `if n` is refused; `if n != 0` is not |
| `handle` | what a host function answers to name what it made. Compared with `==`; nothing else is done to it in the language |
| `w[N]` | an array of N elements of width `w`, at most 256 bytes of them: `let a: u64[8]`, on one run's stack, zeros where it is declared. `a[i]` reads one and `a[i] = e` writes one, with `+=` and the rest; a store keeps the low bits of `w` and a load widens, signed as `w` is, so `s8[N]` holds −128 and reads it back. An index is an integer, and reading one the array does not hold ends the run. Its count is its length: `for x in a` walks it, the count the bound (§11). A host function takes one by name, a `u8[N]`, or an `s64[N]` or `u64[N]` (§9). A `u8[N]` is the one a string takes: `let b: u8[N] = "s"` and `b = "s"` fill it with `s` and a zero for every byte of it `s` leaves, so what it held is gone; `b == "s"` holds when `b` is `s` and then a 0, or `s` fills `b`; `starts(b, "s")` when `b` begins with `s`. A string longer than N is refused, and so is a value that is not a string, which only a host function writes |
| `[a, b, c]` | a list: one value or more, at most 256, each evaluated in order. `let a: w[N] = [a, b]` and `a = [a, b]` fill an array with them, each kept to `w`, and a zero for every element past them, so nothing of what it held is left; a list longer than N is refused, and so is one assigned to an array it reads, which it changes as it runs. `let a = [a, b, c]` is an array of as many, at most 32, of `s64` when every value is one and of `u64` if not. Constants cost what zeros do, a store each 8 bytes or two of 4; any other value is a store of its own. `for x in [a, b]` walks one (§11); `e in [a, b, c]` is `e == a \|\| e == b \|\| e == c` with `e` worked out once, each value tested in order until one is `e`, so a `when` gives the host the tests the `\|\|` would; a list is indexed once it fills an array |

`u8(e)` … `s64(e)` convert: keep the low bits of the width, then extend, with
the sign for `s*`. A host field declared `u64` that carries a 32-bit `int`
in the low half of 64 bits reads `-100` as `0xffffff9c`, so `s32(e.v(0)) ==
-100` is the comparison that holds; one declared `s32` reads `-100` (§10). A mask does not do it: `e.v(0) & 0xffffffff` is
still `0xffffff9c`.

`log2(e)` is the place of the highest bit of `e` that is 1, read as
unsigned, a `u64`: `log2(1)` is 0, `log2(1000)` is 9, `log2(-1)` is 63. `log2(0)`
is 0, as `log2(1)` is, so the first bucket of a power-of-two histogram,
`h[log2(ns)] += 1` with `h: u64[64]`, counts both. A constant folds; any other
value takes twenty instructions, a binary search over its bits, and a run
takes no more than twenty steps of them.

Signedness follows C: a comparison or a shift is unsigned when either side is.

| Operation | Answers |
|---|---|
| `x / 0`, `x % 0` | a fault: the run ends, and the host is told `div0`. The ISA's 0 is not used, because 0 would be an answer. A constant 0 is refused where it is written instead, unless it is a constant only in a copy of an unrolled loop (§11): that copy faults when it runs, as the loop the VM repeats would; a test that steps over it keeps the run from it |
| `a[i]` with `i` past the last element, or `e.f(i)` past an indexed field's count | a fault, `range`. The index is read as unsigned, so a negative one is past it too. A constant one is refused where it is written instead, unless it is a constant only in a copy of an unrolled loop: as with `div0`, that copy faults when it runs |
| overflow | wraps |
| a shift by 64 or more | masked to 63 |

A fault ends one run. What it stored before stays stored. What the host
does next — run the function again, count, stop running it — is the host's.
It reads which fault it was, and where, in the run's `moth_result`: `lang`,
and `line` and `col` of the operation, as a refusal there
would give them, the same however its loop compiles. One in a function with
a name is placed in the function's body, wherever it was called from. The
run pays nothing for this: the places are kept with the chunk, and read
only after a fault.

---

## 9. Failing

Two kinds, and which one is not the host's taste.

| | When | Written | In a function | At top level |
|---|---|---|---|---|
| **a fallible call** | the question was well formed and the answer is a fact about what it asked of: an address not mapped | `f(…) else …`, required | the `else` runs | the `else` runs |
| **a refusal** | the call cannot be made here: something already taken, a file that will not open | nothing | cannot happen: what a function calls is checked at compile time | the chunk ends, and its answer is the refusal |

```rust
let p = host.read(e.v(1)) else return
let n = host.read(base + 8) else 0
let s = host.read(u) else { lost += 1; return }
```

| `else` | Does |
|---|---|
| `else <unary>` | the value to use instead, of the same type. Not for a call that answers nothing |
| `else return`, `else break`, `else continue` | leave. `break` and `continue` wait for a loop |
| `else { … }` | a block that must leave: its last statement is a `return`, or an `if` whose every branch ends in one. Refused at its `{` otherwise. `err` inside it is the error the host gave, an `s64` |

A block that does something and then goes on with a value is not built: `let
n = f(x) else -1` and a test of `n` after it is the way, where -1 is never an
answer.

A host function that takes `u8[N]` gets its address and N in two registers,
and writes at most N elements. One that fills it with a string writes a 0
after it when there is room, so `==` sees where it ends.

One that takes `s64[N]` gets the same two, and reads and writes at most N
elements, so a call carries as many numbers as the host's side of it takes,
up to 32, in the registers of two:

```rust
let a = [e.x, 2, -3]
let r = obj.call(o, m, a) else return
```

A `u64[N]` goes there too, as a `u64` goes where a host function takes an
`s64`: a list is one unless its every value is an `s64`. A list goes by the
name of the `let` it fills, and holds integers, not a `bool` or a `handle`.
Where a call may leave the array out, one that does gives address 0 and
count 0, which no array has.

The host marks a function that can fail. Its helper takes, after its
parameters, the address of 8 bytes that hold 0, and writes a nonzero error
there when it has no answer; so its parameters take at most 4 registers,
an array or a function two.

**A compile error runs nothing.** A top level that is refused part way has
run what came before the refusal; what a host function did in that part,
the host undoes or keeps.

---

## 10. The provider

The language owns §4 to §9. Every other name is the host's, looked up in its
provider when the chunk is compiled.

| The provider declares | Each with | So the compiler can |
|---|---|---|
| **host functions** | one `moth_hostfn` each: name, which may hold dots; its C function; parameter types (`MOTH_V_` values, or `MOTH_P_FN`, `MOTH_P_U8_ARRAY` and `MOTH_P_S64_ARRAY`) and a result type; how many trailing parameters a call may leave out, `nopt`, each then 0 in every register it takes; cost; and flags: where it may be called, `MOTH_AT_TOP` and `MOTH_AT_FN`, and whether it may have no answer, `MOTH_FAILS`. moth numbers their helpers | type-check `host.later(1, fn(e) {…})`, demand `else`, refuse a call in the wrong place |
| **context types** | the fields of the record a function it takes is run with: name, offset, type, and a count for an indexed one. A field's type is its width and sign, `MOTH_W_U8` … `MOTH_W_U64` and `MOTH_W_S8` … `MOTH_W_S64`, and whether it is stored big-endian, `MOTH_BE` | compile `e.x`, `e.v(1)` and `e.v(i)`; refuse `e.z` |
| **constants** | name, value | `SIZES`, `EFAULT` |

**A host function's name is one name, dots and all.** There is no library
and no module: nothing is named `host` for `later` to be inside, and `return
host` is no such name. The provider writes the name as text, `host.later` or
`a.b.c`, and the compiler matches the whole of it. So a dot does two
unrelated things, told apart by what the name before it means: where that
name is the context of the function the host runs, `e.x` loads a field;
where it is not, the whole of `a.b` is a host function's name. A `let` or a
global named `host` therefore neither hides `host.read` nor is reached by
it, and a dot after a name the chunk does have, `a.x` on a `let`, is refused
as a host function that is not called — which is also what a host function
named without being called is, since it is not a value. A constant's name
holds no dot.

A field is read as the host's record holds it, so the host passes its own
struct and copies nothing: `e.f` loads the field's width at its offset, at
any alignment, and widens it to `u64`, or to `s64` with its sign for an
`s*` field; a big-endian one, a port in a packet header, is turned into the
number it holds as it is read. An indexed field's elements lie a width
apart. One of `u8`, a name the record carries such as a task's `comm[16]`,
is also its bytes read whole: `e.comm == "bash"` holds when they are the
string and then a 0, unless the string fills them, and `starts(e.comm,
"ba")` when they begin with it, as for a `let b: u8[N]`. A word that would
end past the field is read where the field ends, and fewer than eight bytes
four, two and one, so no load lands past it. A field that does not lie
inside its record's size, every element of it, is refused where it is read:
the host declared it wrong.

A host function that takes a function gets two registers for it: the index
of the program it compiled to, and the address of the block of what it
captured (§4), or 0 for a function that captured nothing a constant could
not stand for. The block lies on the stack of the code that made the call,
so it lives as long as the call: a host that keeps the function keeps it
then, with `moth_fn_keep`, which copies the block. The host runs it when it
chooses, with `moth_fn_run`: its context, which the program finds in `r1`,
the copy of the block, in `r2`, and what it answers, from `r0`.

```c
typedef struct moth_fn moth_fn;

/* Keeps the function a host function was handed, in the run `x` of its
   chunk: `prog` and `cap` as it was handed them. -1 for a program that is
   not a function of that chunk, a block missing or there for none, or no
   memory. It lives until moth_fn_free, which comes before moth_chunk_free. */
int moth_fn_keep(moth_fn **out, const moth_exec *x, uint64_t prog, uint64_t cap, const moth_alloc *a);

typedef struct moth_input {
    const void *ctx;            /* its context: r1 */
    uint32_t lane;              /* which lane's percpu values it adds to */
    void *user;                 /* what the host's functions find in x->user */
} moth_input;

/* Runs it: 0, or -fault; how it ended in *r. */
int moth_fn_run(const moth_fn *f, const moth_input *in, moth_result *r);
moth_type moth_fn_result(const moth_fn *f);             /* VOID when it answers nothing */
uint64_t moth_fn_cost(const moth_fn *f);                /* the most steps a run of it may take */
void moth_fn_free(moth_fn *f, const moth_alloc *a);
```

A literal's `when` (§4) reaches the host as tests on the context, in the
order they are written:

```c
#define MOTH_EQ     0
#define MOTH_NE     1
#define MOTH_LT     2
#define MOTH_LE     3
#define MOTH_GT     4
#define MOTH_GE     5
#define MOTH_SIGNED 0x10    /* or'd into cmp: the comparison is signed */
#define MOTH_OR     0x20    /* or'd into cmp: this test or the next one, in one clause */
#define MOTH_CAP    0x40    /* or'd into cmp: k is where the value lies in the block, not the value */

typedef struct moth_test {
    uint16_t off;           /* where the field, or its element, lies in the context */
    uint8_t type;           /* the field's: MOTH_W_U8 … MOTH_W_S64, | MOTH_BE */
    uint8_t conv;           /* 0, or the conversion it is read through: MOTH_W_U8 … MOTH_W_S64 */
    uint8_t cmp;            /* MOTH_EQ … MOTH_GE, | MOTH_SIGNED, | MOTH_OR, | MOTH_CAP */
    uint64_t mask;          /* and'd with the value before it is compared; ~0 for none */
    uint64_t k;             /* what it is compared with */
} moth_test;

/* The tests of its `when`, *n of them: 0, and *n 0, for one without. */
const moth_test *moth_fn_when(const moth_fn *f, uint32_t *n);

/* 1 when the context passes them: every clause, and in a clause one test. */
int moth_when_pass(const moth_test *t, uint32_t n, const void *ctx);
```

A test reads the field as the body would (its width, sign and order), keeps
the conversion's low bits and extends them as it says, ands the mask, and
compares with `k`. A test that compares with a captured name is given the
value the function took when `moth_fn_keep` keeps it, and is then one of a
constant. A test that holds `MOTH_CAP`, which none `moth_fn_when` gives does,
passes every context, in `moth_when_pass` and in `moth_hook`.

| The host | |
|---|---|
| may | skip a run whose context fails the tests, and take it as one that answered 0. It may find those runs any way: all of them with `moth_when_pass`; only a clause it can index, such as a set of `tgid`s, leaving the rest to the run; or none, so that every run tests itself |
| may not | skip a run whose context passes them, or change the context between testing it and running |

A host fills the context before a run, and a field that costs it a lookup
is paid on every run of every function it keeps unless it knows which
functions read it. The compiler says:

```c
/* Every field of its context the function may read, bit i for fields[i] of
   the moth_ctx_type its host function declared, and bit 63 for fields[63]
   and every one after it: its body's and its when's, the clauses
   moth_fn_when does not give included. 0 for one that takes no context. */
uint64_t moth_fn_reads(const moth_fn *f);
```

| | |
|---|---|
| may | name a field no run reaches: a read in a branch not taken, or in code a constant leaves dead. So the mask of one chunk may differ as its loops compile, unrolled copies folding away what a loop the VM repeats keeps; it is not part of what the chunk means (L12), and each mask is a bound on its own program (L18) |
| may not | leave out a field any run of the function can read. A field read by an element whose index is known only as it runs, `e.v(i)`, is named whole, and so is one of `u8` compared with a string |
| the host's | what a host function the run calls reads of `x->ctx`: the mask is what the program reads |

So a host fills the fields of the tests `moth_fn_when` gives, tests them,
and fills the rest of `moth_fn_reads` only for a run it starts: a field
only the body reads costs nothing on a run the `when` skips, and one no
function reads, nothing at all.

**A function runs in another address space than the one that compiled it.**
A host whose compiler is in one place, a kernel, and whose functions also run
in another, a process, needs no compiler in the second: it links `vm.c`,
`load.c`, `map.c`, `state.c`, `fn.c`, `image.c` and `when.c` there, about a
third of the library. The unit that crosses is the function a host kept, not
the chunk: the values it captured
are known once the top level has run, and only the side that compiled the
chunk runs that.

```c
/* The function into `out`: the bytes it takes, written only where they are at
   most `room`; or 0 for one that takes 4 GB. */
uint32_t moth_fn_pack(const moth_fn *f, void *out, uint32_t room);

/* The function those bytes are, to run on `s`: 0, or -1 and why in *e. */
int moth_fn_unpack(moth_fn **out, const moth_state *s, const void *image, uint32_t len,
                   const moth_lang_limits *lim, const moth_alloc *a, moth_lang_error *e);
```

| What the function is | Crosses as |
|---|---|
| its program | the instructions as the load is given them, which hold no address; loaded again on the other side, against that side's limits and costs |
| what it captured, its `when`, what it answers and the fields it reads | themselves, each test of the `when` bound again there to what it captured |
| a function it hands to a host function, and one that hands on | its program and all it has but a block, under the index the chunk gave it, which is what the instructions of the one that hands it on hold. A run fills its block as it hands it on, there as here, and `moth_fn_keep` finds it by that index and keeps it |
| the places of its faults | themselves, so a run there names the line and column here |
| a host function it calls | its name, parameters, result and `MOTH_FAILS`. The other side's provider is searched for the name, needs `MOTH_AT_FN` on it, and refuses one that differs, or that gives a function it takes a context of another size. It holds what the functions it runs call, in any order, and no more |
| a value of the state | its slot. The two sides' states are made with the same `globals`, `percpu` and `lanes`, over one memory (§11) |
| a plain percpu add, which `MOTH_LANES_OWNED` compiles to | refused by a state whose host does not own its lanes: there it could lose an add (L17) |

| The hosts | |
|---|---|
| keep | the chunk, on the side that compiled it, until the other side has freed every function of it, those kept in a run there among them: the chunk holds their slots |
| free | on the side that runs, a function and those kept in its runs in any order: what they share goes with the last |
| agree on | the context's record, which nothing here checks but by its size; and the build of moth, which the bytes name a version of |
| trust | the bytes, as they do the compiler. A run stays inside its regions whatever they are, but a program hands its host functions what it computes, and one that takes an address, an array's or where to put an error, writes there, or, as `moth_fn_keep` does the block, reads there |

So the host function that hooks a callback may be one only the other side
holds. The chunk's top level hands the host one function, which crosses; a
run of it there calls the hook, with the callbacks as literals of its body.
The compiling side's provider declares the hook too, by its name and what it
takes, for the chunk to compile against, and never calls it.

---

## 11. Compiling, and the state

| | |
|---|---|
| input | text, of a length the host bounds |
| memory | one arena for the compile, freed when it ends; programs allocated when the chunk is built; the state's tables when the host makes it. Nothing is allocated while a function runs |
| recursion | the parser's depth, counted — §6; and the stack below the compiler, if the host bounds it |
| output | one program for the top level, and one per function a host function takes |
| loops | the VM has no backward jump, so `max` (1 to 32767) is not a hint but what lets a loop be written. A loop whose `max` times its size, in nodes, is 256 or less is unrolled. Its `max` counts as the span of a range when that is fewer and both ends are integers or constants by name, not other names or sums; its size counts a loop inside it as that loop compiles, its body once if the VM repeats it and once a copy if it unrolls, so loops nested deep unroll only as far as their copies stay few: a range of two constants costs no test and gives each copy its name as a constant, so `a[i]` in it is proved and folds; one that ends at a value is tested once a copy. Any other is compiled once, where it stands, between a `LOOP` and a `NEXT` that the VM runs up to `max` times (`DESIGN.md` §4b): its name is then a value, a pass takes about 3 ns on one machine that a copy does not, and an index by it is checked when it runs. Either way it means the same, `break`, `continue`, `return` and `else` included. A loop of either kind counts toward what a run may take: a program whose longest run passes `moth_lang_limits`' `cost`, 2²⁰ steps unless the host says, is refused, and so is an unrolled loop whose copies pass the instructions a program may have |
| a walk | `for x in a` walks the elements of `a` in order, `a`'s count its bound: `x` is `a[i]` as it is when pass `i` starts, read and not assigned. A write to `a[i]` in that pass leaves `x` as it was; one to a later element is what `x` is when that element's pass comes. Nothing copies the array. `a` is a `let`'s array, an array of the state, a field of the context that takes an index, `e.v`, or a list, and it has no `max`. A list, `for x in [a, b, c]`, is worked out once, its values in order, before the first pass, and `x` is each in turn, an `s64` when every value is one and a `u64` if not: unrolled, a value that is a constant is one in its copy, so `h[x]` there is proved and folds; repeated by the VM, the values are kept on the stack, 8 bytes each, as an array is. It compiles as `for i in 0..N max N` would, with `x = a[i]` at the start of each pass: unrolled, each copy reads at a constant offset; repeated by the VM, its index is never past the count, so the read is not tested. Its `else`, which the count and not a bound ends, never runs. Two names, `for i, x in a`, are not built |
| made shorter | a function a host function takes, once it is laid out: each `let` that fits is in a register and not on the stack, a constant is in the instruction that uses it, and what then does nothing is left out. A call keeps four, `r6` to `r9`, and `r6` is the context while it is read again, so three or four values live over one in a register; what finds none stays on the stack. It ends as it did, faults where it did, writes what it wrote in the same order, and takes no more steps (L20). It is that program the VM is given and whose cost a host reads; the instructions, the registers and the stack a chunk may take are counted before. It takes about 45 bytes an instruction from the host's allocator, and most of the time of a compile: 6 µs of 8 for a callback of 28 instructions on one machine, 15 ms of 17 for one of 32,000. The top level runs once, and is left as it is |
| a loop's `else` | runs when the loop used up its `max` with its test still true: that is the loss a bound can cause, and the `else` is where a chunk counts it. A loop its range or its condition ended, or that left by `break`, steps over it. It is compiled either way |
| cost | the VM's, per program: the longest path, a call at its declared cost. A host reads a function's with `moth_fn_cost`, before it runs, and may refuse one above a ceiling where it is handed it |
| failure | `line:col: what`, and nothing run |

The state is the symbol table later chunks compile against: each global's
name, type and table, and each percpu value. A named function is not in it
— §4 says why. It is cut into spaces:

| | |
|---|---|
| a space | the host's number. A chunk compiles in one, sees the names of that space, and declares into it |
| two spaces | share no name. `n` in one and `n` in another are two values, of any types |
| a chunk again, in its space | a new version: it meets the names it left, as the next table says |
| forgetting a space | the host's. Every name of it is gone; a chunk in it starts from none |

A host gives each unit it lets a user load and unload a space of its own,
so two units that pick one name do not share a value by accident. Reading
another space's names is not built.

A chunk changes its space by meeting its own names again:

| A chunk writes, for a name its space has | The state |
|---|---|
| `global x: T`, the same `T` | keeps `x` and its value. A counter survives a rerun |
| `global x: T = e` | keeps `x`, assigns `e` |
| `percpu x: T`, the same `T` | keeps `x` and every lane's copy |
| `fn f` again | replaces `f` for code compiled from then on. A program a host already holds runs what it was compiled with |
| any name with another type | refused, naming it |
| `drop x`, not built (§14) | removes `x`. A table is freed once the host says no run is inside it |

A name only the space has, which the chunk does not mention, is left alone.

**Where the state lives.** A program names each value by its slot in a
table, which stays the value's while a program can reach it:

| | |
|---|---|
| one state | the host makes it, and compiles every chunk against it. A name in it is visible to every later chunk of its space |
| globals | one table of 8-byte slots, its size fixed when the state is made |
| percpu values | one table of 8-byte slots for each lane, sized the same way |
| the tables' memory | the allocator's, or the host's: `tables` in the config, `moth_state_tables` bytes on a line of 64, 0 before the first state over it, neither cleared nor freed by moth. Two states over it hold one set of values, each at its own address: one is compiled against, which alone gives out slots, and the other runs what was (§10) |
| a full table | its slots are each given once, in order; past the last, a slot nothing holds goes to a new name, at 0 on every lane, and an array of N gets the first N one after another that nothing holds. The chunk that declares one name more than that is refused, naming it: an array is refused where the free slots are enough but not one after another |
| what holds a slot | the name that has it, and each chunk whose programs name it, one each while the chunk lives. A program names the slot, so a name forgotten while a chunk that named it is held keeps its slot for that chunk, which may still write it |
| a chunk that compiles | its new names enter the state, each with a slot of its own, before its top level runs |
| a chunk refused | no name of it enters the state, and it takes no slot |
| a function rerun | a new program for the same name reads and writes the same slots, so a counter goes on from where the old one left it |
| a top level that faults | what ran stays: its new names, and what it stored. A function it handed the host may already hold their slots |
| `drop x`, forgetting a space | forgets the names. Each slot goes to another name once the last chunk that named it is freed: a name's life and its slot's are not the same. A host that unloads a unit frees its chunks and forgets its space, in either order, and the unit's slots are free when both are done |
| who may free a chunk, and when | any thread, at the same time as a compile or a forget, once no run is inside it: freeing a chunk lets go of its slots with one atomic each and touches nothing else of the state. The compile that gives a slot again clears it then, and the host's wait for the last run, which freeing the chunk's code needs anyway, puts what those runs stored before the clear. No lock, and nothing on the path of a run |
| emptying the state | the host's, when no program of it can run: it frees the state and makes another |

A `let` at top level belongs to its chunk, and a named function too: the
state holds values, which every program reads through one slot, and not code,
which each program compiled against it holds a copy of. So two chunks of one
space may each have a `fn` of the same name, and a chunk unloaded takes its
functions with it.

---

## 12. What the VM needs that it does not have

| | For | Kind |
|---|---|---|
| a hash table, per lane | `percpu m: map[…]` | a map type, and helpers moth provides: find, find or insert |
| a hash table, shared, insert-only from a function, slots claimed by compare-and-swap | `global m: map[…]` | a map type, and the same helpers |
| freeing a program or a table once no run is inside it | a replaced function, `drop` of a table | the host's: a count of runs inside each, or a grace period. moth frees; it cannot know when |
| the compiler and the state | everything above | new |

A hash table's helpers take its index as an argument and answer a pointer
into its data, which the run's checks already accept. That is a second way to
name a map, and `DESIGN.md` §4 says there is one: it changes with the first
hash table.

Which is why `map` is specified above and not built, and is not next either.
The helpers are the table: `m[k] += e` is not code the compiler lays down but
a call, so the question the table asks is not how to compile it, it is who
writes the hash — moth, or the host. The host is in the better place. It
writes C with an allocator, and whatever its platform gives it to free a
table nobody is reading; moth has none of that at run time, and the row
above admits it cannot know when freeing one is safe. A provider can hand a
chunk a table today, with a host function for each thing done to it, and a
function literal for walking it — the host runs the program once per entry,
as it already does for one it was given to run later. What a provider cannot
hand over is the one thing the language would really add: a chunk declaring
keyed storage of its own, with its own key, without the host knowing in
advance that this table should exist.

---

## 13. Invariants the language is meant to keep

| # | Invariant | Would be shown by |
|---|---|---|
| L1 | A chunk that compiles runs every program to its end or to a fault the language names, which its `moth_result` places in its text | fuzzing the compiler's output through the VM |
| L2 | A compile error runs nothing and changes no state | a chunk refused on its last line: no name of it in the state |
| L3 | A function that writes no global writes no line another CPU writes | what it can write: the context and the block are read only, which the load proves (`DESIGN.md` §3); the stack is `moth_run`'s own, on the thread that runs it; and its lane's copy of each percpu value starts on a line of its own whatever the host's allocator aligns to (`test_map_lines` in `test/test.c`). `make fuzz-lang`, which runs each function on one lane and then another and fails if any line of another lane's copies changed |
| L4 | A fallible call without `else` does not compile | each host function that may fail, called bare |
| L5 | A call that cannot run where it is written does not compile | a top-level host function inside a function, a field the context does not have |
| L6 | A capture is the value at the call that took it, and no function writes one | `test_capture` in `test/lang.c`: one literal in a loop of three, unrolled and repeated by the VM, each function reading its own value; a write of a captured name, refused. `make fuzz-lang`, whose host keeps each function it takes with its block and runs it, and compares them across the ways a chunk compiles in the order they were taken, however many programs each way made |
| L8 | The compiler is bounded in depth and memory, whatever the text | nested input past the limits, refused with the state intact |
| L9 | A percpu value summed at top level is the sum of every add made to it | `test_lane_sum` in `test/lang.c`: threads adding on every lane at once, two on each by atomics and one on each where the host owns its lanes, while the top level reads the sum; each read at least the adds of the runs ended before it and at most those of the runs started by its end, none less than the one before, and the last the count the host kept |
| L11 | Nothing a `drop` frees is still inside a run | drop under load, many times; the host's fault count stays 0. `drop` is not built, so nothing shows it yet |
| L12 | A chunk means the same however its loops compile: unrolled, repeated by the VM, or as the compiler chooses. One way may be refused where another is not only for a limit: instructions, steps, calls, stack, registers, the compile arena, or the functions a chunk holds, one of which each copy of an unrolled loop that holds a literal makes | `make fuzz-lang`, which compiles each chunk all three ways and compares every run's end, the place of its fault, and every name's value |
| L13 | A name means one thing in one place, however it is used, and a named function reads the same names wherever it is called | `test_names` and `test_named_scope` in `test/lang.c`: a name a `let` hides, read, written and swapped; one function called at top level and inside a host's function |
| L14 | A function means the same whether its host tests its `when` before running it or not: a run the tests would skip answers 0 and changes nothing | `make fuzz-lang`, which runs each function a host keeps on each context both ways, through `moth_when_pass`, its tests bound to its block, and not, and compares its end and every name's value |
| L15 | A slot goes to another name only once no name and no chunk holds it, and starts at 0: a chunk compiled after every chunk of a state is freed and every name forgotten means what it means in a state that is new | `make fuzz-lang`, which compiles each chunk twice in one space, forgets it, compiles it in another, and compares the top level's end and every name's value with the first; `test_slot_reuse` in `test/lang.c` |
| L16 | An index of functions by their `when` finds on a context just the ones testing each `when` passes, in the order they were given | `make fuzz-lang`, which indexes every chunk's functions with `moth_hook` and compares what it finds on each context with `moth_when_pass` on each; `test_hook` in `test/lang.c` |
| L17 | A percpu add loses nothing to another run on its lane, and a chunk means the same on one thread whether the host owns its lanes or not | `test_lanes` in `test/lang.c`, where four threads add on one lane; `make fuzz-lang`, which compiles each chunk a fourth way, in a state with `MOTH_LANES_OWNED`, and compares it with the others |
| L18 | A run reads no field of its context that `moth_fn_reads` leaves out | `make fuzz-lang`, which runs each function on each context again from the state it started from, with every byte no field of the mask covers changed, and fails unless it ends the same way, in as many steps, and leaves every table of the state the same; `test_reads` in `test/lang.c`, each mask compared with the one expected |
| L19 | A function packed, and unpacked on a state over the same memory, is the same function: each run ends as the one it was packed from, in as many steps where the host functions cost the same, the place of a fault included, leaves the state the same, and hands the host the same functions, each of which is again the same function. Bytes that are no such function are refused, or are one that keeps §2 of `DESIGN.md` | `make fuzz-lang`, which packs each function the host keeps, unpacks it on a state whose provider holds only what a function calls, in another order, and compares each run, and the functions a run hands on with those of its twin; `make fuzz-image`, which changes any byte of a packed one; `test_pack` and `test_pack_nested`, over one memory at two addresses, and `test_unpack_refusals` and `test_nested_refusals` in `test/lang.c` |
| L20 | A function made shorter (§11) is the function as it was laid out: each run ends the same, the place of a fault included, leaves the state the same, calls the host with the same values in the same order, and takes no more steps | `make fuzz-lang`, which compiles each chunk a fifth way, every program as it was laid out, and compares every run's end, steps and every name's value; `test_opt` in `test/lang.c`, which compares the two over the shapes that make registers scarce, and that the load proves as much of the shorter one |
| L21 | A constant's name is its value written again: a chunk compiles to the same code with each replaced by the other, however its loops compile | `test_const` in `test/lang.c`, which compares the instructions of the two |
| L22 | A read or a write of a global by one CPU is whole to every other, and what is written before a `swap` or a `cas` is read after the one that takes its value | `test_whole` and `test_sent` in `test/lang.c`, on x86-64 and arm64, there also with `-mstrict-align`; `make tsan`, which finds no race in the threads of `make test` |

## 14. Not built, and open

Specified above, and refused until built:

| | Where |
|---|---|
| a table, `global m: map[k] v max N` and `percpu m: map[k] u64 max N`, with its keys and `return m` | §7; §12 says why it is not next |
| two names in a `for`: `for k, v in m`, `for i, x in a` | §7, §11 |
| `drop` | §11 |
| a function as a value, in a `let` or passed to a function with a name | §4 |

Open, and not specified:

| | What would settle it |
|---|---|
| a `map` in the language, against a table its provider hands it | a chunk whose author must declare a keyed table the host did not think of. Until one, a provider's table costs the same call and leaves `DESIGN.md` §4 alone; see §12 |
| per-thread storage | a host that names a thread, and a key it gives the language |
| an array captured, `let b: u8[16] = "…"` read in a literal | a chunk whose callback needs an array of the code around it, such as a name to compare a field with. The block holds eight values, 64 bytes, and the literal copies it onto its stack as it starts, two instructions each 8 bytes; an array would make it up to 256 bytes, and a `when` that compares a field with it would be a test of `MOTH_CAP` for each word the field is loaded in, as `c.comm == "bash"` is a test for each |
| an array past 256 bytes, built from others, or narrower than `u64` in the state | a chunk that needs it, against the 512-byte stack. Every width is built in a `let`, and `u64` and `s64` in the state, and indexing: a constant index is an offset and costs nothing, while one that is not costs 8 instructions — the test, the fault it jumps over, and working the address out — unless it is the name of a loop the VM repeats from a constant start of 0 or more, every pass's name inside the array, which needs no test — and 256 bytes is half of what one path of a program may hold |
| whether `x / 0` is worth an instruction on every division | the count of divisions by something not a constant in real chunks |
| a section that changes several globals as one, `atomic { … }` | an invariant over two globals a chunk cannot keep with `cas`. It would be a try-lock, a few instructions long, with no call inside, and a CPU that does not get it counted |
| a percpu value merged by max or min | a chunk whose values nearly all rise, such as the time of the last event. Four threads each giving the largest value yet took 74 to 100 ns a run to keep it in a global (§7, `keep_max`), and would take 15 in a copy for each lane; with values in no order both take 10, and a global does |
| a pair of values read consistent | a percpu record whose writer bumps a sequence count, read again by the host until it holds still |
