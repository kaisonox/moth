/* SPDX-License-Identifier: GPL-2.0-only */
/* moth, the API a host includes: its language, docs/LANGUAGE.md, as far as
   the compiler builds it: a chunk of text compiled into programs against a
   state, its top level run once, and the functions it hands the host run as
   the host chooses.
   Freestanding C99, like moth_vm.h, the VM it compiles for, which it
   includes. */
#ifndef MOTH_H
#define MOTH_H

#include "moth_vm.h"

/* The shape of this API, for code built against more than one: 1, a
   provider is one table of moth_hostfn; 2, a state is made from a
   moth_state_config; 3, this header is moth.h, and the VM's moth_vm.h;
   4, a state's values may lie in the host's memory, and a function is packed
   and unpacked; 5, a host function takes an array of s64, MOTH_P_S64_ARRAY. */
#define MOTH_LANG_API   5

/* ---- what the embedder provides ------------------------------------------ */

/* A type, named for where it may stand: MOTH_V_ a value, which a host
   function takes and answers and a name holds; MOTH_P_ a parameter of a
   host function only; MOTH_W_ the width and sign of a field, or of an
   element of an array, read as a value. One numbering holds them all: a
   field of 8 bytes is read as the value it holds, so MOTH_W_U64 and
   MOTH_W_S64 are MOTH_V_U64 and MOTH_V_S64. */
typedef enum moth_type {
    MOTH_V_VOID = 0,    /* no value: a host function that answers nothing; ends `params` */
    MOTH_V_S64,
    MOTH_V_U64,
    MOTH_V_BOOL,
    MOTH_V_HANDLE,      /* what a host function answers to name something it made */
    MOTH_P_FN,          /* a function literal, compiled to a program: two registers, which
                           the helper hands to moth_fn_keep */
    MOTH_P_U8_ARRAY,    /* a `let b: u8[N]` by name, in two registers: its address, then
                           N. The helper writes at most N elements there */
    MOTH_W_U8,          /* so many bytes, read as a u64 */
    MOTH_W_U16,
    MOTH_W_U32,
    MOTH_W_S8,          /* so many bytes, its sign extended, read as an s64 */
    MOTH_W_S16,
    MOTH_W_S32,
    MOTH_P_S64_ARRAY,   /* a `let a: s64[N]` or `u64[N]` by name, or one a list made, in two
                           registers: its address, on 8 bytes, then N, at most 32. The helper
                           reads and writes at most N elements there. A u64 one is taken as a
                           MOTH_V_S64 takes a u64. After the types above, whose numbers a
                           packed function holds */
} moth_type;

#define MOTH_W_U64      MOTH_V_U64
#define MOTH_W_S64      MOTH_V_S64

/* Or'd into a field's type: the field is stored big-endian, in network
   order, and read as the number it holds. */
#define MOTH_BE         0x80

/* One field of a context, as the host's own record lays it out. `e.name`
   reads the field's width at `off`, at any alignment, and widens it to 64
   bits as its type says; with `count` n, `e.name(i)` reads the i-th of n,
   a width apart. The whole field, every element of it, lies inside the
   record's `size`: a chunk that reads one that does not is refused. */
typedef struct moth_field {
    const char *name;
    uint16_t off;
    uint8_t count;
    uint8_t type;               /* MOTH_W_U8 … MOTH_W_U64 or MOTH_W_S8 … MOTH_W_S64,
                                   | MOTH_BE when it is stored big-endian */
} moth_field;

/* The read-only record the host passes a function it runs, as its one
   parameter, in r1. */
typedef struct moth_ctx_type {
    const moth_field *fields;
    uint32_t nfields;
    uint32_t size;
} moth_ctx_type;

#define MOTH_AT_TOP     1u      /* may be called at top level */
#define MOTH_AT_FN      2u      /* may be called inside a function the host runs */
#define MOTH_FAILS      4u      /* may have no answer: a call says what happens then, with `else` */

/* A host function: its C function, called with each parameter in a
   register, as a helper is. A MOTH_P_FN, MOTH_P_U8_ARRAY or MOTH_P_S64_ARRAY
   parameter takes two. moth numbers the helpers itself, so a provider is one
   table of these.
   Each is best written with designated initializers:

       { .name = "net.on_packet", .fn = on_packet, .cost = 10,
         .params = { MOTH_P_FN }, .result = MOTH_V_HANDLE,
         .flags = MOTH_AT_TOP, .ctx = &packet }

   A function a MOTH_P_FN parameter takes has one parameter, a `ctx`, or
   none when `ctx` is 0. Its two registers, `prog` and `cap`, go as they are
   to moth_fn_keep, which keeps it: the block of what it captured lies on the
   stack of the call, and moth_fn_keep copies it.

   One of MOTH_FAILS takes at most 4 parameters, and the register after the
   last of them, left-out ones included, holds the address of 8 bytes that
   hold 0: the helper writes a nonzero error there with moth_fail when it has
   no answer, and the call's `else` runs with it as `err`. */
typedef struct moth_hostfn {
    const char *name;           /* may be dotted: "ev.on" */
    moth_helper_fn fn;
    uint32_t cost;              /* steps a call counts as, for the worst case */
    uint32_t flags;             /* MOTH_AT_TOP, MOTH_AT_FN, MOTH_FAILS */
    uint8_t params[5];          /* moth_type, up to the first MOTH_V_VOID */
    uint8_t nopt;               /* how many trailing parameters may be left out: one that
                                   is, is 0 in each register it takes */
    uint8_t result;             /* moth_type: a MOTH_V_ */
    const moth_ctx_type *ctx;
} moth_hostfn;

/* In the helper of a host function of MOTH_FAILS: the call has no answer,
   and `err`, nonzero, is why. `err_at` is the register after its last
   parameter. */
static inline void moth_fail(uint64_t err_at, uint64_t err)
{
    *(uint64_t *)(uintptr_t)err_at = err;
}

typedef struct moth_const {
    const char *name;
    int64_t value;
} moth_const;

/* Helper ids from MOTH_LANG_HELPERS up are the language's own. */
#define MOTH_LANG_HELPERS   0x70000000

/* What the host gives the chunks of a state: its functions, and constants. */
typedef struct moth_provider {
    const moth_hostfn *fns;
    uint32_t nfns;
    const moth_const *consts;
    uint32_t nconsts;
} moth_provider;

/* ---- compile -------------------------------------------------------------- */

/* What a compile may take. A field of 0 is its default, and so is no limits
   at all: moth_compile takes 0 for the whole of it. */
typedef struct moth_lang_limits {
    uint32_t arena;             /* bytes the syntax tree may take; 0 is 64 KiB */
    uint32_t stack;             /* bytes the compiler may recurse below moth_compile, checked on
                                   entry to each level, so passed by one level's frames, under
                                   1 KiB on arm64; 0 is no bound but the counted ones */
    uint32_t insns;             /* instructions in one program; 0 is MOTH_MAX_INSNS, and at
                                   most MOTH_INSNS_LIMIT. The chunk's env allows this many */
    uint64_t cost;              /* steps one run of one program may take, as the env's
                                   max_cost: 0 is MOTH_MAX_COST */
} moth_lang_limits;

typedef struct moth_lang_error {
    uint32_t line, col;         /* 1-based; 0 when the error is not at a place */
    const char *what;
    const char *name;           /* what it is about, or 0; `namelen` bytes, not terminated */
    uint32_t namelen;
} moth_lang_error;

/* The names chunks leave behind and the tables that hold their values: one
   of 8-byte slots for globals, and one for each of its lanes for percpu
   values, each its size fixed when it is made. Nothing in them moves while the state
   lives. A slot is held by the name that has it and by each chunk whose
   programs name it; once nothing holds it, a compile that finds the table
   full gives it to a new name, at 0. Compiles, forgetting, and reading its
   names are the host's to serialize; moth_chunk_free is not, and may run
   at the same time as any of them, in any thread.

   A percpu value has a copy for each lane, each on a line of its own: the
   lane the host names in moth_input. A percpu add is an atomic, so two
   runs may hold one lane at once, a thread moved to another CPU or a
   hook nested in another, and no add is lost: the lane the host picks
   decides only how often two CPUs write one line. With MOTH_LANES_OWNED in
   `flags` the host holds each lane alone for the length of a run, as a CPU
   with preemption off and nothing nested on it, and every chunk compiled
   against the state adds plainly, a load and a store. */
typedef struct moth_state moth_state;

#define MOTH_LANES_OWNED    1u

/* What a state is made with. Each is best written with designated
   initializers, so that a field added later is 0, its default:

       moth_state_config cfg = { .provider = &net, .globals = 64,
                                 .percpu = 64, .lanes = ncpu };
*/
typedef struct moth_state_config {
    const moth_provider *provider;  /* 0 for none: no host functions and no constants */
    uint32_t globals;           /* 8-byte slots for globals, at most 65536 */
    uint32_t percpu;            /* 8-byte slots for percpu values in each lane, at most 65536 */
    uint32_t lanes;             /* the copies of each percpu value: at least 1 for any */
    uint32_t flags;             /* MOTH_LANES_OWNED */
    void *tables;               /* where the values lie: 0 for memory of the allocator's, or
                                   moth_state_tables bytes of the host's, on a line of
                                   MOTH_MAP_LINE bytes and all 0 before the first state over
                                   it. Not freed with the state, which it outlives */
} moth_state_config;

/* The bytes of `tables` a state of this config takes, whatever its provider
   and its `tables`; 0 for a config it cannot make.

   Two states over one memory, in one address space or each in its own, made
   with the same `globals`, `percpu` and `lanes`, hold the same values: how a
   function compiled against one runs on the other (moth_fn_unpack). Slots are given
   by a compile, so only one of them is compiled against. */
size_t moth_state_tables(const moth_state_config *cfg);

/* 0, or -1 for a config it cannot make, a host function the provider
   declares wrong among them, or no memory. */
int moth_state_new(moth_state **out, const moth_state_config *cfg, const moth_alloc *a);

/* After every chunk compiled against it is freed. */
void moth_state_free(moth_state *s, const moth_alloc *a);

/* What kind of name the state holds: where its value lives, and so how a
   function may write it. A kind indexes the state's tables of slots, so its
   value is part of what an embedder compiles against. */
typedef enum moth_kind {
    MOTH_K_GLOBAL = 0,          /* one copy, written with one atomic */
    MOTH_K_PERCPU = 1,          /* one copy per lane, written with one atomic, or plainly
                                   in a state made with MOTH_LANES_OWNED */
} moth_kind;

/* A name in the state, and its value: a percpu value summed over every
   lane's copy. `name` is the state's, `len` bytes, not terminated. */
typedef struct moth_name {
    const char *name;
    uint32_t len;
    uint32_t space;
    moth_kind kind;
    moth_type type;             /* an array's element's */
    uint32_t count;             /* 0, or an array's N */
    uint64_t value;             /* an array's first element */
} moth_name;

/* 0 and the i-th name, in the order they entered the state, or -1 past the last. */
int moth_state_name(const moth_state *s, uint32_t i, moth_name *out);

/* The index of the name `name`, `len` bytes, of `space`, and the name in
   *out; or -1 for none. */
int moth_state_find(const moth_state *s, uint32_t space, const char *name, uint32_t len, moth_name *out);

/* 0 and element `elem` of the i-th name's array, summed over every lane for a
   percpu one; or -1 past its last name or element. Element 0 of a name that
   is not an array is its value. */
int moth_state_elem(const moth_state *s, uint32_t i, uint32_t elem, uint64_t *out);

/* Forgets every name of `space`. A slot of one goes to another name once
   every chunk that named it is freed too: until then a program the host
   holds may write it. */
void moth_state_forget(moth_state *s, uint32_t space, const moth_alloc *a);

typedef struct moth_chunk moth_chunk;

/* Compiles `src` against `s` in `space`, a number the host chooses: a chunk
   sees the names of its own space and no other's. Loads every program it
   makes; nothing has run. The names it declares enter `s` here; a chunk
   refused enters none. `lim` may be 0, for every default. */
int moth_compile(moth_chunk **out, moth_state *s, uint32_t space, const char *src, size_t len,
                 const moth_lang_limits *lim, const moth_alloc *a, moth_lang_error *e);

/* What ended a run that the language ends: 0 when it was not the language. */
typedef enum moth_lang_fault {
    MOTH_LANG_NONE = 0,
    MOTH_LANG_DIV0,             /* `x / 0`, `x % 0` */
    MOTH_LANG_RANGE,            /* `a[i]` with i past the array's last element */
} moth_lang_fault;

/* How a run ended: what it answered, or the fault that ended it and, for one
   the language names, where in the chunk's text, as a refusal there would
   give it; inside a function with a name, in its body, wherever it was
   called. */
typedef struct moth_result {
    uint64_t answer;            /* r0, where the run reached its end */
    uint64_t steps;             /* what it took, counted as its cost is: no more than it */
    moth_fault fault;           /* MOTH_FAULT_NONE where it reached its end */
    moth_lang_fault lang;       /* the language's fault, or MOTH_LANG_NONE */
    uint32_t line, col;         /* where the language's fault is; 0 for any other end */
    uint32_t fault_pc;          /* the VM's, for a fault: the instruction, and the address */
    uint64_t fault_addr;
} moth_result;

/* Runs the top level, once, with `user` the embedder's, which a
   host function reads in x->user. 0, or -fault; how it ended into *r. */
int moth_chunk_run(moth_chunk *c, void *user, moth_result *r);

uint32_t moth_chunk_insns(const moth_chunk *c);         /* over every program */

/* A literal's `when`, as tests on its context: clauses joined by &&, each
   one test or tests joined by ||, which every context that passes the `when`
   passes; all of its clauses when they fit, so that a context passes them
   exactly when it passes the `when`, in the order they are made. A test reads
   the field as the body would, keeps the low bits of its conversion and
   extends them as it says, ands `mask`, and compares with `k`. A test that
   compares with a name the literal captured holds MOTH_CAP and, in `k`, where
   the value lies in its block, as the chunk holds it; moth_fn_when gives each
   the value the kept function's block holds, and none holds MOTH_CAP. One of
   MOTH_CAP passes every context. A run whose context fails them answers 0
   and changes nothing, so a host may skip it without starting it and take it
   as one that answered 0; or test only a clause it can index; or none. It may not skip a run whose context passes,
   nor change the context between testing it and running. */
#define MOTH_EQ         0
#define MOTH_NE         1
#define MOTH_LT         2
#define MOTH_LE         3
#define MOTH_GT         4
#define MOTH_GE         5
#define MOTH_SIGNED     0x10    /* or'd into cmp: the comparison is signed */
#define MOTH_OR         0x20    /* or'd into cmp: this test or the next one, in one clause */
#define MOTH_CAP        0x40    /* or'd into cmp: k is where the value lies in the block, not the value */

typedef struct moth_test {
    uint16_t off;               /* where the field, or its element, lies in the context */
    uint8_t type;               /* the field's: MOTH_W_U8 … MOTH_W_S64, | MOTH_BE */
    uint8_t conv;               /* 0, or the conversion it is read through: MOTH_W_U8 … MOTH_W_S64 */
    uint8_t cmp;                /* MOTH_EQ … MOTH_GE, | MOTH_SIGNED, | MOTH_OR, | MOTH_CAP */
    uint64_t mask;              /* and'd with the value before it is compared; ~0 for none */
    uint64_t k;                 /* what it is compared with */
} moth_test;

/* 1 when the context passes the tests: every clause, and in a clause one
   test. A test of MOTH_CAP passes every context. */
int moth_when_pass(const moth_test *t, uint32_t n, const void *ctx);

/* A function a host function took, kept: its program, a copy of the block
   of what it captured, and its `when` as tests on its context, each that
   compares with a name it captured given that name's value. One moth_fn_keep
   gave reads the chunk it came from, which outlives it. One moth_fn_unpack
   gave, and any kept in a run of that one, reads only the state it runs on,
   which outlives it: what they share goes with the last of them freed. */
typedef struct moth_fn moth_fn;

/* Inside the helper of a host function, run as `x`, that was handed a
   function as `prog` and `cap`, the two registers of a FN parameter: keeps
   it in *out. 0, or -1 for no memory, or a `prog` and `cap` that are not a
   function this run's chunk made. */
int moth_fn_keep(moth_fn **out, const moth_exec *x, uint64_t prog, uint64_t cap, const moth_alloc *a);

/* What a run is given: the context, of the type the host function declared,
   or 0 for a function that takes none; its lane, which is one run's at a
   time only in a state made with MOTH_LANES_OWNED; and the embedder's
   `user`, which a host function reads in x->user. */
typedef struct moth_input {
    const void *ctx;
    uint32_t lane;
    void *user;
} moth_input;

/* Runs the function once. 0, or -fault; how it ended into *r. A run whose
   context fails the function's `when` answers 0 and changes nothing. */
int moth_fn_run(const moth_fn *f, const moth_input *in, moth_result *r);

moth_type moth_fn_result(const moth_fn *f);             /* VOID when it answers nothing */

/* The most steps a run of it may take: those on its longest path, each host
   function called counted at its declared cost, whether or not a context
   leads a run down all of it. Known before it runs, and no run's `steps`
   passes it, so a host that can spare fewer refuses the function where it is
   handed it. One unpacked is counted at the costs of the side it runs on. */
uint64_t moth_fn_cost(const moth_fn *f);

/* Its `when`, *n tests, or 0 and *n 0 for a function with none: see above. */
const moth_test *moth_fn_when(const moth_fn *f, uint32_t *n);

/* Every field of its context the function may read, bit i for fields[i] of
   the moth_ctx_type its host function declared, and bit 63 for fields[63]
   and every one after it: its body's and its when's, the clauses
   moth_fn_when does not give included. It may name a field no run reaches,
   and leaves out none a run can read, but for what a host function the run
   calls reads of x->ctx, which is the host's. 0 for a function that takes
   no context. */
uint64_t moth_fn_reads(const moth_fn *f);

/* Once no run is inside it. One unpacked, or kept in a run of one that was, is
   freed with the allocator that moth_fn_unpack was given. */
void moth_fn_free(moth_fn *f, const moth_alloc *a);

/* ---- a function in another address space ---------------------------------- */

/* A function compiled in one address space runs in another, which holds no
   compiler: the VM's sources, state.c, fn.c, image.c and when.c. One side
   compiles, runs the top level and keeps the function, whose block is
   filled only then, and packs it into bytes that hold no address. The other
   unpacks them against a state of its own over the same `tables`, and has a
   moth_fn as any other.

   The bytes are for a side built from the same version of moth on the same
   machine. They are trusted as the compiler is: what a program computes, it
   hands to the host's functions, an address among it. So a host takes them
   from no one it would not take a program from. */

/* The function into `out`: the bytes it takes, written only where they are
   at most `room`; or 0 for one that takes 4 GB. With it goes every function
   a run of it may hand to a host function, and every one those may: a host
   function there keeps one with moth_fn_keep as it would here, and what it
   captured is what that run gave it. */
uint32_t moth_fn_pack(const moth_fn *f, void *out, uint32_t room);

/* The function moth_fn_pack wrote, `len` bytes at `image`, to run on `s`,
   which outlives it. 0, or -1 and why in *e, with no line, the text being the
   other side's, and with `name` in `image` where it is about a host function.

   `s` is a state made with the same `globals`, `percpu` and `lanes`, over the
   same memory, or the function finds other values than its chunk's. The host
   functions it calls, and those the functions it hands on call, are found in
   its provider by name, each with the same parameters, result and MOTH_FAILS,
   a context of the same size for the function it takes, and MOTH_AT_FN; the
   provider needs no others.
   One that uses a percpu value and was compiled with MOTH_LANES_OWNED needs
   it of `s` too. It is loaded again, against the instructions and the cost of
   `lim`, or their defaults, and each host function at this side's cost.

   The chunk it was compiled in holds its slots of the state: that side frees
   it only once this one has freed the function, and every one kept in a run
   of it. */
int moth_fn_unpack(moth_fn **out, const moth_state *s, const void *image, uint32_t len,
                   const moth_lang_limits *lim, const moth_alloc *a, moth_lang_error *e);

/* The functions on one event, each with its `when`, indexed: an event finds
   the ones its context passes without testing every one. One field, read
   through a conversion and a mask, is the key: the one the most entries
   have a clause of `==` on, a set of values each. An entry is found by its
   values, and one with no such clause is tested on every event, as is one
   whose clause holds a test of MOTH_CAP, which moth_fn_when gives none of.
   Built once and never changed, so a host that swaps in a new one for an
   event with one atomic store of a pointer, and frees the old once no event
   is inside it, takes no lock: building and freeing are the host's to serialize, and
   any number of events may match against one at once. */
typedef struct moth_hook_entry {
    const moth_test *t;         /* its tests, as moth_fn_when gives them; copied */
    uint32_t nt;                /* 0: every context passes */
    void *user;                 /* the host's: what to run, and what goes with it */
} moth_hook_entry;

typedef struct moth_hook moth_hook;

int moth_hook_build(moth_hook **out, const moth_hook_entry *e, uint32_t n, const moth_alloc *a);

/* The `user` of every entry whose tests `ctx` passes, in the order they were
   given: the first `max` of them into `out`; how many pass, all of them. The
   same entries moth_when_pass passes, one at a time. */
uint32_t moth_hook_match(const moth_hook *h, const void *ctx, void **out, uint32_t max);

void moth_hook_free(moth_hook *h, const moth_alloc *a);

/* Once no run is inside any of its programs, and every function kept from
   it is freed: what those runs stored is the
   host's to make seen by this thread first, as freeing code a CPU may be
   running already asks. It lets go of the state's slots its programs name,
   which a later compile may give another name. */
void moth_chunk_free(moth_chunk *c, const moth_alloc *a);

#endif
