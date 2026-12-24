/* SPDX-License-Identifier: GPL-2.0-only */
/* What a compile leaves and a run reads: the state, a chunk, and what a run
   of each of its programs needs. state.c and fn.c, which a host that only
   runs functions links with the VM and without the compiler, need this and
   lang.h, and nothing of the code generator's. */
#ifndef MOTH_CHUNK_H
#define MOTH_CHUNK_H

#include "lang.h"

#define GEN_MAX_PROGS   16      /* the top level and fifteen functions */
#define GEN_MAX_CAPS    8       /* the names a literal captures: its block at most 64 bytes */

/* ---- the state ------------------------------------------------------------ */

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

void chunk_env(moth_env *env, const moth_state *s, uint32_t ctx_size, uint32_t cap_size,
               uint32_t max_insns, uint64_t max_cost);

/* ---- a chunk -------------------------------------------------------------- */

/* A fault the language names, at `pc` in its program, and the place in the
   text of what makes it. */
typedef struct chunk_place {
    uint32_t pc;
    uint32_t line, col;
} chunk_place;

/* A program, and all a run of it reads: a function the host keeps points at
   its own. */
typedef struct chunk_prog {
    moth_prog prog;
    moth_env env;               /* what it is loaded against: its own record's size, and its block's */
    const moth_test *when;      /* a literal's when: a test of MOTH_CAP not given its value */
    uint32_t nwhen;
    uint32_t nplaces;
    const chunk_place *places;
    uint64_t reads;             /* the fields of its context it reads */
    uint32_t hands;             /* bit i: a run of it may hand a host function program i, by that
                                   index, which its instructions hold. A literal is compiled
                                   before the end of the code it is in, so a function's are all
                                   below its own */
    uint8_t result;             /* moth_type */
} chunk_prog;

/* What a compile makes, or an unpack: what moth_fn_keep finds a function in, by
   the index the run hands on. */
struct moth_chunk {
    const moth_state *s;        /* what its programs run on, which outlives it */
    uint32_t fns;               /* one unpacked: the functions of it there are, the last freed
                                   taking it along; 0 for one compiled, the host's to free */
    moth_test *tests;           /* every program's when, one after another; and */
    chunk_place *places;        /* every program's faults, the same way: each 0 for one
                                   unpacked, which has them after its programs */
    uint32_t *slots;            /* where in the state's counts that of each slot its programs name is */
    uint32_t nslots;            /* each holding one of those counts */
    uint32_t nprogs;
    chunk_prog progs[];         /* 0 is the top level; one unpacked has none there, and no
                                   program, `n` 0, at each index its bytes did not hold */
};

/* Its programs, what they need and itself, with no slot of the state's let go. */
void chunk_free(moth_chunk *c, const moth_alloc *a);

/* One function of `c`, one unpacked, fewer, and `c` freed with the last. */
void chunk_put(moth_chunk *c, const moth_alloc *a);

/* A function of program `prog` of `c`, with a copy of the block at `cap`, as
   many bytes as the program has one of, and its when bound to it: 0, or -1
   for no memory. */
int chunk_fn(moth_fn **out, moth_chunk *c, uint32_t prog, const void *cap, const moth_alloc *a);

/* A function the host keeps: its program, the block of what it captured, and
   its when, each test of a name it captured given its value. */
struct moth_fn {
    const chunk_prog *p;        /* its chunk's, which p->env.owner is */
    moth_chunk *own;            /* that chunk, for one unpacked, and one of its `fns`; else 0 */
    uint32_t nwhen;
    moth_test *when;            /* after the block, in the same allocation */
    uint64_t cap[];
};

#endif
