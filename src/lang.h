/* The compiler's own: tokens, the syntax tree, the arena they live in. */
#ifndef MOTH_LANG_INTERNAL_H
#define MOTH_LANG_INTERNAL_H

#include "moth_lang.h"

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
    T_FOR, T_IN, T_WHILE, T_MAX, T_BREAK, T_CONTINUE, T_WHEN,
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
} lang_kind;

typedef struct lang_node {
    uint8_t kind;
    uint8_t op;                 /* the token, for an operator or an assignment */
    uint8_t type;               /* a declared type, moth_type */
    uint8_t depth;              /* of an expression's tree, which code generation recurses */
    uint8_t elem;               /* an array's element, in bytes */
    uint8_t esign;              /* and whether a load of one extends its sign */
    uint32_t line, col;
    uint64_t ival;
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

/* The chunk as a block; 0 with e set. */
lang_node *parse_chunk(lang_parser *ps);

/* ---- errors --------------------------------------------------------------- */

int lang_fail(moth_lang_error *e, uint32_t line, uint32_t col, const char *what,
              const char *name, uint32_t namelen);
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

/* ---- compiling ------------------------------------------------------------ */

/* moth_compile, with the nodes a loop's copies may weigh and be unrolled
   given: moth_compile gives GEN_UNROLL_NODES. 0 has the VM repeat every loop
   with a body, and UINT32_MAX unrolls every one the instructions allow. A
   chunk means the same whichever it is given, which is what a test that
   compiles it more than one way checks. */
int lang_compile(moth_chunk **out, moth_state *s, uint32_t space, const char *src, size_t len,
                 const moth_lang_limits *lim, uint32_t unroll, const moth_alloc *a, moth_lang_error *e);

/* ---- the language's own helpers ------------------------------------------- */

#define LANG_H_FAULT    (MOTH_LANG_HELPERS + 1)     /* r1: a moth_lang_fault */
#define LANG_H_SUM      (MOTH_LANG_HELPERS + 2)     /* r1: a percpu slot; r0: its sum */
#define LANG_FAULT_TAG  0x6d6f7468ull               /* "moth", the top half of fault_addr */

#endif
