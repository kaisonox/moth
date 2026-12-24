/* SPDX-License-Identifier: GPL-2.0-only */
/* Tokens into a syntax tree. Recursive descent with precedence climbing; the
   recursion is counted, so text cannot take the stack. */
#include "lang.h"

#define PS_TOK(ps)  ((ps)->lx.tok)
#define PS_POS(ps)  ((lang_pos){ (ps)->lx.tok.line, (ps)->lx.tok.col })

static lang_node *parse_expr(lang_parser *ps);
static lang_node *parse_block(lang_parser *ps);
static lang_node *parse_stmt(lang_parser *ps);

static lang_node *parse_fail(lang_parser *ps, const char *what)
{
    const lang_token *t = &PS_TOK(ps);

    lang_fail(ps->e, t->line, t->col, what,
              t->t == T_NAME ? t->s : 0, t->t == T_NAME ? t->len : 0);
    return 0;
}

static int parse_next(lang_parser *ps)
{
    return lex_next(&ps->lx);
}

static void parse_skip_nl(lang_parser *ps, int *ok)
{
    while (*ok && PS_TOK(ps).t == T_NL)
        if (parse_next(ps) != 0)
            *ok = 0;
}

static lang_node *parse_node(lang_parser *ps, lang_kind kind, lang_pos at)
{
    lang_node *n = lang_new(ps->ar, sizeof(*n));

    if (n == 0) {
        lang_fail(ps->e, at.line, at.col, "the chunk is past the compile arena", 0, 0);
        return 0;
    }
    n->depth = 1;
    n->kind = (uint8_t)kind;
    n->line = at.line;
    n->col = at.col;
    return n;
}

/* A node over its children: deeper than LANG_MAX_EXPR is refused. */
static lang_node *parse_over(lang_parser *ps, lang_node *n, const lang_node *x, const lang_node *y)
{
    uint8_t d = x != 0 ? x->depth : 0;

    if (y != 0 && y->depth > d)
        d = y->depth;
    if (d + 1 > LANG_MAX_EXPR) {
        lang_fail(ps->e, n->line, n->col, "an expression nested too deep", 0, 0);
        return 0;
    }
    n->depth = (uint8_t)(d + 1);
    return n;
}

static int parse_expect(lang_parser *ps, lang_tok t, const char *what)
{
    if (PS_TOK(ps).t != t) {
        parse_fail(ps, what);
        return -1;
    }
    return parse_next(ps);
}

/* The types a declaration may name. */
static int parse_is_width(const lang_token *t)
{
    static const char *const w[] = { "u8", "u16", "u32", "u64", "s8", "s16", "s32", "s64" };
    unsigned i;

    for (i = 0; i < sizeof(w) / sizeof(w[0]); i++)
        if (lang_eq(t->s, t->len, w[i]))
            return 1;
    return 0;
}

/* The count of `n`, a loop's max or an array's N: an integer from 1 to
   `most`, else refused as `why`; or a name, which is a constant's or refused
   as `n` compiles. `what` is anything else's refusal. */
static int parse_count(lang_parser *ps, lang_node *n, uint32_t most, const char *what, const char *why)
{
    lang_node *name;

    if (PS_TOK(ps).t == T_NAME) {
        if ((name = parse_node(ps, N_NAME, PS_POS(ps))) == 0)
            return -1;
        name->name = PS_TOK(ps).s;
        name->nlen = PS_TOK(ps).len;
        n->op = T_NAME;
        n->count = name;
        return parse_next(ps);
    }
    if (PS_TOK(ps).t != T_INT)
        return parse_fail(ps, what), -1;
    if (PS_TOK(ps).ival == 0 || PS_TOK(ps).ival > most)
        return parse_fail(ps, why), -1;
    n->ival = PS_TOK(ps).ival;
    return parse_next(ps);
}

/* `w[N]`: N elements of a width, at most 256 bytes of them in a let; in the
   state, of 8 bytes each, a slot, and at most as many as a table holds. */
__attribute__((__noinline__)) static int parse_array(lang_parser *ps, const lang_token *name, lang_node *n)
{
    static const struct { const char *s; uint8_t elem, sg; } w[] = {
        { "u8", 1, 0 }, { "u16", 2, 0 }, { "u32", 4, 0 }, { "u64", 8, 0 },
        { "s8", 1, 1 }, { "s16", 2, 1 }, { "s32", 4, 1 }, { "s64", 8, 1 },
    };
    unsigned i;

    for (i = 0; i < sizeof(w) / sizeof(w[0]); i++)
        if (lang_eq(name->s, name->len, w[i].s)) {
            n->elem = w[i].elem;
            n->esign = w[i].sg;
            break;
        }
    if (parse_next(ps) != 0)
        return -1;
    if (n->kind == N_GLOBAL || n->kind == N_PERCPU) {
        if (n->elem != 8) {
            lang_fail(ps->e, name->line, name->col, "an array in the state is of u64 or s64, a slot each", 0, 0);
            return -1;
        }
        if (parse_count(ps, n, LANG_MAX_SLOTS - 1, LANG_WHY_STATE, LANG_WHY_STATE) != 0)
            return -1;
    } else if (parse_count(ps, n, LANG_MAX_BYTES / n->elem, LANG_WHY_LET, LANG_WHY_LET) != 0) {
        return -1;
    }
    n->type = MOTH_P_U8_ARRAY;          /* an array; `elem` says of what */
    return parse_expect(ps, T_RBRACK, "] after w[N");
}

/* A type; `size` takes an array's N. */
__attribute__((__noinline__)) static int parse_type(lang_parser *ps, lang_node *n)
{
    uint8_t *type = &n->type;
    lang_token t = PS_TOK(ps);

    if (t.t != T_NAME) {
        parse_fail(ps, "a type");
        return -1;
    }
    if (parse_is_width(&t)) {
        if (parse_next(ps) != 0)
            return -1;
        if (PS_TOK(ps).t == T_LBRACK)
            return parse_array(ps, &t, n);
        if (lang_eq(t.s, t.len, "u64"))
            *type = MOTH_V_U64;
        else if (lang_eq(t.s, t.len, "s64"))
            *type = MOTH_V_S64;
        else
            return lang_fail(ps->e, t.line, t.col, "u8 … s32 are widths at a store: a value is a u64 or "
                                                   "an s64, and u8[N] an array", 0, 0);
        return 0;
    }
    if (lang_eq(t.s, t.len, "bool"))
        *type = MOTH_V_BOOL;
    else if (lang_eq(t.s, t.len, "handle"))
        *type = MOTH_V_HANDLE;
    else {
        parse_fail(ps, "a type this compiler builds: u64, s64, bool, handle or u8[N]");
        return -1;
    }
    return parse_next(ps);
}

static int parse_prec(lang_tok t)
{
    switch (t) {
    case T_OROR: return 1;
    case T_ANDAND: return 2;
    case T_EQ: case T_NE: case T_IN: return 3;
    case T_LT: case T_LE: case T_GT: case T_GE: return 4;
    case T_PIPE: return 5;      /* above the comparisons, unlike C: x & 1 == 1 is (x & 1) == 1 */
    case T_CARET: return 6;
    case T_AMP: return 7;
    case T_SHL: case T_SHR: return 8;
    case T_PLUS: case T_MINUS: return 9;
    case T_STAR: case T_SLASH: case T_PERCENT: return 10;
    default: return 0;
    }
}

/* Whether an operator of `prec` after `lhs` makes a chain of the two
   (lang_link): `lhs` is an operator of the same precedence, not a comparison. */
static int parse_chains(const lang_node *lhs, int prec)
{
    return lhs->kind == N_BINARY && parse_prec((lang_tok)lhs->op) == prec &&
           prec != parse_prec(T_EQ) && prec != parse_prec(T_LT);
}

/* `fn` already read. With `named`, a name may follow, and then the function
   is one the chunk calls: its parameters are typed, and so is its result.
   Without, it is a literal, whose types come from the host function it goes
   to. The name, if there is one, is the node's. */
__attribute__((__noinline__)) static lang_node *parse_fn(lang_parser *ps, int named)
{
    lang_pos at = PS_POS(ps);
    lang_node *fn = parse_node(ps, N_FN, at), **tail;

    if (fn == 0 || parse_next(ps) != 0)
        return 0;
    if (PS_TOK(ps).t == T_NAME) {
        if (!named)
            return parse_fail(ps, "a function with a name is declared at top level, "
                                  "not where a value goes");
        fn->name = PS_TOK(ps).s;
        fn->nlen = PS_TOK(ps).len;
        if (parse_next(ps) != 0)
            return 0;
    }
    named = fn->name != 0;
    if (parse_expect(ps, T_LPAREN, named ? "( after a function's name" : "( after fn") != 0)
        return 0;
    tail = &fn->a;
    while (PS_TOK(ps).t != T_RPAREN) {
        lang_node *p;

        if (PS_TOK(ps).t != T_NAME)
            return parse_fail(ps, "a parameter's name");
        if ((p = parse_node(ps, N_NAME, PS_POS(ps))) == 0)
            return 0;
        p->name = PS_TOK(ps).s;
        p->nlen = PS_TOK(ps).len;
        *tail = p;
        tail = &p->next;
        if (parse_next(ps) != 0)
            return 0;
        if (PS_TOK(ps).t == T_COLON) {
            if (!named)
                return parse_fail(ps, "a literal's parameter takes its type from the host function: write fn(e)");
            if (parse_next(ps) != 0 || parse_type(ps, p) != 0)
                return 0;
            if (p->type == MOTH_P_U8_ARRAY)
                return parse_fail(ps, "a parameter is one word: an array goes to a host function");
        } else if (named) {
            return parse_fail(ps, "a parameter of a function with a name says its type: n: u64");
        }
        if (PS_TOK(ps).t == T_COMMA) {
            if (parse_next(ps) != 0)
                return 0;
        } else if (PS_TOK(ps).t != T_RPAREN) {
            return parse_fail(ps, ", or ) in a parameter list");
        }
    }
    if (parse_next(ps) != 0)
        return 0;
    if (PS_TOK(ps).t == T_ARROW) {
        if (!named)
            return parse_fail(ps, "a literal answers the host one word: write no -> type");
        if (parse_next(ps) != 0 || parse_type(ps, fn) != 0)
            return 0;
        if (fn->type == MOTH_P_U8_ARRAY)
            return parse_fail(ps, "a function answers one word");
    }
    /* `when` and a test of the context: the literal's, held in c */
    if (PS_TOK(ps).t == T_WHEN) {
        int ok = 1;

        if (named)
            return parse_fail(ps, "a function with a name has no when: it is for a literal a host runs");
        if (parse_next(ps) != 0)
            return 0;
        parse_skip_nl(ps, &ok);
        if (!ok || (fn->c = parse_expr(ps)) == 0)
            return 0;
    }
    if (PS_TOK(ps).t != T_LBRACE)
        return parse_fail(ps, "{ after a parameter list");
    fn->b = parse_block(ps);
    return fn->b != 0 ? fn : 0;
}

/* `[a, b, c]`: one value or more, as many as an array of u8 holds. */
static lang_node *parse_list(lang_parser *ps)
{
    lang_node *n = parse_node(ps, N_LIST, PS_POS(ps)), **tail;
    const lang_node *deepest = 0;

    if (n == 0 || parse_next(ps) != 0)
        return 0;
    tail = &n->a;
    while (PS_TOK(ps).t != T_RBRACK) {
        lang_node *e;

        if (n->ival == LANG_MAX_BYTES)
            return parse_fail(ps, "a list of more than 256 values");
        if ((e = parse_expr(ps)) == 0)
            return 0;
        *tail = e;
        tail = &e->next;
        n->ival++;
        if (deepest == 0 || e->depth > deepest->depth)
            deepest = e;
        if (PS_TOK(ps).t == T_COMMA) {
            if (parse_next(ps) != 0)
                return 0;
        } else if (PS_TOK(ps).t != T_RBRACK) {
            return parse_fail(ps, ", or ] in a list");
        }
    }
    if (n->ival == 0)
        return parse_fail(ps, "a list holds one value or more");
    if (parse_next(ps) != 0)
        return 0;
    return parse_over(ps, n, deepest, 0);
}

static lang_node *parse_primary(lang_parser *ps)
{
    lang_pos at = PS_POS(ps);
    lang_tok t = PS_TOK(ps).t;
    lang_node *n;

    switch (t) {
    case T_INT:
        if ((n = parse_node(ps, N_INT, at)) == 0)
            return 0;
        n->ival = PS_TOK(ps).ival;
        return parse_next(ps) == 0 ? n : 0;
    case T_TRUE:
    case T_FALSE:
        if ((n = parse_node(ps, N_BOOL, at)) == 0)
            return 0;
        n->ival = t == T_TRUE;
        return parse_next(ps) == 0 ? n : 0;
    case T_NAME:
        if ((n = parse_node(ps, N_NAME, at)) == 0)
            return 0;
        n->name = PS_TOK(ps).s;
        n->nlen = PS_TOK(ps).len;
        return parse_next(ps) == 0 ? n : 0;
    case T_LPAREN:
        if (parse_next(ps) != 0 || (n = parse_expr(ps)) == 0)
            return 0;
        return parse_expect(ps, T_RPAREN, ")") == 0 ? n : 0;
    case T_FN:
        return parse_fn(ps, 0);
    case T_STRING: {
        uint8_t *b;

        if ((n = parse_node(ps, N_STRING, PS_POS(ps))) == 0)
            return 0;
        if ((b = lang_new(ps->ar, PS_TOK(ps).len)) == 0)
            return parse_fail(ps, "the chunk is past the compile arena");
        n->nlen = lex_string(&PS_TOK(ps), b);
        n->name = (const char *)b;
        if (n->nlen > LANG_MAX_BYTES)
            return parse_fail(ps, "a string longer than 256 bytes");
        return parse_next(ps) == 0 ? n : 0;
    }
    case T_LBRACK:
        return parse_list(ps);
    case T_AT:
    case T_DOLLAR:
        return parse_fail(ps, "a character that is no part of an expression");
    default:
        return parse_fail(ps, "an expression");
    }
}

static lang_node *parse_unary(lang_parser *ps);

static int parse_is_end(lang_tok t)
{
    return t == T_NL || t == T_SEMI || t == T_RBRACE || t == T_EOF;
}

/* What follows a call's `else`: a value, `return [e]`, or a block. */
static lang_node *parse_alt(lang_parser *ps)
{
    lang_pos at = PS_POS(ps);
    lang_tok t = PS_TOK(ps).t;
    lang_node *n;

    if (t == T_LBRACE)
        return parse_block(ps);
    if (t == T_BREAK || t == T_CONTINUE) {
        if ((n = parse_node(ps, t == T_BREAK ? N_BREAK : N_CONTINUE, at)) == 0)
            return 0;
        return parse_next(ps) == 0 ? n : 0;
    }
    if (t != T_RETURN)
        return parse_unary(ps);
    if ((n = parse_node(ps, N_RETURN, at)) == 0 || parse_next(ps) != 0)
        return 0;
    t = PS_TOK(ps).t;
    if (!parse_is_end(t) && t != T_RPAREN && t != T_COMMA && (n->a = parse_expr(ps)) == 0)
        return 0;
    return n;
}

static lang_node *parse_postfix(lang_parser *ps)
{
    lang_node *n = parse_primary(ps);

    while (n != 0) {
        lang_pos at = PS_POS(ps);
    lang_tok t = PS_TOK(ps).t;

        if (t == T_DOT) {
            lang_node *d;

            if (parse_next(ps) != 0)
                return 0;
            if (PS_TOK(ps).t != T_NAME)
                return parse_fail(ps, "a name after .");
            if ((d = parse_node(ps, N_DOT, at)) == 0)
                return 0;
            d->a = n;
            d->name = PS_TOK(ps).s;
            d->nlen = PS_TOK(ps).len;
            if ((n = parse_over(ps, d, n, 0)) == 0)
                return 0;
            if (parse_next(ps) != 0)
                return 0;
        } else if (t == T_LPAREN) {
            lang_node *call, **tail;
            const lang_node *deepest = n;

            if ((call = parse_node(ps, N_CALL, at)) == 0 || parse_next(ps) != 0)
                return 0;
            call->a = n;
            tail = &call->b;
            while (PS_TOK(ps).t != T_RPAREN) {
                lang_node *arg = parse_expr(ps);

                if (arg == 0)
                    return 0;
                *tail = arg;
                tail = &arg->next;
                if (arg->depth > deepest->depth)
                    deepest = arg;
                if (PS_TOK(ps).t == T_COMMA) {
                    if (parse_next(ps) != 0)
                        return 0;
                } else if (PS_TOK(ps).t != T_RPAREN) {
                    return parse_fail(ps, ", or ) in an argument list");
                }
            }
            if (parse_next(ps) != 0 || parse_over(ps, call, deepest, 0) == 0)
                return 0;
            n = call;
        } else if (t == T_LBRACK) {
            lang_node *ix = parse_node(ps, N_INDEX, PS_POS(ps)), *e;

            if (ix == 0 || parse_next(ps) != 0 || (e = parse_expr(ps)) == 0)
                return 0;
            if (parse_expect(ps, T_RBRACK, "] after an index") != 0)
                return 0;
            ix->a = n;
            ix->b = e;
            if (parse_over(ps, ix, e, n) == 0)
                return 0;
            n = ix;
        } else if (t == T_ELSE) {
            if (n->kind != N_CALL)
                return parse_fail(ps, "else follows a call");
            if (parse_next(ps) != 0 || (n->c = parse_alt(ps)) == 0 || parse_over(ps, n, n, n->c->kind == N_BLOCK ? 0 : n->c) == 0)
                return 0;
            break;
        } else {
            break;
        }
    }
    return n;
}

static lang_node *parse_unary(lang_parser *ps)
{
    lang_pos at = PS_POS(ps);
    lang_tok t = PS_TOK(ps).t;
    lang_node *n;

    if (++ps->expr_depth > LANG_MAX_EXPR)
        return parse_fail(ps, "expressions nested too deep");
    if (lang_too_deep(ps->floor))
        return parse_fail(ps, "an expression " LANG_TOO_DEEP);
    if (t == T_MINUS || t == T_BANG || t == T_TILDE) {
        if ((n = parse_node(ps, N_UNARY, at)) == 0 || parse_next(ps) != 0)
            return 0;
        n->op = (uint8_t)t;
        n->a = parse_unary(ps);
        if (n->a == 0 || parse_over(ps, n, n->a, 0) == 0)
            return 0;
    } else {
        n = parse_postfix(ps);
    }
    ps->expr_depth--;
    return n;
}

static lang_node *parse_binary(lang_parser *ps, int minprec)
{
    lang_node *lhs = parse_unary(ps);

    while (lhs != 0) {
        lang_pos at = PS_POS(ps);
    lang_tok t = PS_TOK(ps).t;
        int prec = parse_prec(t), ok = 1;
        lang_node *n;

        if (prec == 0 || prec < minprec)
            break;
        if (++ps->expr_depth > LANG_MAX_EXPR)
            return parse_fail(ps, "expressions nested too deep");
        if ((n = parse_node(ps, N_BINARY, at)) == 0 || parse_next(ps) != 0)
            return 0;
        parse_skip_nl(ps, &ok);
        if (!ok)
            return 0;
        n->op = (uint8_t)t;
        n->a = lhs;
        n->b = parse_binary(ps, prec + 1);
        ps->expr_depth--;
        if (n->b == 0)
            return 0;
        /* a chain, which the compiler walks in a loop: no deeper than the
           operator before, or than this one's second operand */
        if (parse_chains(lhs, prec)) {
            lhs->up = n;
            if (parse_over(ps, n, n->b, 0) == 0)
                return 0;
            if (lhs->depth > n->depth)
                n->depth = lhs->depth;
        } else if (parse_over(ps, n, n->a, n->b) == 0) {
            return 0;
        }
        if (t == T_IN && n->b->kind != N_LIST) {
            lang_fail(ps->e, n->b->line, n->b->col, "in takes a list: x in [a, b]", 0, 0);
            return 0;
        }
        lhs = n;
    }
    return lhs;
}

static lang_node *parse_expr(lang_parser *ps)
{
    return parse_binary(ps, 1);
}

/* After `}` of an if, an `else` may sit past a newline. */
__attribute__((__noinline__)) static int parse_else_follows(lang_parser *ps, int *ok)
{
    const char *p = ps->lx.p, *line_start = ps->lx.line_start;
    uint32_t line = ps->lx.line, depth = ps->lx.depth;
    lang_token tok = ps->lx.tok;

    while (PS_TOK(ps).t == T_NL) {
        if (parse_next(ps) != 0) {
            *ok = 0;
            return 0;
        }
    }
    if (PS_TOK(ps).t == T_ELSE)
        return 1;
    /* below depth the nesting is as it was: only a token past it was read */
    ps->lx.p = p;
    ps->lx.line_start = line_start;
    ps->lx.line = line;
    ps->lx.depth = depth;
    ps->lx.tok = tok;
    return 0;
}

static lang_node *parse_if(lang_parser *ps)
{
    lang_pos at = PS_POS(ps);
    lang_node *n = parse_node(ps, N_IF, at);
    int ok = 1;

    if (n == 0 || parse_next(ps) != 0)
        return 0;
    if ((n->a = parse_expr(ps)) == 0)
        return 0;
    if (PS_TOK(ps).t != T_LBRACE)
        return parse_fail(ps, "{ after an if's condition");
    if ((n->b = parse_block(ps)) == 0)
        return 0;
    if (parse_else_follows(ps, &ok)) {
        if (parse_next(ps) != 0)
            return 0;
        if (PS_TOK(ps).t == T_IF) {
            if (++ps->block_depth > LANG_MAX_BLOCK)
                return parse_fail(ps, "blocks nested too deep");
            if (lang_too_deep(ps->floor))
                return parse_fail(ps, "an else if " LANG_TOO_DEEP);
            n->c = parse_if(ps);
            ps->block_depth--;
        } else if (PS_TOK(ps).t == T_LBRACE)
            n->c = parse_block(ps);
        else
            return parse_fail(ps, "{ or if after else");
        if (n->c == 0)
            return 0;
    }
    return ok ? n : 0;
}

__attribute__((__noinline__)) static lang_node *parse_decl(lang_parser *ps, lang_kind kind)
{
    lang_pos at = PS_POS(ps);
    lang_node *n = parse_node(ps, kind, at);
    int ok = 1;

    if (n == 0 || parse_next(ps) != 0)
        return 0;
    if (PS_TOK(ps).t != T_NAME)
        return parse_fail(ps, kind == N_LET ? "a name after let" : kind == N_CONST ? "a name after const" :
                              kind == N_GLOBAL ? "a name after global" : "a name after percpu");
    n->name = PS_TOK(ps).s;
    n->nlen = PS_TOK(ps).len;
    n->line = PS_TOK(ps).line;
    n->col = PS_TOK(ps).col;
    if (parse_next(ps) != 0)
        return 0;
    if (PS_TOK(ps).t == T_COLON) {
        if (parse_next(ps) != 0 || parse_type(ps, n) != 0)
            return 0;
    }
    if (kind == N_CONST && n->type == MOTH_P_U8_ARRAY)
        return parse_fail(ps, "a constant is one value, not an array");
    if (n->type == MOTH_P_U8_ARRAY && kind != N_LET) {
        if (PS_TOK(ps).t == T_ASSIGN)
            return parse_fail(ps, "an array in the state starts at 0, every element");
        return n;
    }
    if (n->type == MOTH_P_U8_ARRAY && PS_TOK(ps).t != T_ASSIGN)
        return n;
    if (kind == N_PERCPU) {
        if (n->type != MOTH_V_U64 && n->type != MOTH_V_S64)
            return parse_fail(ps, "a percpu value is a u64 or an s64: percpu n: u64");
        if (PS_TOK(ps).t == T_ASSIGN)
            return parse_fail(ps, "a percpu value starts at 0 on every CPU");
    } else if (PS_TOK(ps).t == T_ASSIGN) {
        if (parse_next(ps) != 0)
            return 0;
        parse_skip_nl(ps, &ok);
        if (!ok || (n->a = parse_expr(ps)) == 0)
            return 0;
    } else if (kind == N_LET || kind == N_CONST || n->type == MOTH_V_VOID) {
        return parse_fail(ps, kind == N_LET ? "= after let's name" : kind == N_CONST ? "= after const's name" :
                              ": type or = after global's name");
    }
    return n;
}

/* `max INT`: what makes a loop expressible at all, since it is unrolled. */
static int parse_max(lang_parser *ps, lang_node *n)
{
    if (PS_TOK(ps).t != T_MAX)
        return parse_fail(ps, "max N after a loop, the most times it runs"), -1;
    if (parse_next(ps) != 0)
        return -1;
    return parse_count(ps, n, LANG_MAX_TRIPS, LANG_WHAT_TRIPS, LANG_WHY_TRIPS);
}

/* The body, and the `else` a loop that runs out of its `max` falls into. */
static int parse_loop_tail(lang_parser *ps, lang_node *n)
{
    if (PS_TOK(ps).t != T_LBRACE)
        return parse_fail(ps, "{ after a loop"), -1;
    if ((n->b = parse_block(ps)) == 0)
        return -1;
    if (PS_TOK(ps).t != T_ELSE)
        return 0;
    if (parse_next(ps) != 0)
        return -1;
    if (PS_TOK(ps).t != T_LBRACE)
        return parse_fail(ps, "{ after a loop's else"), -1;
    return (n->c = parse_block(ps)) != 0 ? 0 : -1;
}

/* `for NAME in a .. b max N { … } [else { … }]`, or `for NAME in a { … }`,
   a walk over an array, whose count bounds it: no max, and its a->next 0. */
__attribute__((__noinline__)) static lang_node *parse_for(lang_parser *ps)
{
    lang_node *n = parse_node(ps, N_FOR, PS_POS(ps));

    if (n == 0 || parse_next(ps) != 0)
        return 0;
    if (PS_TOK(ps).t != T_NAME)
        return parse_fail(ps, "a name after for");
    n->name = PS_TOK(ps).s;
    n->nlen = PS_TOK(ps).len;
    if (parse_next(ps) != 0)
        return 0;
    if (PS_TOK(ps).t == T_COMMA)
        return parse_fail(ps, "two names walk a table, which is not built");
    if (PS_TOK(ps).t != T_IN)
        return parse_fail(ps, "in after for's name");
    if (parse_next(ps) != 0 || (n->a = parse_expr(ps)) == 0)
        return 0;
    if (PS_TOK(ps).t != T_DOTDOT) {
        if (PS_TOK(ps).t == T_MAX)
            return parse_fail(ps, "a walk over an array runs once for each element: its count "
                                  "bounds it, with no max");
        if (PS_TOK(ps).t != T_LBRACE)
            return parse_fail(ps, "a range, a .. b max N, or an array to walk and then {");
        return parse_loop_tail(ps, n) != 0 ? 0 : n;
    }
    if (parse_next(ps) != 0 || (n->a->next = parse_expr(ps)) == 0)
        return 0;
    if (parse_max(ps, n) != 0 || parse_loop_tail(ps, n) != 0)
        return 0;
    return n;
}

/* `while e max N { … } [else { … }]`. */
__attribute__((__noinline__)) static lang_node *parse_while(lang_parser *ps)
{
    lang_node *n = parse_node(ps, N_WHILE, PS_POS(ps));

    if (n == 0 || parse_next(ps) != 0 || (n->a = parse_expr(ps)) == 0)
        return 0;
    if (parse_max(ps, n) != 0 || parse_loop_tail(ps, n) != 0)
        return 0;
    return n;
}

static lang_node *parse_stmt(lang_parser *ps)
{
    lang_pos at = PS_POS(ps);
    lang_tok t = PS_TOK(ps).t;
    lang_node *n, *e;
    int ok = 1;

    switch (t) {
    case T_LET:
        return parse_decl(ps, N_LET);
    case T_GLOBAL:
        if (ps->block_depth > 0)
            return parse_fail(ps, "a global is declared at top level");
        return parse_decl(ps, N_GLOBAL);
    case T_CONST:
        if (ps->block_depth > 0)
            return parse_fail(ps, "a constant is declared at top level");
        return parse_decl(ps, N_CONST);
    case T_PERCPU:
        if (ps->block_depth > 0)
            return parse_fail(ps, "a percpu value is declared at top level");
        return parse_decl(ps, N_PERCPU);
    case T_IF:
        return parse_if(ps);
    case T_RETURN:
        if ((n = parse_node(ps, N_RETURN, at)) == 0 || parse_next(ps) != 0)
            return 0;
        if (!parse_is_end(PS_TOK(ps).t) && (n->a = parse_expr(ps)) == 0)
            return 0;
        return n;
    case T_FN: {
        lang_node *fn = parse_fn(ps, 1);

        if (fn == 0)
            return 0;
        if (fn->name != 0) {
            if (ps->block_depth > 0)
                return parse_fail(ps, "a function with a name is declared at top level");
            return fn;
        }
        if ((n = parse_node(ps, N_EXPR, at)) == 0)      /* a literal: not a statement */
            return 0;
        n->a = fn;
        return n;
    }
    case T_FOR:
        return parse_for(ps);
    case T_WHILE:
        return parse_while(ps);
    case T_BREAK: case T_CONTINUE:
        if ((n = parse_node(ps, t == T_BREAK ? N_BREAK : N_CONTINUE, at)) == 0)
            return 0;
        return parse_next(ps) == 0 ? n : 0;
    case T_DROP:
        return parse_fail(ps, "drop is not built");
    default:
        break;
    }
    if ((e = parse_expr(ps)) == 0)
        return 0;
    switch (PS_TOK(ps).t) {
    case T_ASSIGN: case T_ADDEQ: case T_SUBEQ: case T_OREQ: case T_ANDEQ: case T_XOREQ:
        if ((n = parse_node(ps, N_ASSIGN, PS_POS(ps))) == 0)
            return 0;
        n->op = (uint8_t)PS_TOK(ps).t;
        n->a = e;
        if (parse_next(ps) != 0)
            return 0;
        parse_skip_nl(ps, &ok);
        if (!ok || (n->b = parse_expr(ps)) == 0)
            return 0;
        return n;
    default:
        if ((n = parse_node(ps, N_EXPR, at)) == 0)
            return 0;
        n->a = e;
        return n;
    }
}

/* Statements until `}` or the end; the caller consumes neither. */
static lang_node *parse_body(lang_parser *ps, lang_node *block)
{
    lang_node **tail = &block->a;

    for (;;) {
        lang_node *s;

        while (PS_TOK(ps).t == T_NL || PS_TOK(ps).t == T_SEMI)
            if (parse_next(ps) != 0)
                return 0;
        if (PS_TOK(ps).t == T_RBRACE || PS_TOK(ps).t == T_EOF)
            return block;
        if ((s = parse_stmt(ps)) == 0)
            return 0;
        *tail = s;
        tail = &s->next;
        if (!parse_is_end(PS_TOK(ps).t))
            return parse_fail(ps, "the end of a statement: a newline, ; or }");
    }
}

static lang_node *parse_block(lang_parser *ps)
{
    lang_pos at = PS_POS(ps);
    lang_node *b;

    if (++ps->block_depth > LANG_MAX_BLOCK)
        return parse_fail(ps, "blocks nested too deep");
    if (lang_too_deep(ps->floor))
        return parse_fail(ps, "a block " LANG_TOO_DEEP);
    if ((b = parse_node(ps, N_BLOCK, at)) == 0 || parse_next(ps) != 0)
        return 0;
    if (parse_body(ps, b) == 0)
        return 0;
    if (PS_TOK(ps).t != T_RBRACE)
        return parse_fail(ps, "} to close a block");
    if (parse_next(ps) != 0)
        return 0;
    ps->block_depth--;
    return b;
}

lang_node *parse_chunk(lang_parser *ps)
{
    lang_pos at;
    lang_node *b;

    if (parse_next(ps) != 0)
        return 0;
    at = PS_POS(ps);
    if ((b = parse_node(ps, N_BLOCK, at)) == 0 || parse_body(ps, b) == 0)
        return 0;
    if (PS_TOK(ps).t != T_EOF)
        return parse_fail(ps, "a } with no block open");
    return b;
}
