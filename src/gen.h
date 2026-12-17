/* SPDX-License-Identifier: GPL-2.0-only */
/* What the code generator keeps while it compiles a chunk. */
#ifndef MOTH_GEN_H
#define MOTH_GEN_H

#include "lang.h"

#define GEN_MAX_PROGS   16      /* the top level and fifteen functions */
#define GEN_MAX_INLINE  8       /* calls to a chunk's own functions, one inside another */
#define GEN_MAX_PARAMS  5       /* a chunk's own function takes this many */
#define GEN_INLINE_NODES 12     /* a function of no loop and at most this many nodes is inlined */
#define GEN_MAX_CAPS    8       /* the names a literal captures: its block at most 64 bytes */
#define GEN_UNROLL_NODES 256    /* a loop whose max times its nodes is at most this is unrolled */
#define GEN_WHEN_TESTS  16      /* a literal's when tests its context this many times at most */

typedef struct gen_local {
    const char *name;
    uint32_t nlen;
    uint8_t type;
    int slot;                   /* below r10; an array runs up from it. 0 when konst */
    uint32_t count;             /* an array's N */
    uint8_t elem;               /* its element, in bytes */
    uint8_t esign;              /* and whether a load of one extends its sign */
    uint8_t fixed;              /* a loop's own name: read, never assigned */
    uint8_t konst;              /* this copy of an unrolled loop knows it: `k` */
    uint16_t below;             /* every value it holds, read as unsigned, is less: a loop's
                                   name the VM repeats, from a constant start; 0 if not known */
    int64_t k;
    struct gen_local *next;
} gen_local;

/* A value a literal captured: the let of the code around it that it is, and
   each read of it in the literal, which finds its slot once the literal is
   compiled and the block is copied below its other values. */
typedef struct gen_capread {
    uint32_t pc;
    struct gen_capread *next;
} gen_capread;

/* A name a literal captured: a constant when `l` is one, and otherwise a
   value of its block, read at `reads`. */
typedef struct gen_cap {
    const gen_local *l;
    gen_capread *reads;
} gen_cap;

/* The kinds of name the state holds, each with a table of 8-byte slots that
   is the env map of the same index: MOTH_K_GLOBAL is map 0 and MOTH_K_PERCPU
   is map 1, so a kind indexes `cap`, `used` and `maps` alike. A kind that
   brings a map of its own takes an index from GEN_NKINDS up, and this
   correspondence is what it has to answer to; none does yet. */
#define GEN_NKINDS      2

/* A name in the state: its slot, 8 bytes into its kind's table, is its for as
   long as the state lives. */
typedef struct chunk_name {
    char *name;                 /* the state's own copy */
    uint32_t nlen;
    uint32_t space;
    uint8_t kind;               /* moth_kind */
    uint8_t type;               /* an array's element's */
    uint32_t slot;              /* an array's first */
    uint32_t count;             /* 0, or an array's N, its slots one after another */
} chunk_name;

struct moth_state {
    const moth_provider *pv;
    moth_helper *helpers;
    uint32_t nhelpers;
    moth_map maps[MOTH_MAX_MAPS];
    moth_map *mapp[MOTH_MAX_MAPS];
    uint32_t nmaps;             /* 1 when it holds no percpu value */
    uint32_t cap[GEN_NKINDS], used[GEN_NKINDS];     /* slots, by moth_kind; used is the most
                                                       ever given, each slot past it new */
    chunk_name *names;          /* cap[0] + cap[1] of them */
    uint32_t nnames;
    uint32_t *refs;             /* for each slot, gen_ref's: what holds it */
    uint32_t flags;             /* MOTH_LANES_OWNED, or 0 */
};

/* Where in `s->refs` the count of slot `idx` of `kind` is: what holds the
   slot, a name of the state that has it and each chunk whose programs name
   it, one each. A slot whose count is 0 is free to give another name. Only
   a compile and a forget add to a count or read one, and the host
   serializes those; a chunk freed takes its own from any thread, at once,
   so every change is atomic. A kind's counts follow the kinds' before it. */
static inline uint32_t gen_ref(const moth_state *s, uint8_t kind, uint32_t idx)
{
    uint32_t k;

    for (k = 0; k < kind; k++)
        idx += s->cap[k];
    return idx;
}

/* A name of the state the chunk reaches: one it declares, or one the state
   already had. Its kind says which table its slot is in. */
typedef struct gen_sym {
    const char *name;
    uint32_t nlen;
    uint32_t idx;               /* its slot in its kind's table, an array's first */
    uint8_t kind;               /* moth_kind */
    uint8_t type;               /* an array's element's */
    uint8_t declared;           /* by this chunk */
    uint8_t added;              /* and new to the state: its slot is this chunk's to commit */
    uint16_t seq;               /* if added, among the names of its kind it adds, in the text */
    uint16_t count;             /* 0, or an array's N: a table's slots, less one, at most */
    struct gen_sym *next;
} gen_sym;

/* A function the chunk declares by name. It is not data: a call to it is
   its body, compiled again where the call is, so the place it is called
   from is the place it is checked against. */
typedef struct gen_fn {
    const char *name;
    uint32_t nlen;
    const lang_node *node;      /* its N_FN: parameters, body, result type */
    uint8_t inlining;           /* on the way into its own body: a cycle */
    uint8_t inline_ok;          /* small, and no loop: compiled where it is called */
    struct gen_fn *next;
} gen_fn;

struct gen_ool;

struct gen_label;

/* A global a function reads, or sets with `=`: one that does both is refused. */
typedef struct gen_touch {
    const gen_sym *sym;
    uint8_t read, set;
    struct gen_touch *next;
} gen_touch;

typedef struct gen_code {
    moth_insn *insns;
    uint32_t n, cap;
    uint32_t frame;             /* stack bytes in use */
    uint32_t frame_max;         /* and the most at once */
    uint16_t busy;              /* registers holding a value */
    uint8_t in_fn;              /* a function the host runs, not the top level */
    uint8_t answer;             /* what its returns answer, moth_type */
    uint8_t returns_void;
    uint8_t nwhen;              /* the tests of a literal's when, at `when` */
    uint8_t loops;              /* loops the VM runs, open here: fewer than the blocks
                                   one inside another the parser takes */
    uint8_t loops_max;          /* and the most at once */
    const moth_ctx_type *ctx;
    struct gen_code *outer;
    const char *cname;          /* the name its context parameter goes by */
    uint32_t cnlen;
    uint8_t ncap;               /* the names a literal captured, at `caps`, each way its loops compile */
    uint8_t nblock;             /* and those its block holds, in this order: all but the constants */
    const char *hidden;         /* that name, while a function with a name is
                                   compiled here: out of scope, and said so */
    uint32_t hiddenlen;
    gen_local *locals;
    gen_touch *touched;
    struct gen_label *exit;
    struct gen_label *brk;      /* where `break` goes; 0 outside a loop */
    struct gen_label *cont;     /* where `continue` goes: this copy's end */
    struct gen_code *prog;      /* the program this code is part of: itself, or the one a
                                   function compiled for it is called from */
    struct gen_ool *self;       /* the function this code is, or 0 for the program's body */
    struct gen_ool *ools;       /* a program's functions compiled for it, latest first */
    struct gen_site *sites;     /* and every call to one */
    moth_test *when;            /* a literal's when, as the host reads it */
    gen_cap *caps;              /* room for GEN_MAX_CAPS, once it captures a name */
} gen_code;

/* A function of the chunk compiled once for one program, which calls it: a
   buffer of its own until the program is laid out, and then after the
   program's body, every function after each that calls it. */
typedef struct gen_ool {
    gen_fn *f;                  /* the function */
    const lang_node *at;        /* where a refusal of it points */
    const lang_node **deep;     /* the first loop of each level in it, from 1 to MOTH_MAX_CALLS:
                                   where a refusal for depth points, once it is known */
    gen_code code;
    uint8_t result;
    uint8_t seen;               /* laid out, or on the way */
    uint32_t start;             /* where it was laid */
    uint32_t base;              /* its callers' frames, on the deepest way in */
    uint32_t depth;             /* calls and loops open while it runs, on the deepest way in */
    struct gen_ool *next;       /* in its program */
    struct gen_ool *all;        /* in the chunk: every buffer to free */
} gen_ool;

/* A call to one: the instruction to patch once the program is laid out. */
typedef struct gen_site {
    gen_ool *from;              /* the function it is in, or 0 for the program's body */
    uint32_t pc;                /* in that code */
    uint32_t loops;             /* the loops open at it */
    gen_ool *to;
    struct gen_site *next;
} gen_site;

/* A fault the language names, and the place in the text of what makes it.
   Until its program is laid out, its call is at `pc` in the code of `from`
   that `in` is made of; then at `pc` in program `prog`, and `in` is 0. */
typedef struct gen_fault {
    const gen_code *in;
    const gen_ool *from;        /* 0 for the program's body */
    uint32_t prog, pc;
    uint32_t line, col;
} gen_fault;

typedef struct gen_comp {
    const moth_alloc *a;
    lang_arena *ar;
    moth_lang_error *e;
    const moth_provider *pv;
    moth_state *s;
    uint32_t space;
    uint32_t line;
    gen_code progs[GEN_MAX_PROGS];
    uint32_t nprogs;
    gen_sym *syms;
    uint32_t ndecl[GEN_NKINDS]; /* new to the state, by moth_kind */
    uint32_t nfresh[GEN_NKINDS];    /* of those, the slots past the state's used */
    uint32_t reuse[GEN_NKINDS];     /* where to look for a slot free again, past those taken */
    gen_fn *fns;                /* the chunk's own functions, latest first */
    gen_ool *ools;              /* every one compiled for a program, to free */
    gen_fault *faults;          /* every program's, from the host's allocator, not the
                                   arena, so the copies of an unrolled loop take no more of it */
    uint32_t nfaults, fcap;
    uint32_t inlining;          /* calls open at once */
    uint32_t ctx_size;
    uint32_t max_insns;         /* in one program */
    uint32_t unroll;            /* the nodes a loop's copies may weigh and be unrolled:
                                   GEN_UNROLL_NODES but where a test compares */
    uint64_t max_cost;          /* the steps of its longest run, as the env's */
    uintptr_t floor;
} gen_comp;

/* A field's width in bytes, or 0 for a type no field has; whether it is
   signed into *sg. The compiler reads a field by it, and moth_when_pass too. */
uint32_t gen_field_width(uint8_t type, int *sg);

/* What test `t` compares, read from `ctx`: moth_when_pass and moth_hook read
   by it. */
uint64_t chunk_when_value(const moth_test *t, const uint8_t *ctx);

/* Fills progs[0] with the top level and the rest with its functions. On a
   failure the code buffers already made are the caller's to free. */
int gen_chunk(gen_comp *g, const lang_node *chunk);

#endif
