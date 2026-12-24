/* SPDX-License-Identifier: GPL-2.0-only */
/* The compiler's own: tokens, the syntax tree, the arena they live in. */
#ifndef MOTH_LANG_INTERNAL_H
#define MOTH_LANG_INTERNAL_H

#include "moth.h"

#define LANG_MAX_NEST       64      /* brackets open at once, in the lexer */
#define LANG_MAX_EXPR       32      /* nested expressions */
#define LANG_MAX_BLOCK      16      /* nested blocks */
#define LANG_MAX_SLOTS      65536   /* in each of a state's tables */
#define LANG_MAX_BYTES      256     /* an array's, and a string's */
#define LANG_ARENA_BLOCK    8192
#define LANG_ARENA_DEFAULT  (64u << 10)

/* ---- arena ---------------------------------------------------------------- */

struct lang_block {
    struct lang_block *next;
    uint32_t used, size;
    /* bytes follow */
};

typedef struct lang_arena {
    const moth_alloc *a;
    struct lang_block *head;
    uint32_t total, cap;
} lang_arena;

void *lang_new(lang_arena *ar, uint32_t n);         /* zeroed, 8-aligned; 0 past cap */
void lang_arena_free(lang_arena *ar);

/* ---- tokens --------------------------------------------------------------- */

typedef enum lang_tok {
    T_EOF = 0, T_NL, T_INT, T_NAME, T_STRING,
    T_LPAREN, T_RPAREN, T_LBRACE, T_RBRACE, T_LBRACK, T_RBRACK,
    T_COMMA, T_DOT, T_DOTDOT, T_COLON, T_SEMI, T_AT, T_DOLLAR, T_ARROW,
    T_ASSIGN, T_ADDEQ, T_SUBEQ, T_OREQ, T_ANDEQ, T_XOREQ,
    T_EQ, T_NE, T_LT, T_LE, T_GT, T_GE, T_SHL, T_SHR,
    T_PLUS, T_MINUS, T_STAR, T_SLASH, T_PERCENT, T_AMP, T_PIPE, T_CARET,
    T_BANG, T_TILDE, T_ANDAND, T_OROR,
    /* keywords */
    T_FN, T_LET, T_GLOBAL, T_PERCPU, T_IF, T_ELSE, T_RETURN, T_TRUE, T_FALSE,
    T_FOR, T_IN, T_WHILE, T_MAX, T_BREAK, T_CONTINUE, T_WHEN, T_CONST,
    /* keywords of the language that this compiler does not build */
    T_DROP,
    T_BAD,
} lang_tok;

typedef struct lang_pos {
    uint32_t line, col;
} lang_pos;

typedef struct lang_token {
    lang_tok t;
    uint32_t line, col;
    const char *s;              /* into the source */
    uint32_t len;
    uint64_t ival;
} lang_token;

typedef struct lang_lexer {
    const char *src, *end, *p;
    uint32_t line;
    const char *line_start;
    uint8_t nest[LANG_MAX_NEST];    /* 1 where a newline ends a statement */
    uint32_t depth;
    lang_token tok;             /* the current one */
    moth_lang_error *e;
} lang_lexer;

void lex_init(lang_lexer *lx, const char *src, size_t len, moth_lang_error *e);
int lex_next(lang_lexer *lx);   /* 0, or -1 with e set */
/* The bytes a string token stands for, its escapes undone, into `out`,
   which has room for its length; how many. */
uint32_t lex_string(const lang_token *t, uint8_t *out);

/* ---- syntax tree ---------------------------------------------------------- */

typedef enum lang_kind {
    N_INT, N_BOOL, N_STRING, N_NAME, N_UNARY, N_BINARY, N_CALL, N_DOT, N_FN,
    N_LET, N_GLOBAL, N_PERCPU, N_ASSIGN, N_IF, N_RETURN, N_EXPR, N_BLOCK,
    N_FOR, N_WHILE, N_BREAK, N_CONTINUE, N_INDEX,
    N_LIST,                     /* [a, b, c]: its values from a, each the next of one before; ival the count */
    N_CONST,
} lang_kind;

typedef struct lang_node {
    uint8_t kind;
    uint8_t op;                 /* the token, for an operator or an assignment; T_NAME for a loop
                                   or an array whose count is `count` and not `ival` */
    uint8_t type;               /* a declared type, moth_type */
    uint8_t depth;              /* how deep code generation recurses into it: an operator one
                                   more than its operands, or than its second in a chain */
    uint8_t elem;               /* an array's element, in bytes */
    uint8_t esign;              /* and whether a load of one extends its sign */
    uint32_t line, col;
    union {
        uint64_t ival;
        const struct lang_node *up;     /* an operator's: the one it is the first operand of, in a chain */
        const struct lang_node *count;  /* a loop's max or an array's N, by a constant's name */
    };
    const char *name;
    uint32_t nlen;
    struct lang_node *a, *b, *c;
    struct lang_node *next;
} lang_node;

typedef struct lang_parser {
    lang_lexer lx;
    lang_arena *ar;
    moth_lang_error *e;
    uint32_t expr_depth, block_depth;
    uintptr_t floor;
} lang_parser;

/* The operator before `n` in its chain: `n`'s first operand, when that is an
   operator of the same precedence the parser linked to `n`, or 0. A chain is
   operators of one precedence, `a + b - c`, or of one of && and ||, but not
   comparisons: the compiler walks it by this, in a loop, and recurses only
   into each operator's second operand and the chain's first, so its length
   is not a nesting. From the last operator, a chain is walked down by
   lang_link and back up by `up`. */
static inline const lang_node *lang_link(const lang_node *n)
{
    return n->kind == N_BINARY && n->a->kind == N_BINARY && n->a->up == n ? n->a : 0;
}

/* What a loop's max and an array's N may be, written as an integer, which the
   parser holds to it, or as a constant's name, which gen_count_of does. */
#define LANG_MAX_TRIPS  32767
#define LANG_WHAT_TRIPS "max takes a number, or the name of a constant"
#define LANG_WHAT_ARRAY "the N of w[N] is a number, or the name of a constant"
#define LANG_WHY_TRIPS  "max is from 1 to 32767"
#define LANG_WHY_STATE  "w[N], N from 1 to 65535"
#define LANG_WHY_LET    "w[N], N at least 1 and no more than 256 bytes of them"

/* The chunk as a block; 0 with e set. */
lang_node *parse_chunk(lang_parser *ps);

/* ---- errors --------------------------------------------------------------- */

int lang_fail(moth_lang_error *e, uint32_t line, uint32_t col, const char *what,
              const char *name, uint32_t namelen);
int lang_fail_load(moth_lang_error *e, moth_load_err r, const moth_error *le);
#define LANG_FAIL_AT(e, n, what) lang_fail((e), (n)->line, (n)->col, (what), (n)->name, (n)->nlen)

/* Whether this frame is below `floor`, the lowest the stack may reach; 0 is
   no floor. A stack grows down on every target this builds for. */
static inline int lang_too_deep(uintptr_t floor)
{
    return floor != 0 && (uintptr_t)__builtin_frame_address(0) < floor;
}
#define LANG_TOO_DEEP "nested too deep for the compiler's stack"

int lang_eq(const char *a, uint32_t alen, const char *z);    /* a[0..alen) == z */
int lang_same(const char *a, const char *b, uint32_t n);    /* memcmp(a, b, n) == 0 */
uint32_t lang_len(const char *z);                           /* strlen(z) */

/* ---- compiling ------------------------------------------------------------ */

/* moth_compile, with the nodes a loop's copies may weigh and be unrolled
   given: moth_compile gives GEN_UNROLL_NODES. 0 has the VM repeat every loop
   with a body, and UINT32_MAX unrolls every one the instructions allow. A
   chunk means the same whichever it is given, which is what a test that
   compiles it more than one way checks. */
int lang_compile(moth_chunk **out, moth_state *s, uint32_t space, const char *src, size_t len,
                 const moth_lang_limits *lim, uint32_t unroll, const moth_alloc *a, moth_lang_error *e);

/* The same, each program left as the code generator lays it out, without
   what gen_opt.c does: as slow as it is plain, and what a test holds the
   other to. */
int lang_compile_plain(moth_chunk **out, moth_state *s, uint32_t space, const char *src, size_t len,
                       const moth_lang_limits *lim, uint32_t unroll, const moth_alloc *a, moth_lang_error *e);

/* ---- a chunk, under the API ---------------------------------------------- */

/* What moth_fn is made of, which tests and fuzzers reach to look at what the
   compiler made. The programs: 0 is the top level, and each function a host
   function took follows; a host runs one through moth_fn. */
const moth_prog *moth_chunk_prog(const moth_chunk *c, uint32_t idx);
uint32_t moth_chunk_nprogs(const moth_chunk *c);
uint32_t moth_chunk_cap_size(const moth_chunk *c, uint32_t idx);  /* the bytes of its block: 0 for none */
moth_type moth_chunk_result(const moth_chunk *c, uint32_t idx);    /* VOID when it answers nothing */

/* The tests of program idx's `when`, *n of them, as the chunk holds them: a
   test of MOTH_CAP holds in k where its value lies in the block. 0, and *n
   0, for a program without one. */
const moth_test *moth_chunk_when(const moth_chunk *c, uint32_t idx, uint32_t *n);

/* The fields of its context program idx reads, as moth_fn_reads says: 0
   for the top level, a program that takes no context, or past the last. */
uint64_t moth_chunk_reads(const moth_chunk *c, uint32_t idx);

/* The n tests `t` into `out`, each of MOTH_CAP given its value from `cap`,
   a block of the function's, and so a test as any other. With `cap` 0,
   they are copied as they are. `out` may be `t`. */
void moth_when_bind(const moth_test *t, uint32_t n, const void *cap, moth_test *out);

/* The fault the language names that ended the run `x`, and where in the
   chunk's text it is: 1 and its line and column, or 0 for a run that ended
   otherwise, or of another chunk's program. */
moth_lang_fault moth_lang_fault_of(const moth_exec *x);
int moth_chunk_where(const moth_chunk *c, const moth_exec *x, uint32_t *line, uint32_t *col);

/* ---- the language's own helpers ------------------------------------------- */

/* The parameters of a host function: those before its first MOTH_V_VOID. */
uint32_t lang_hostfn_params(const moth_hostfn *f);

/* A field's width in bytes, or 0 for a type no field has; whether it is
   signed into *sg. The compiler reads a field by it, and moth_when_pass too. */
static inline uint32_t lang_field_width(uint8_t type, int *sg)
{
    uint8_t t = (uint8_t)(type & ~MOTH_BE);

    *sg = t == MOTH_W_S8 || t == MOTH_W_S16 || t == MOTH_W_S32 || t == MOTH_V_S64;
    if (t == MOTH_W_U8 || t == MOTH_W_S8)
        return 1;
    if (t == MOTH_W_U16 || t == MOTH_W_S16)
        return 2;
    if (t == MOTH_W_U32 || t == MOTH_W_S32)
        return 4;
    return t == MOTH_V_U64 || t == MOTH_V_S64 ? 8 : 0;
}

/* The helper id of the provider's host function i. */
#define LANG_HOSTFN_ID(i)   ((int32_t)(i) + 1)
#define LANG_HOSTFN_AT(id)  ((uint32_t)(id) - 1)        /* and back */

#define LANG_H_FAULT    (MOTH_LANG_HELPERS + 1)     /* r1: a moth_lang_fault */
#define LANG_H_SUM      (MOTH_LANG_HELPERS + 2)     /* r1: a percpu slot; r0: its sum */
#define LANG_FAULT_TAG  0x6d6f7468ull               /* "moth", the top half of fault_addr */

#endif
