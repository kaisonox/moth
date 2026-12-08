/* What the code generator keeps while it compiles a chunk. */
#ifndef MOTH_GEN_H
#define MOTH_GEN_H

#include "lang.h"

#define GEN_MAX_PROGS   16      /* the top level and fifteen functions */

typedef struct gen_local {
    const char *name;
    uint32_t nlen;
    uint8_t type;
    int slot;                   /* below r10 */
    struct gen_local *next;
} gen_local;

typedef struct gen_global {
    const char *name;
    uint32_t nlen;
    uint32_t idx;               /* 8 bytes each, in map 0 */
    uint8_t type;
    struct gen_global *next;
} gen_global;

typedef struct gen_percpu {
    const char *name;
    uint32_t nlen;
    uint8_t type;
    uint32_t map;               /* a per-CPU array of one 8-byte value */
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
    uint32_t line;
    gen_code progs[GEN_MAX_PROGS];
    uint32_t nprogs;
    gen_global *globals;
    uint32_t nglobals;
    gen_percpu *percpus;
    uint32_t npercpu;
    uint32_t ctx_size;
    uintptr_t floor;
} gen_comp;

/* Fills progs[0] with the top level and the rest with its functions. On a
   failure the code buffers already made are the caller's to free. */
int gen_chunk(gen_comp *g, const lang_node *chunk);

#endif
