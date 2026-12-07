# moth — the language

The language compiled onto the VM of [`DESIGN.md`](DESIGN.md). Its compiler
is not built; [`README.md`](../README.md) says what is.

A chunk is a program like any other: statements run top to bottom, functions
are defined and passed around, and a library call installs a hook by taking
one. What makes it fit a fire is what it leaves out — a heap, a loop without
a bound, a variable two CPUs write without saying so — and the compiler
checks each of those before anything runs.

`sys.hook.enter`, `mem.cstr`, `c.skip` and every other name not defined here
are an embedder's, used as examples. The language owns none of them — §10.

---

## 1. Nouns

| Noun | Is |
|---|---|
| **chunk** | the unit of submission: text, compiled, then its top level run once |
| **top level** | a chunk's statements outside any function. They run in the submitting thread |
| **function** | `fn`. Inlined where it is called; compiled to a program of its own where a library call takes it |
| **handler** | a function a hook runs on every fire. One program |
| **predicate** | a function a hook tests before the handler. What the embedder can match ahead of the VM goes to it; the rest is the handler's first instructions |
| **state** | the names a chunk leaves behind — globals, tables, aggregations, functions, hooks — which the next chunk compiles against and changes |
| **hook** | a value naming an installed handler and predicate. Held in a global, it is what a later chunk replaces or drops by that name |
| **provider** | the embedder's table of library functions, types, constants and filter terms — §10 |
| **aggregation** | `@name[key]`: a value each CPU keeps its own copy of, merged when it is read |

---

## 2. A chunk

```
global app: pid                                // unbound: matches nothing yet
global missing: u64

fn secret(p: bytes[256]) -> bool {
    return mem.starts(p, "/data/local/tmp/secret")
}

global opens = sys.hook.enter(openat, fn(c) {
    let p = mem.cstr(c.arg(1), 256) else return    // EFAULT ends this fire quietly
    if secret(p) {
        c.skip(-EACCES)
    }
    @opens[len(p) == 256] = count()                 // per CPU: no lock
}, fn(c) => c.tgid == app && s32(c.arg(0)) == AT_FDCWD)

global enoent = sys.hook.exit(openat, fn(c) {
    missing += 1                                    // shared: one atomic add
}, fn(c) => c.tgid == app && c.ret == -ENOENT)

global naming = sys.hook.enter(prctl, fn(c) {
    if task.pid() == task.tgid() && (mem.eq(c.arg(1), "roid.calculator") else false) {
        bind(app, task.tgid())                      // the first write wins
    }
}, fn(c) => s32(c.arg(0)) == PR_SET_NAME)

global read_in = sys.hook.enter(read, fn(c) { self.t = now() }, fn(c) => c.tgid == app)
global read_out = sys.hook.exit(read, fn(c) {
    @lat = hist(now() - self.t)
    self.t = 0                                      // 0 frees the thread's slot
}, fn(c) => self.t != 0)
```

A later chunk works on what this one left, by name:

```
return @opens                                       // merged over every CPU
```

```
global opens = sys.hook.enter(openat, fn(c) {       // the same name: replaces the hook
    @by_thread[c.pid] = count()                     // a new aggregation; @opens keeps its key
}, fn(c) => c.tgid == app)
```

```
drop read_in                                        // unhooks it, and forgets the name
drop read_out
```

```
for h in hooks() { unhook(h) }                      // every hook the state has, named or not
```

Running the first chunk again, changed or not, is how a script is updated:
§11 says what each kind of name does when it meets itself.

```
6 * 7                                               // a chunk that is an expression answers it
```

---

## 3. Where code runs

The same function can run in either place. The compiler checks each call
against the place it is compiled for.

| | top level | a handler or a predicate |
|---|---|---|
| runs | once, at submit | on every fire |
| in whose thread | the submitting one | the one that hit the hook |
| may | install and remove hooks, open and close what the embedder opens, read and write any name in the state, return an answer | read the fire, read and write names as §7 allows |
| may not | — | install a hook, sleep, read an aggregation, write a name it captured |
| may sleep | when the embedder says the submit may | never |

A library function says where it may run. Calling `sys.hook.enter` inside a
handler, or `c.skip` at top level, is a compile error naming the call.

---

## 4. Functions

```
fn add(a: u64, b: u64) -> u64 { return a + b }
let twice = fn(x: u64) => x * 2
sys.hook.enter(openat, fn(c) { … })
```

| | |
|---|---|
| a named function | `fn name(params) -> type { … }`. Visible from its definition to the end of the chunk, and in later chunks |
| a function literal | `fn(params) { … }`, or `fn(params) => expr` for one expression |
| a parameter's type | written, except where the literal is passed straight to a library parameter whose type gives it: a handler's `c` |
| a call | inlined. A call graph with a cycle is refused, so there is no recursion |
| a function as a value | held in a `let`, passed to a function or a library call. Not stored in a global, a table or `self`: it is a program, not data |
| a capture | a literal may read a `let` of the code around it. It reads the value **at the moment the library call took the function**, and may not write it |

A handler that captured `nr` in a loop of three gets three hooks with three
values: the capture is per installation, not per literal. A handler that
needs a value that changes after it was hooked reads a global.

---

## 5. Lexical

| | |
|---|---|
| comment | `//` to the end of the line, `/* */` not nested |
| a statement ends | at a newline or `;`. Inside `( )` and `[ ]`, and after a binary operator, a newline is not an end |
| integer | decimal, `0x` hex, `'c'`. A literal is `s64` until context narrows it |
| string | `"..."` with `\n \t \\ \" \0 \xNN`. It is `bytes[N]`, N its length |
| keyword | `fn let global drop if else for in while max break continue return self true false` |

---

## 6. Grammar

Recursive descent, with its depth counted: past 16 nested blocks or 32
nested expressions the chunk is refused.

```
chunk     = expr | { stmt }

stmt      = "let" NAME [ ":" type ] "=" expr
          | "global" NAME ( ":" type [ "=" expr ] | "=" expr )
          | "drop" NAME
          | "fn" NAME "(" params ")" [ "->" type ] block
          | "if" expr block [ "else" ( block | "if" … ) ]
          | "for" NAME [ "," NAME ] "in" ( expr ".." expr "max" INT | expr ) block [ "else" block ]
          | "while" expr "max" INT block [ "else" block ]
          | "break" | "continue" | "return" [ expr ]
          | expr [ ( "=" | "+=" | "-=" | "|=" | "&=" | "^=" ) expr ]

params    = [ NAME [ ":" type ] { "," NAME [ ":" type ] } ]
block     = "{" { stmt } "}"

expr      = C's binary operators and precedence, `||` lowest; no `?:`, no `,`
unary     = ( "-" | "!" | "~" ) unary | postfix
postfix   = primary { "." NAME | "(" [ exprs ] ")" | "[" exprs "]" } [ "else" alt ]
alt       = unary | "return" [ expr ] | "break" | "continue" | block
primary   = INT | STRING | "true" | "false" | NAME | "self" "." NAME | "@" NAME
          | "(" expr ")" | "[" exprs "]"
          | "fn" "(" params ")" [ "->" type ] ( block | "=>" expr )

type      = "u8" | "u16" | "u32" | "u64" | "s8" | "s16" | "s32" | "s64"
          | "bool" | "pid" | "hook" | "bytes" "[" INT "]"
          | "map" "[" type { "," type } "]" type "max" INT
```

An expression statement followed by an assignment operator must be a name, an
index, `self.x` or `@a[k]`. `else` takes a unary, so `a + f(x) else 0` is `a +
(f(x) else 0)`, and it may follow only a call that can fail.

---

## 7. Storage

Where a value lives is how it is written, and it is the whole of the
concurrency model.

| Written as | Lives | Written by | Costs a fire | Cannot do |
|---|---|---|---|---|
| `let x` | its block: one fire's stack, or the top level's | the code it is in | nothing | outlive its block; be written by a function that captured it |
| `self.x` | one thread, in a table keyed by tid | that thread only | a lookup | — |
| `@a[k] = f(…)` | each CPU's own copy | the CPU that fired | a lookup, no atomic | be read in a handler |
| `global x: u64` | one copy, in the state | any CPU, in a handler **only** by `+= -= \|= &= ^=` and `=` | one atomic | `x = x + 1` in a handler: refused, with `x += 1` as the hint |
| `global m: map[k] v max N` | one table, in the state | any CPU, the value as a global is | a lookup that may insert | delete in a handler |
| `global p: pid` | one copy, in the state | top level, or `bind` once from a handler | a load | be assigned in a handler |

**A handler that writes no global touches no line another CPU writes.** The
compiler knows which handler writes which name, and reports it.

`self.x` reads 0 when the thread has none. Assigning 0 frees its slot. A
thread that exits holding one leaks it. A full table refuses the insert and
counts it.

Aggregating functions, only on the right of `@a[k] =`:

| | Keeps |
|---|---|
| `count()` | n |
| `sum(e)`, `min(e)`, `max(e)` | the one value |
| `avg(e)` | sum and n |
| `hist(e)` | 64 buckets of a power of two |

At top level, `@a[k]` reads the merged value, and `return @a` answers the
whole aggregation as text. `for k, v in @a` walks it at top level, bounded by
its `max`.

A key is a tuple of integers, `bool` and `bytes[N]` with N ≤ 64, at most 128
bytes. An aggregation or `self` declared without `max` holds 1024 keys.

**Every loss has a count.** A full table, a fault, a refused `bind`: each
lands in a count the embedder reports, per hook or per table.

---

## 8. Values

| Type | Is |
|---|---|
| `s64`, `u64` | what arithmetic is done in. Wraps |
| `u8` … `s32` | a width at a store. A load widens, signed or not as declared |
| `bool` | `true`, `false`. `if n` is refused; `if n != 0` is not |
| `pid` | an `s32` with one more state, *unbound*, which matches nothing |
| `hook` | what installing a handler answers. Compared with `==`; `unhook(h)` uninstalls it, and `hooks()` at top level is every hook the state has |
| `bytes[N]` | N bytes and a length ≤ N, N ≤ 256. Compared with `==`; indexed with `[i]` |
| `[a, b, c]` | an array whose length is a constant. `for x in` it, or index it |

`u8(e)` … `s64(e)` convert: keep the low bits of the width, then extend, with
the sign for `s*`. An argument declared `int` arrives in the low 32 bits of a
register with the top 32 zero, so `-100` reads as `0xffffff9c` and
`s32(c.arg(0)) == -100` is the comparison that holds. A mask does not do it:
`c.arg(0) & 0xffffffff` is still `0xffffff9c`.

Signedness follows C: a comparison or a shift is unsigned when either side is.

| Operation | Answers |
|---|---|
| `x / 0`, `x % 0` | a fault: the fire ends and its `div0` count moves. The ISA's 0 is not used, because 0 would be an answer |
| `b[i]` with `i ≥ len(b)` | a fault, counted as `range` |
| overflow | wraps |
| a shift by 64 or more | masked to 63 |

A fault ends one fire. What it stored before stays stored, and the hook stays
installed: these faults depend on the data, and the next fire may not have
one.

---

## 9. Failing

Two kinds, and which one is not the library's taste.

| | When | Written | In a handler | At top level |
|---|---|---|---|---|
| **a fallible call** | the question was well formed and the answer is a fact about the target: an address it has not mapped | `f(…) else …`, required | the `else` runs | the `else` runs |
| **a refusal** | the call cannot be made here: a hook already taken, a file that will not open | nothing | cannot happen: what a handler calls is checked at compile time | the chunk ends, its answer is the refusal, and what it installed is removed |

```
let p = mem.cstr(c.arg(1), 256) else return
let n = mem.u32(base + 8) else 0
let s = mem.cstr(u, 64) else { @bad[err] = count(); return }
```

| `else` | Does |
|---|---|
| `else <unary>` | the value to use instead, of the same type |
| `else return`, `else break`, `else continue` | leave |
| `else { … }` | a block that must leave. `err` inside it is the error, `EFAULT` or `ESRCH` |

`mem.cstr(addr, N)` reads until a NUL or N bytes. A string that fit has `len
< N`, because its NUL took a byte, so `len(p) == N` is exactly *cut short*.

**A chunk runs whole or leaves nothing.** What its top level does to hooks —
install, replace, drop — takes effect when the top level ends, and not
before. A refusal before then leaves the state as it was: no hook installed,
none replaced, no global declared. A compile error runs nothing.

---

## 10. The provider

The language owns §4 to §9. Every other name is the embedder's, looked up in
its provider when the chunk is compiled.

| The provider declares | Each with | So the compiler can |
|---|---|---|
| **library functions** | name, parameter and result types — a function type among them — the errors it may return, cost, and where it may run | type-check `sys.hook.enter(openat, fn(c) {…})`, demand `else`, refuse a call in the wrong place |
| **types** | a handler's `c`: its fields and methods, per hook and phase | compile `c.arg(1)`; refuse `c.ret` on an enter hook and `c.skip` on an exit hook |
| **requirements** | what a method needs of the predicate it runs under | refuse `c.skip` where the predicate names no subject |
| **constants** | name, value | `openat`, `EACCES`, `AT_FDCWD` |
| **filter terms** | the predicate forms it matches ahead of the VM | split a predicate |

**A predicate is split.** Each `&&` conjunct the provider can match is handed
to it: for example a subject (`c.tgid == app`, `c.pid == 1234`) and an
argument term (`c.arg(n) op const`, `s32(c.arg(n)) op const`, `c.ret op
const`), its values taken when the hook is installed. The rest compiles into
the handler's first instructions. A conjunct the provider matches never
enters the VM.

**A subject against a `pid` global reads the global.** Unbound matches
nothing, and one `bind` reaches every hook whose predicate names it.

---

## 11. Compiling, and the state

| | |
|---|---|
| input | text, of a length the embedder bounds |
| memory | one arena for the compile, freed when it ends; tables and programs allocated when the top level declares or hooks them. Nothing is allocated while a handler runs |
| recursion | the parser's depth, counted — §6 |
| output | one program for the top level, and one per function a library call takes. The top-level program runs once; the others are what hooks run |
| loops | unrolled: the VM has no backward jump. A program past `MOTH_MAX_INSNS` is refused with the size it would have had |
| cost | the VM's, per program: the longest path, a call at its declared cost. An embedder may refuse a handler above a ceiling |
| failure | `line:col: what`, and nothing run |

The state is the symbol table later chunks compile against: each global's
name, type and table, each named function, each aggregation's key and kind.
A chunk changes it by meeting its own names again:

| A chunk writes, for a name the state has | The state |
|---|---|
| `global x: T`, the same `T` | keeps `x` and its value. A counter survives a rerun |
| `global x: T = e` | keeps `x`, assigns `e` |
| `global h = sys.hook.enter(…)` | **replaces** the hook `h` held. Each fire runs the old handler or the new one, whole; the hook's counts go on, and its generation moves |
| `fn f` again | replaces `f` for code compiled from then on. A hook already installed runs what it was compiled with, until its global is assigned again |
| `@a[k] = …` with another key or kind | refused, naming `@a` |
| any name with another type | refused, naming it |
| `drop x` | removes `x`. A hook is uninstalled; a table is freed once no fire can be inside it |

A name only the state has, which the chunk does not mention, is left alone.
So a rerun installs, replaces and keeps, and removing is a chunk of its own:

| To remove | A chunk |
|---|---|
| one hook, and its name | `drop opens` |
| one hook, keeping the name for a later install | `unhook(opens)` |
| every hook | `for h in hooks() { unhook(h) }` |

`unhook` and `hooks` are the language's, because a hook is: they reach a hook
no global holds, which no name can. `hooks()` is bounded by how many hooks the
embedder allows at once, so the loop is too. A global left holding an
uninstalled hook is installed again by the next assignment to it.

---

## 12. What the VM needs that it does not have

| | For | Kind |
|---|---|---|
| a hash table, per CPU, written without an atomic | `@a[k]` | a map type, and helpers moth provides: find, find or insert |
| a hash table, shared, insert-only from a handler, slots claimed by compare-and-swap | `self.x`, `map[k] v` | a map type, and the same helpers; free by writing 0 for `self` |
| a capture block per installation, read-only, after the fire's context | captures | the embedder copies it in when a hook is installed; the program reads it as context |
| a hook that swaps handler, predicate and captures in one store | replacing a hook | the embedder's: one pointer to an immutable binding, written once |
| freeing a program, a table or a binding once no fire is inside it | replace, `drop` | the embedder's: a count of fires inside each, or a grace period. moth frees; it cannot know when |
| fault kinds the language defines | `div0`, `range` | a helper the compiler calls, which ends the run with a code |
| the compiler and the state | everything above | new |

A hash table's helpers take its index as an argument and answer a pointer
into its data, which the run's checks already accept. That is a second way to
name a map, and `DESIGN.md` §4 says there is one: it changes with the first
hash table.

---

## 13. Invariants the language is meant to keep

| # | Invariant | Would be shown by |
|---|---|---|
| L1 | A chunk that compiles runs every handler to its end or to a counted fault | fuzzing the compiler's output through the VM |
| L2 | A chunk runs whole or leaves nothing | a chunk whose last hook is refused: no hook of it stands, no global of it remains |
| L3 | A handler that writes no global writes no line another CPU writes | the compiler's report against the program's stores |
| L4 | A fallible call without `else` does not compile | each library function that may fail, called bare |
| L5 | A call that cannot run where it is written does not compile | `sys.hook.enter` in a handler, `c.ret` on an enter hook, `c.skip` with no subject |
| L6 | A capture is the value at installation, and no handler writes one | three hooks from one literal in a loop, each reading its own |
| L7 | Every loss has a count | a full `self`, a full aggregation, a fault, a refused `bind` |
| L8 | The compiler is bounded in depth and memory, whatever the text | nested input past the limits, refused with the state intact |
| L9 | A replaced hook loses no fire and splits none: each runs the old binding or the new, whole | replacing a hook under load, its handler stamping a generation into a table; `seen` against the stamps |
| L10 | A chunk run twice unchanged changes nothing but what its initializers assign | a chunk run twice: every hook, counter and table as it was, but a generation per hook it replaced |
| L11 | Nothing a replace or a `drop` frees is still inside a fire | replace and drop under load, many times; the embedder's fault count stays 0 |
| L12 | One chunk can remove every hook, whether a global holds it or not | hooks installed named and unnamed, then `for h in hooks() { unhook(h) }`: the provider reports none |

## 14. Open

| | What would settle it |
|---|---|
| a bounded loop instruction against unrolling | the size of real handlers' loops after unrolling, against `MOTH_MAX_INSNS` |
| undoing what a refused chunk opened, when closing it sleeps | an embedder whose close may not run where the refusal is |
| reclaiming `self` when a thread exits | a hook on thread exit, from the provider |
| `bytes[N]` past 256, and building one from others | a chunk that needs it, against the 512-byte stack |
| whether `x / 0` is worth an instruction on every division | the count of divisions by something not a constant in real chunks |
