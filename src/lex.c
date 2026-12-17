/* SPDX-License-Identifier: GPL-2.0-only */
/* Text into tokens. A newline is a token only where it can end a statement:
   at top level and inside braces, not inside parentheses or brackets. */
#include "lang.h"

int lang_fail(moth_lang_error *e, uint32_t line, uint32_t col, const char *what,
              const char *name, uint32_t namelen)
{
    if (e != 0 && e->what == 0) {
        e->line = line;
        e->col = col;
        e->what = what;
        e->name = name;
        e->namelen = name != 0 ? namelen : 0;
    }
    return -1;
}

int lang_eq(const char *a, uint32_t alen, const char *z)
{
    uint32_t i;

    for (i = 0; i < alen; i++)
        if (z[i] == 0 || z[i] != a[i])
            return 0;
    return z[alen] == 0;
}

int lang_same(const char *a, const char *b, uint32_t n)
{
    uint32_t i;

    for (i = 0; i < n; i++)
        if (a[i] != b[i])
            return 0;
    return 1;
}

static const struct { const char *s; lang_tok t; } lex_keywords[] = {
    { "fn", T_FN }, { "let", T_LET }, { "global", T_GLOBAL }, { "percpu", T_PERCPU }, { "if", T_IF },
    { "else", T_ELSE }, { "return", T_RETURN }, { "true", T_TRUE }, { "false", T_FALSE },
    { "for", T_FOR }, { "in", T_IN }, { "while", T_WHILE }, { "max", T_MAX },
    { "break", T_BREAK }, { "continue", T_CONTINUE }, { "drop", T_DROP }, { "when", T_WHEN },
};

void lex_init(lang_lexer *lx, const char *src, size_t len, moth_lang_error *e)
{
    lx->src = src;
    lx->end = src + len;
    lx->p = src;
    lx->line = 1;
    lx->line_start = src;
    lx->depth = 0;
    lx->e = e;
    lx->tok.t = T_BAD;
}

static int lex_significant(const lang_lexer *lx)
{
    return lx->depth == 0 || lx->nest[lx->depth - 1];
}

static int lex_fail(lang_lexer *lx, const char *at, const char *what)
{
    return lang_fail(lx->e, lx->line, (uint32_t)(at - lx->line_start) + 1, what, 0, 0);
}

static int lex_open(lang_lexer *lx, const char *at, int significant)
{
    if (lx->depth == LANG_MAX_NEST)
        return lex_fail(lx, at, "brackets nested too deep");
    lx->nest[lx->depth++] = (uint8_t)significant;
    return 0;
}

static int lex_close(lang_lexer *lx, const char *at)
{
    if (lx->depth == 0)
        return lex_fail(lx, at, "a closing bracket with none open");
    lx->depth--;
    return 0;
}

static int lex_isname(char c, int first)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' ||
           (!first && c >= '0' && c <= '9');
}

static int lex_digit(char c, int base)
{
    int d;

    if (c >= '0' && c <= '9')
        d = c - '0';
    else if (c >= 'a' && c <= 'f')
        d = c - 'a' + 10;
    else if (c >= 'A' && c <= 'F')
        d = c - 'A' + 10;
    else
        return -1;
    return d < base ? d : -1;
}

/* An escape after a backslash, or the character itself. */
static int lex_char(lang_lexer *lx, uint64_t *v)
{
    const char *at = lx->p;
    char c;

    if (lx->p >= lx->end)
        return lex_fail(lx, at, "the text ends inside a character");
    c = *lx->p++;
    if (c != '\\') {
        *v = (uint8_t)c;
        return 0;
    }
    if (lx->p >= lx->end)
        return lex_fail(lx, at, "the text ends inside an escape");
    c = *lx->p++;
    switch (c) {
    case 'n': *v = '\n'; return 0;
    case 't': *v = '\t'; return 0;
    case '0': *v = 0; return 0;
    case '\\': case '\'': case '"': *v = (uint8_t)c; return 0;
    case 'x': {
        int h, l;

        if (lx->end - lx->p < 2 || (h = lex_digit(lx->p[0], 16)) < 0 ||
            (l = lex_digit(lx->p[1], 16)) < 0)
            return lex_fail(lx, at, "\\x takes two hex digits");
        lx->p += 2;
        *v = (uint64_t)(h * 16 + l);
        return 0;
    }
    default:
        return lex_fail(lx, at, "no such escape");
    }
}

static int lex_number(lang_lexer *lx)
{
    const char *at = lx->p;
    uint64_t v = 0;
    int base = 10, d;

    if (lx->end - lx->p > 1 && lx->p[0] == '0' && (lx->p[1] == 'x' || lx->p[1] == 'X')) {
        base = 16;
        lx->p += 2;
        if (lx->p >= lx->end || lex_digit(*lx->p, 16) < 0)
            return lex_fail(lx, at, "0x takes hex digits");
    }
    while (lx->p < lx->end && (d = lex_digit(*lx->p, base)) >= 0) {
        if (v > (~(uint64_t)0 - (uint64_t)d) / (uint64_t)base)
            return lex_fail(lx, at, "an integer past 64 bits");
        v = v * (uint64_t)base + (uint64_t)d;
        lx->p++;
    }
    if (lx->p < lx->end && lex_isname(*lx->p, 0))
        return lex_fail(lx, at, "a number runs into a name");
    lx->tok.t = T_INT;
    lx->tok.ival = v;
    return 0;
}

/* Two-character operators first, then one. */
static const struct { char a, b; lang_tok t; } lex_ops[] = {
    { '-', '>', T_ARROW }, { '+', '=', T_ADDEQ },
    { '-', '=', T_SUBEQ }, { '|', '=', T_OREQ }, { '&', '=', T_ANDEQ }, { '^', '=', T_XOREQ },
    { '=', '=', T_EQ }, { '!', '=', T_NE }, { '<', '=', T_LE }, { '>', '=', T_GE },
    { '<', '<', T_SHL }, { '>', '>', T_SHR }, { '&', '&', T_ANDAND }, { '|', '|', T_OROR },
    { '.', '.', T_DOTDOT },
    { ',', 0, T_COMMA }, { '.', 0, T_DOT }, { ':', 0, T_COLON }, { ';', 0, T_SEMI },
    { '@', 0, T_AT }, { '$', 0, T_DOLLAR }, { '=', 0, T_ASSIGN }, { '<', 0, T_LT },
    { '>', 0, T_GT }, { '+', 0, T_PLUS }, { '-', 0, T_MINUS }, { '*', 0, T_STAR },
    { '/', 0, T_SLASH }, { '%', 0, T_PERCENT }, { '&', 0, T_AMP }, { '|', 0, T_PIPE },
    { '^', 0, T_CARET }, { '!', 0, T_BANG }, { '~', 0, T_TILDE },
};

int lex_next(lang_lexer *lx)
{
    const char *at;
    uint32_t i;
    char c;

    for (;;) {
        if (lx->p >= lx->end) {
            lx->tok.t = T_EOF;
            lx->tok.line = lx->line;
            lx->tok.col = (uint32_t)(lx->p - lx->line_start) + 1;
            return 0;
        }
        c = *lx->p;
        if (c == ' ' || c == '\t' || c == '\r') {
            lx->p++;
        } else if (c == '\n') {
            int nl = lex_significant(lx);

            lx->tok.line = lx->line;
            lx->tok.col = (uint32_t)(lx->p - lx->line_start) + 1;
            lx->p++;
            lx->line++;
            lx->line_start = lx->p;
            if (nl) {
                lx->tok.t = T_NL;
                lx->tok.s = lx->p - 1;
                lx->tok.len = 1;
                return 0;
            }
        } else if (c == '/' && lx->end - lx->p > 1 && lx->p[1] == '/') {
            while (lx->p < lx->end && *lx->p != '\n')
                lx->p++;
        } else if (c == '/' && lx->end - lx->p > 1 && lx->p[1] == '*') {
            at = lx->p;
            lx->p += 2;
            for (;;) {
                if (lx->end - lx->p < 2) {
                    lx->p = at;
                    return lex_fail(lx, at, "a comment that does not end");
                }
                if (lx->p[0] == '*' && lx->p[1] == '/')
                    break;
                if (*lx->p == '\n') {
                    lx->line++;
                    lx->line_start = lx->p + 1;
                }
                lx->p++;
            }
            lx->p += 2;
        } else {
            break;
        }
    }

    at = lx->p;
    lx->tok.line = lx->line;
    lx->tok.col = (uint32_t)(at - lx->line_start) + 1;
    lx->tok.s = at;
    c = *at;

    if (c >= '0' && c <= '9') {
        if (lex_number(lx) != 0)
            return -1;
    } else if (lex_isname(c, 1)) {
        while (lx->p < lx->end && lex_isname(*lx->p, 0))
            lx->p++;
        lx->tok.t = T_NAME;
        for (i = 0; i < sizeof(lex_keywords) / sizeof(lex_keywords[0]); i++)
            if (lang_eq(at, (uint32_t)(lx->p - at), lex_keywords[i].s))
                lx->tok.t = lex_keywords[i].t;
    } else if (c == '\'') {
        lx->p++;
        if (lex_char(lx, &lx->tok.ival) != 0)
            return -1;
        if (lx->p >= lx->end || *lx->p != '\'')
            return lex_fail(lx, at, "a character literal is one character");
        lx->p++;
        lx->tok.t = T_INT;
    } else if (c == '"') {
        uint64_t v;

        lx->p++;
        while (lx->p < lx->end && *lx->p != '"') {
            if (*lx->p == '\n')
                return lex_fail(lx, at, "a string does not cross a line");
            if (lex_char(lx, &v) != 0)
                return -1;
        }
        if (lx->p >= lx->end)
            return lex_fail(lx, at, "a string that does not end");
        lx->p++;
        lx->tok.t = T_STRING;
    } else if (c == '(' || c == '[' || c == '{') {
        if (lex_open(lx, at, c == '{') != 0)
            return -1;
        lx->p++;
        lx->tok.t = c == '(' ? T_LPAREN : c == '[' ? T_LBRACK : T_LBRACE;
    } else if (c == ')' || c == ']' || c == '}') {
        if (lex_close(lx, at) != 0)
            return -1;
        lx->p++;
        lx->tok.t = c == ')' ? T_RPAREN : c == ']' ? T_RBRACK : T_RBRACE;
    } else {
        for (i = 0; i < sizeof(lex_ops) / sizeof(lex_ops[0]); i++) {
            if (c != lex_ops[i].a)
                continue;
            if (lex_ops[i].b == 0) {
                lx->p++;
                break;
            }
            if (lx->end - lx->p > 1 && lx->p[1] == lex_ops[i].b) {
                lx->p += 2;
                break;
            }
        }
        if (i == sizeof(lex_ops) / sizeof(lex_ops[0]))
            return lex_fail(lx, at, "a character that is no token");
        lx->tok.t = lex_ops[i].t;
    }
    lx->tok.len = (uint32_t)(lx->p - at);
    return 0;
}

uint32_t lex_string(const lang_token *t, uint8_t *out)
{
    lang_lexer lx;
    uint64_t v;
    uint32_t n = 0;

    __builtin_memset(&lx, 0, sizeof(lx));
    lx.p = t->s + 1;
    lx.end = t->s + t->len - 1;
    while (lx.p < lx.end && lex_char(&lx, &v) == 0)
        out[n++] = (uint8_t)v;
    return n;
}
