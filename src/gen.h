/* What the code generator keeps while it compiles a chunk. */
#ifndef MOTH_GEN_H
#define MOTH_GEN_H

#include "lang.h"

#define GEN_MAX_PROGS   16      /* the top level and fifteen functions */

typedef struct gen_local {
    const char *name;
    uint32_t nlen;
    uint8_t type;
    int slot;                   /* below r10; an array runs up from it */
    uint32_t count;             /* an array's N */
    struct gen_local *next;
} gen_local;

/* The state's tables, as a program names them. */
#define GEN_MAP_GLOBALS 0
#define GEN_MAP_PERCPU  1

/* A name in the state: its slot, 8 bytes into its table, is its for as long
   as the state lives. */
typedef struct chunk_name {
    char *name;                 /* the state's own copy */
    uint32_t nlen;
    uint32_t space;
    uint8_t percpu;
    uint8_t type;
    uint32_t slot;
} chunk_name;

struct moth_state {
    const moth_provider *pv;
    moth_helper *helpers;
    uint32_t nhelpers;
    moth_map maps[2];
    moth_map *mapp[2];
    uint32_t nmaps;             /* 1 when it holds no percpu value */
    uint32_t cap[2], used[2];   /* slots, by GEN_MAP_* */
    chunk_name *names;          /* cap[0] + cap[1] of them */
    uint32_t nnames;
};

/* A global the chunk names: one it declares, or one the state has. */
typedef struct gen_global {
    const char *name;
    uint32_t nlen;
    uint32_t idx;               /* its slot */
    uint8_t type;
    uint8_t declared;           /* by this chunk */
    struct gen_global *next;
} gen_global;

typedef struct gen_percpu {
    const char *name;
    uint32_t nlen;
    uint32_t idx;
    uint8_t type;
    uint8_t declared;
    struct gen_percpu *next;
} gen_percpu;

struct gen_label;

/* A global a function reads, or sets with `=`: one that does both is refused. */
typedef struct gen_touch {
    const gen_global *gl;
    uint8_t read, set;
    struct gen_touch *next;
} gen_touch;

typedef struct gen_code {
    moth_insn *insns;
    uint32_t n, cap;
    uint32_t frame;             /* stack bytes in use */
    uint16_t busy;              /* registers holding a value */
    uint8_t in_fn;              /* a function the host runs, not the top level */
    uint8_t answer;             /* what its returns answer, moth_type */
    uint8_t returns_void;
    const moth_ctx_type *ctx;
    struct gen_code *outer;
    const char *cname;          /* the name its context parameter goes by */
    uint32_t cnlen;
    gen_local *locals;
    gen_touch *touched;
    struct gen_label *exit;
} gen_code;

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
    gen_global *globals;
    uint32_t nglobals;          /* new to the state */
    gen_percpu *percpus;
    uint32_t npercpu;
    uint32_t ctx_size;
    uintptr_t floor;
} gen_comp;

/* Fills progs[0] with the top level and the rest with its functions. On a
   failure the code buffers already made are the caller's to free. */
int gen_chunk(gen_comp *g, const lang_node *chunk);

#endif
