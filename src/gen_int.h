/* SPDX-License-Identifier: GPL-2.0-only */
/* What the code generator's files share. gen.h is what the chunk sees of
   it; this is what its files see of one another:

     gen.c       errors, the instruction buffer and its labels, registers
                 and the frame, names, types; and the programs, linked
     gen_expr.c  expressions, conditions as jumps, and the bytes a string
                 is compared with
     gen_call.c  calls: to the host, fallible ones, swap and cas, and to the
                 chunk's own functions, inlined or compiled for a program
     gen_stmt.c  statements: assignments, lets, declarations, return, blocks
     gen_loop.c  loops, unrolled or repeated by the VM
     gen_when.c  a literal's when: its tests of the context, as clauses the
                 host is given, and the test its program starts with
     gen_opt.c   a program the host runs, once it is laid out: its lets in
                 registers, and what then does nothing left out

   They call one another round: an expression holds a call, a call to a
   function of the chunk's own inlines its block, a block holds statements,
   and statements hold expressions and loops. */
#ifndef MOTH_GEN_INT_H
#define MOTH_GEN_INT_H

#include "lang.h"
#include "gen.h"
#include "isa.h"

#define GEN_INSN(op_, d, s, o, k) \
    ((moth_insn){ .op = (uint8_t)(op_), .regs = (uint8_t)(((s) << 4) | (d)), .off = (int16_t)(o), .imm = (int32_t)(k) })

#define GEN_FP      10
#define GEN_CTX     6       /* r1 on entry to a function the host runs, kept here */
#define GEN_NOREG   (-1)
#define GEN_KEPT    0x3c0u  /* r6 to r9, what a call keeps; r0 to r5 are the VM's across it */

/* A value an expression has left: in a register, or a constant not yet in one. */
/* When a value is known, earliest first. One known by the time its code is
   compiled is a constant there, `k`: it folds, and stands in an instruction.
   A value made of two is known when the later of them is; one an
   instruction makes from a value in a register is the run's. */
enum {
    GEN_AT_COMPILE,         /* when the chunk compiles: a constant wherever it is used */
    GEN_AT_COPY,            /* when a copy of an unrolled loop compiles, which knows the
                               loop's name: a constant in that copy, and a value where the
                               VM repeats the loop. One no run may have, an index past its
                               array or a divisor 0, ends the run where it runs, as the
                               loop the VM repeats would, and is not refused */
    GEN_AT_TAKE,            /* when the host function takes the literal it is read in: a
                               name the literal captured, read as it is, in a register,
                               and `k` where it lies in the block */
    GEN_AT_RUN              /* when a run reaches it: in a register */
};

typedef struct gen_val {
    int reg;
    uint8_t type;
    uint8_t known;          /* GEN_AT_*: when it is known */
    int64_t k;
} gen_val;

/* A constant where it is compiled: `k`, and no register. */
static inline int gen_konst(const gen_val *v)
{
    return v->known <= GEN_AT_COPY;
}

typedef struct gen_label {
    int32_t head;           /* the last jump to it, chained through off; -1 for none */
    int32_t pos;            /* -1 until placed */
} gen_label;

/* What a name means where code reads or writes it: the first scope that has
   it, in the order they nest. gen_name_of decides it for every use of a name,
   so a name read, written, given to swap, cas or starts, or with a dot after
   it means one thing. */
enum {
    GEN_NAME_NONE,
    GEN_NAME_CTX,           /* the context of the function the host runs */
    GEN_NAME_LOCAL,         /* a let of this code */
    GEN_NAME_OUTER,         /* a let of the code around a literal: a capture */
    GEN_NAME_SYM,           /* a name of the state */
    GEN_NAME_CONST,         /* a constant, the chunk's or the provider's */
    GEN_NAME_HIDDEN         /* the context of the function a named one is called inside */
};

typedef struct gen_meaning {
    gen_local *l;
    gen_sym *sym;
    int64_t k;                  /* a constant's value, and its type */
    uint8_t type;
} gen_meaning;

/* The language's own functions, which a call by the name reaches before any
   function of the chunk's or the host's: gen_builtin tells them apart. */
enum {
    GEN_BUILTIN_NONE,
    GEN_BUILTIN_STARTS,     /* starts(b, "…") */
    GEN_BUILTIN_SWAP,       /* swap(g, v) */
    GEN_BUILTIN_CAS,        /* cas(g, old, new) */
    GEN_BUILTIN_CONV,       /* u8(x) … s64(x) */
    GEN_BUILTIN_LOG2,       /* log2(x) */
    GEN_BUILTIN_LANE        /* lane(x), lane(h[i]) */
};

#define GEN_TOO_DEEP "functions and loops the VM runs, inside one another, past 8 deep"
#define GEN_NO_CTX "a function with a name does not see the context of the function it is called inside"
#define GEN_CAP_WRITE "a function cannot write a let of the code around it: it reads the value it captured"
#define GEN_CAP_ARRAY "a function captures a u64, s64, bool or handle of the code around it, not an array"

/* ---- gen.c -------------------------------------------------------------- */

/* Gives back register `r`, taken by gen_reg. */
static inline void gen_reg_free(gen_code *c, int r)
{
    c->busy &= (uint16_t)~(1u << r);
}

int gen_fail(gen_comp *g, const lang_node *n, const char *what);
int gen_fail_plain(gen_comp *g, const lang_node *n, const char *what);
int gen_fail_start(gen_comp *g, const lang_node *n, const char *what);
void *gen_new(gen_comp *g, const lang_node *at, uint32_t size);
int gen_emit(gen_comp *g, gen_code *c, moth_insn in);
gen_label *gen_label_new(gen_comp *g);
int gen_jump(gen_comp *g, gen_code *c, uint8_t op, int dst, int src, int32_t imm, gen_label *l);
void gen_place(gen_code *c, gen_label *l);
int gen_reg(gen_comp *g, gen_code *c, const lang_node *at);
void gen_free(gen_code *c, gen_val *v);
int gen_slot(gen_comp *g, gen_code *c, const lang_node *at);
int gen_held(gen_code *c, uint32_t size);
int gen_fits32(int64_t k);
int gen_mov_k(gen_comp *g, gen_code *c, int dst, int64_t k);
int gen_inreg(gen_comp *g, gen_code *c, gen_val *v, const lang_node *at);
int gen_map_addr(gen_comp *g, gen_code *c, int dst, uint32_t map, uint32_t off);
gen_local *gen_local_find(gen_code *c, const char *s, uint32_t n);
gen_sym *gen_sym_find(gen_comp *g, const char *s, uint32_t n);
gen_sym *gen_sym_of(gen_comp *g, const char *s, uint32_t n, uint8_t kind);
gen_fn *gen_fn_find(gen_comp *g, const char *s, uint32_t n);
int gen_const_find(gen_comp *g, const char *s, uint32_t n, gen_meaning *m);
int gen_is_ctx(const gen_code *c, const lang_node *n);
int gen_name_of(gen_comp *g, gen_code *c, const lang_node *n, gen_meaning *m);
int gen_count_of(gen_comp *g, gen_code *c, const lang_node *n, uint32_t *count);
const moth_hostfn *gen_hostfn_find(gen_comp *g, const lang_node *callee);
uint32_t gen_array_width(uint8_t t);
int gen_is_int(uint8_t t);
int gen_compatible(uint8_t to, uint8_t from);
uint8_t gen_arith_type(uint8_t a, uint8_t b);
int gen_call_site(gen_comp *g, gen_code *c, gen_ool *to, const lang_node *at, moth_insn call);
int gen_fault_at(gen_comp *g, gen_code *c, const lang_node *at);
int gen_body(gen_comp *g, gen_code *c, const lang_node *body);
int gen_compile_fn(gen_comp *g, gen_code *outer, const moth_ctx_type *ctx, const lang_node *lit,
                   uint32_t *idx);

/* ---- gen_expr.c --------------------------------------------------------- */

/* Where the elements of an array lie: a let's on the stack, a field's in
   the context, a name's of the state in its table. */
enum { GEN_IN_STACK, GEN_IN_CTX, GEN_IN_STATE };

/* Bytes a string is compared with: a `let b: u8[N]` on the stack, or a u8
   field of the context that takes an index, read whole. */
typedef struct gen_bytes {
    int base;                   /* GEN_FP or GEN_CTX */
    int off;                    /* of the first byte, from base */
    uint32_t count;
    uint8_t elem;               /* the width of each, in bytes */
    uint8_t ctx;                /* a field: no read lands past its last byte */
} gen_bytes;

/* One piece of a comparison with a string: `k` of its bytes, at `p` within
   a load of `w` bytes at `off`, and what they hold, little-endian. */
typedef struct gen_piece {
    int off;
    uint8_t w, p, k;
    uint64_t lit;
} gen_piece;

int gen_index_check(gen_comp *g, gen_code *c, uint8_t in, uint32_t count, const lang_node *at,
                    const lang_node *idx, gen_val *iv);
int gen_touch_global(gen_comp *g, gen_code *c, const gen_sym *sym, int set, const lang_node *at);
uint8_t gen_size_of(uint8_t elem);
uint8_t gen_elem_load(const gen_local *l);
int gen_index_at(gen_comp *g, gen_code *c, const lang_node *n, const gen_local **out, int *reg,
                 int *off);
int gen_ctx_index(gen_comp *g, gen_code *c, const lang_node *n, gen_val *v);
int gen_expr(gen_comp *g, gen_code *c, const lang_node *n, gen_val *v);
int gen_bool_value(gen_comp *g, gen_code *c, const lang_node *n, gen_val *v);
int gen_const_value(gen_comp *g, gen_code *c, const lang_node *n, gen_val *v);
int gen_branch(gen_comp *g, gen_code *c, const lang_node *n, int when, gen_label *l);
const gen_local *gen_array_arg(gen_comp *g, gen_code *c, const lang_node *n, const char *what);
gen_sym *gen_state_array(gen_comp *g, gen_code *c, const lang_node *n);
int gen_state_index(gen_comp *g, gen_code *c, const lang_node *n, const gen_sym *sym, gen_val *iv);
int gen_state_addr(gen_comp *g, gen_code *c, const lang_node *n, const gen_sym *sym, gen_val *iv, int *r);
int gen_cap_name(gen_comp *g, gen_code *c, const lang_node *n, const gen_local *l,
                 uint32_t *i, uint32_t *b);
const moth_field *gen_ctx_field(gen_comp *g, gen_code *c, const lang_node *n);
int gen_bytes_of(gen_comp *g, gen_code *c, const lang_node *n, const char *what, gen_bytes *b);
int gen_string_len(gen_comp *g, const gen_bytes *b, const lang_node *str, int whole,
                   uint32_t *m);
int gen_string_piece(const gen_bytes *b, const lang_node *str, uint32_t m, uint32_t *i,
                     gen_piece *pc);

/* ---- gen_call.c --------------------------------------------------------- */

int gen_builtin(const char *name, uint32_t len, int *bits, int *sg);
int gen_fn_regs(const moth_hostfn *fn);
int gen_call_helper(gen_comp *g, gen_code *c, int32_t id, gen_val *args, int nargs, uint8_t result,
                    gen_val *out, const lang_node *at, gen_ool *to);
int gen_small(const lang_node *n, int budget);
int gen_call(gen_comp *g, gen_code *c, const lang_node *n, gen_val *v);

/* ---- gen_stmt.c --------------------------------------------------------- */

int gen_return(gen_comp *g, gen_code *c, const lang_node *at, const lang_node *e);
int gen_stmt(gen_comp *g, gen_code *c, const lang_node *n);
int gen_block(gen_comp *g, gen_code *c, const lang_node *b);

/* ---- gen_loop.c --------------------------------------------------------- */

int gen_loop(gen_comp *g, gen_code *c, const lang_node *n);

/* ---- gen_when.c --------------------------------------------------------- */

int gen_when(gen_comp *g, gen_code *c, const lang_node *n);

/* ---- gen_opt.c ---------------------------------------------------------- */

int gen_opt(gen_comp *g, gen_code *prog, uint32_t idx);

#endif
