/* Lexer and parser for PLOB3D files (spec/syntax.md). */
#include "internal.h"

#include <stdarg.h>
#include <stdio.h>


typedef struct tok {
    int t;
    int line, col;
    const char *s; /* points into the source */
    int len;
} tok;

static const char *const supported_versions[] = {"0.1", NULL};
static const char *const supported_mat_versions[] = {"0.1", NULL};

const char *const *plob_supported_versions(void) { return supported_versions; }

/* ------------------------------------------------------------------ diagnostics */

void prog_diag(program *p, int severity, const char *code, int line, int col, const char *fmt, ...) {
    va_list ap;
    char buf[1024];
    plob_diag *d;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    PL_ARENA_RESERVE(&p->arena, plob_diag, p->diags, p->capdiags, p->ndiags + 1);
    d = &p->diags[p->ndiags++];
    memset(d, 0, sizeof *d);
    d->severity = (plob_severity)severity;
    d->code = pl_strndup(&p->arena, code, strlen(code));
    d->message = pl_strndup(&p->arena, buf, strlen(buf));
    d->line = line;
    d->col = col;
    d->file = p->filename;
    if (severity == PLOB_ERROR) p->ok = 0;
}

/* ------------------------------------------------------------------ lexer */

typedef struct lexer {
    program *p;
    const char *s;
    size_t n, i;
    int line, col;
    int depth;
    tok *toks;
    int ntoks, cap;
    int error;
} lexer;

static void lx_push(lexer *L, int t, int line, int col, const char *s, int len) {
    tok *k;
    PL_RESERVE(tok, L->toks, L->cap, L->ntoks + 1);
    k = &L->toks[L->ntoks++];
    k->t = t;
    k->line = line;
    k->col = col;
    k->s = s;
    k->len = len;
}

static void lx_adv(lexer *L, size_t k) {
    while (k-- > 0 && L->i < L->n) {
        if (L->s[L->i] == '\n') {
            L->line++;
            L->col = 1;
        } else {
            L->col++;
        }
        L->i++;
    }
}

static int is_alpha(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
static int is_digit(int c) { return c >= '0' && c <= '9'; }

/* Tokens after which a newline does not end the statement. */
static int continues(const tok *t) {
    switch (t->t) {
    case TK_COMMA: case TK_LP: case TK_LB: case TK_LC: case TK_ARROW: case TK_ASSIGN: case TK_COLON:
    case TK_PLUS: case TK_MINUS: case TK_STAR: case TK_SLASH: case TK_PCT: case TK_LT: case TK_GT:
    case TK_LE: case TK_GE: case TK_EQ: case TK_NE: case TK_DOT: case TK_AND: case TK_OR: case TK_NOT:
        return 1;
    default:
        return 0;
    }
}

static void lex(lexer *L) {
    while (L->i < L->n) {
        char c = L->s[L->i];
        int line = L->line, col = L->col;
        const char *start = L->s + L->i;
        if (c == '\n') {
            const tok *prev = L->ntoks ? &L->toks[L->ntoks - 1] : NULL;
            if (L->depth == 0 && prev && prev->t != TK_NL && !continues(prev)) lx_push(L, TK_NL, line, col, start, 0);
            lx_adv(L, 1);
            continue;
        }
        if (c == ' ' || c == '\t' || c == '\r') {
            lx_adv(L, 1);
            continue;
        }
        if (c == '#') {
            while (L->i < L->n && L->s[L->i] != '\n') lx_adv(L, 1);
            continue;
        }
        if (is_digit(c)) {
            size_t j = L->i;
            while (j < L->n && is_digit(L->s[j])) j++;
            if (j + 1 < L->n && L->s[j] == '.' && is_digit(L->s[j + 1])) {
                j++;
                while (j < L->n && is_digit(L->s[j])) j++;
            } else if (j < L->n && L->s[j] == '.' && !(j + 1 < L->n && is_alpha(L->s[j + 1]))) {
                prog_diag(L->p, PLOB_ERROR, "syntax", line, col, "a number can't end with '.': write %.*s.0 or %.*s",
                          (int)(j - L->i), start, (int)(j - L->i), start);
                L->error = 1;
            }
            if (j < L->n && (L->s[j] == 'e' || L->s[j] == 'E')) {
                size_t k = j + 1;
                if (k < L->n && (L->s[k] == '+' || L->s[k] == '-')) k++;
                if (k < L->n && is_digit(L->s[k])) {
                    while (k < L->n && is_digit(L->s[k])) k++;
                    j = k;
                }
            }
            if (j < L->n && (is_alpha(L->s[j]))) {
                prog_diag(L->p, PLOB_ERROR, "syntax", line, col, "unexpected letter after the number '%.*s'",
                          (int)(j - L->i), start);
                L->error = 1;
            }
            lx_push(L, TK_NUM, line, col, start, (int)(j - L->i));
            lx_adv(L, j - L->i);
            continue;
        }
        if (is_alpha(c)) {
            size_t j = L->i;
            int t = TK_ID, len;
            while (j < L->n && (is_alpha(L->s[j]) || is_digit(L->s[j]))) j++;
            len = (int)(j - L->i);
            {
                /* `and: true` is an option name, not the operator */
                size_t k2 = j;
                while (k2 < L->n && (L->s[k2] == ' ' || L->s[k2] == '\t')) k2++;
                if (k2 < L->n && L->s[k2] == ':') {
                } else if (len == 3 && !memcmp(start, "and", 3)) t = TK_AND;
                else if (len == 2 && !memcmp(start, "or", 2)) t = TK_OR;
                else if (len == 3 && !memcmp(start, "not", 3)) t = TK_NOT;
            }
            lx_push(L, t, line, col, start, len);
            lx_adv(L, j - L->i);
            continue;
        }
        if (c == '\'' || c == '"') {
            size_t j = L->i + 1;
            while (j < L->n && L->s[j] != c && L->s[j] != '\n') j++;
            if (j >= L->n || L->s[j] != c) {
                prog_diag(L->p, PLOB_ERROR, "syntax", line, col, "unterminated string (strings end on the same line)");
                L->error = 1;
                lx_push(L, TK_STR, line, col, start + 1, (int)(j - L->i - 1));
                lx_adv(L, j - L->i);
                continue;
            }
            lx_push(L, TK_STR, line, col, start + 1, (int)(j - L->i - 1));
            lx_adv(L, j - L->i + 1);
            continue;
        }
        {
            char d = L->i + 1 < L->n ? L->s[L->i + 1] : 0;
            int t = -1, len = 1;
            switch (c) {
            case '(': t = TK_LP; L->depth++; break;
            case ')': t = TK_RP; if (L->depth > 0) L->depth--; break;
            case '[': t = TK_LB; L->depth++; break;
            case ']': t = TK_RB; if (L->depth > 0) L->depth--; break;
            case '{': t = TK_LC; L->depth++; break;
            case '}': t = TK_RC; if (L->depth > 0) L->depth--; break;
            case ',': t = TK_COMMA; break;
            case ':': t = TK_COLON; break;
            case '.': t = TK_DOT; break;
            case '+': t = TK_PLUS; break;
            case '-': t = TK_MINUS; break;
            case '*': t = TK_STAR; break;
            case '/': t = TK_SLASH; break;
            case '%': t = TK_PCT; break;
            case '<': if (d == '=') { t = TK_LE; len = 2; } else t = TK_LT; break;
            case '>': if (d == '=') { t = TK_GE; len = 2; } else t = TK_GT; break;
            case '=':
                if (d == '=') { t = TK_EQ; len = 2; }
                else if (d == '>') { t = TK_ARROW; len = 2; }
                else t = TK_ASSIGN;
                break;
            case '!': if (d == '=') { t = TK_NE; len = 2; } break;
            default: break;
            }
            if (t < 0) {
                prog_diag(L->p, PLOB_ERROR, "syntax", line, col, "unexpected character '%c'%s", c,
                          c == '!' ? " (use `not`)" : c == '&' || c == '|' ? " (use `and` / `or`)" : "");
                L->error = 1;
                lx_adv(L, 1);
                continue;
            }
            lx_push(L, t, line, col, start, len);
            lx_adv(L, (size_t)len);
        }
    }
    if (L->ntoks && L->toks[L->ntoks - 1].t != TK_NL) lx_push(L, TK_NL, L->line, L->col, L->s + L->n, 0);
    lx_push(L, TK_EOF, L->line, L->col, L->s + L->n, 0);
}

/* ------------------------------------------------------------------ parser */

typedef struct parser {
    program *p;
    tok *t;
    volatile int i; /* read after a longjmp from a syntax error (C11 7.13.2.1) */
    int n;
    jmp_buf jb;
} parser;

static const tok *peek(parser *P) { return &P->t[P->i]; }
static const tok *peekn(parser *P, int k) { return &P->t[P->i + k < P->n ? P->i + k : P->n - 1]; }
static const tok *next(parser *P) {
    const tok *t = &P->t[P->i];
    if (P->i < P->n - 1) P->i++;
    return t;
}

static void perr(parser *P, const tok *t, const char *fmt, ...) PL_NORETURN PL_PRINTF(3, 4);
static void perr(parser *P, const tok *t, const char *fmt, ...) {
    va_list ap;
    char buf[800];
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    prog_diag(P->p, PLOB_ERROR, "syntax", t->line, t->col, "%s", buf);
    longjmp(P->jb, 1);
}

static const char *tok_desc(const tok *t, char *buf, size_t n) {
    switch (t->t) {
    case TK_EOF: return "end of file";
    case TK_NL: return "end of line";
    case TK_STR: snprintf(buf, n, "string '%.*s'", t->len, t->s); return buf;
    default: snprintf(buf, n, "'%.*s'", t->len, t->s); return buf;
    }
}

static void expect(parser *P, int t, const char *what) {
    const tok *k = peek(P);
    char b[64];
    if (k->t != t) perr(P, k, "expected %s, found %s", what, tok_desc(k, b, sizeof b));
    next(P);
}

static expr *mk(parser *P, ekind k, const tok *at) {
    expr *e = PL_NEW(&P->p->arena, expr, 1);
    e->k = k;
    e->line = at->line;
    e->col = at->col;
    return e;
}

static const char *tok_str(parser *P, const tok *t) { return pl_strndup(&P->p->arena, t->s, (size_t)t->len); }

static expr *parse_expr(parser *P);

/* Collect a comma-separated list until `close`, allowing a trailing comma. */
static expr **parse_items(parser *P, int close, int *count) {
    expr *tmp[256];
    int n = 0;
    expr **out;
    while (peek(P)->t != close) {
        if (n == 256) perr(P, peek(P), "too many items (256 at most)");
        tmp[n++] = parse_expr(P);
        if (peek(P)->t == TK_COMMA) next(P);
        else break;
    }
    {
        char b[64];
        if (peek(P)->t != close)
            perr(P, peek(P), "expected ',' or '%s', found %s", close == TK_RP ? ")" : close == TK_RB ? "]" : "}",
                 tok_desc(peek(P), b, sizeof b));
    }
    next(P);
    out = PL_NEW(&P->p->arena, expr *, n + 1);
    memcpy(out, tmp, sizeof(expr *) * (size_t)n);
    *count = n;
    return out;
}

static expr *parse_primary(parser *P) {
    const tok *t = peek(P);
    char b[64];
    switch (t->t) {
    case TK_NUM: {
        expr *e = mk(P, E_NUM, t);
        int r = dm_parse_decimal(t->s, (size_t)t->len, &e->num);
        if (r == DM_TOO_MANY_DIGITS)
            perr(P, t, "the number %.*s has more than 15 significant digits", t->len, t->s);
        if (r == DM_OUT_OF_RANGE)
            perr(P, t, "the number %.*s is out of range (its decimal exponent must be within -22..22)", t->len, t->s);
        if (r != DM_OK) perr(P, t, "malformed number '%.*s'", t->len, t->s);
        next(P);
        return e;
    }
    case TK_STR: {
        expr *e = mk(P, E_STR, t);
        e->str = tok_str(P, t);
        next(P);
        return e;
    }
    case TK_ID: {
        expr *e;
        if (t->len == 4 && !memcmp(t->s, "true", 4)) {
            e = mk(P, E_BOOL, t);
            e->num = 1;
        } else if (t->len == 5 && !memcmp(t->s, "false", 5)) {
            e = mk(P, E_BOOL, t);
            e->num = 0;
        } else {
            e = mk(P, E_NAME, t);
            e->str = tok_str(P, t);
        }
        next(P);
        return e;
    }
    case TK_LP: {
        expr *e;
        next(P);
        e = parse_expr(P);
        expect(P, TK_RP, "')'");
        return e;
    }
    case TK_LB: {
        expr *e = mk(P, E_LIST, t);
        next(P);
        e->items = parse_items(P, TK_RB, &e->n);
        return e;
    }
    case TK_LC: {
        expr *e = mk(P, E_REC, t);
        expr *vals[64];
        const char *keys[64];
        int n = 0, i;
        next(P);
        while (peek(P)->t != TK_RC) {
            const tok *k = peek(P);
            if (k->t != TK_ID) perr(P, k, "expected a field name in the record, found %s", tok_desc(k, b, sizeof b));
            if (n == 64) perr(P, k, "too many fields (64 at most)");
            next(P);
            keys[n] = tok_str(P, k);
            for (i = 0; i < n; i++)
                if (!strcmp(keys[i], keys[n])) perr(P, k, "field '%s' given twice", keys[n]);
            expect(P, TK_COLON, "':' after the field name");
            vals[n++] = parse_expr(P);
            if (peek(P)->t == TK_COMMA) next(P);
            else break;
        }
        expect(P, TK_RC, "',' or '}'");
        e->n = n;
        e->items = PL_NEW(&P->p->arena, expr *, n + 1);
        e->keys = PL_NEW(&P->p->arena, const char *, n + 1);
        memcpy(e->items, vals, sizeof(expr *) * (size_t)n);
        memcpy((void *)e->keys, keys, sizeof(char *) * (size_t)n);
        return e;
    }
    case TK_DOT:
        if (peekn(P, 1)->t == TK_NUM) perr(P, t, "a number can't start with '.': write 0%.*s", peekn(P, 1)->len + 1, t->s);
        break;
    default:
        break;
    }
    perr(P, t, "expected a value, found %s", tok_desc(t, b, sizeof b));
}

static expr *parse_postfix(parser *P) {
    expr *e = parse_primary(P);
    for (;;) {
        const tok *t = peek(P);
        if (t->t == TK_LP) {
            expr *c = mk(P, E_CALL, t), *tmp[64];
            const char *keys[64];
            int n = 0, named = 0, i;
            char b[64];
            next(P);
            c->a = e;
            while (peek(P)->t != TK_RP) { /* positional arguments, then `name: value` */
                const tok *at = peek(P);
                if (n == 64) perr(P, at, "too many arguments (64 at most)");
                keys[n] = NULL;
                if (at->t == TK_ID && peekn(P, 1)->t == TK_COLON) {
                    keys[n] = tok_str(P, at);
                    for (i = 0; i < n; i++)
                        if (keys[i] && !strcmp(keys[i], keys[n])) perr(P, at, "'%s' given twice", keys[n]);
                    next(P);
                    next(P);
                    named = 1;
                } else if (named) perr(P, at, "positional arguments come before named ones");
                tmp[n++] = parse_expr(P);
                if (peek(P)->t == TK_COMMA) next(P);
                else break;
            }
            if (peek(P)->t != TK_RP) perr(P, peek(P), "expected ',' or ')', found %s", tok_desc(peek(P), b, sizeof b));
            next(P);
            c->n = n;
            c->items = PL_NEW(&P->p->arena, expr *, n + 1);
            memcpy(c->items, tmp, sizeof(expr *) * (size_t)n);
            if (named) {
                c->keys = PL_NEW(&P->p->arena, const char *, n + 1);
                memcpy((void *)c->keys, keys, sizeof(char *) * (size_t)n);
            }
            e = c;
        } else if (t->t == TK_LB) {
            expr *c = mk(P, E_INDEX, t);
            next(P);
            c->a = e;
            c->b = parse_expr(P);
            expect(P, TK_RB, "']'");
            e = c;
        } else if (t->t == TK_DOT) {
            expr *c = mk(P, E_MEMBER, t);
            const tok *name;
            next(P);
            name = peek(P);
            if (name->t != TK_ID) perr(P, name, "expected a name after '.'");
            next(P);
            c->a = e;
            c->str = tok_str(P, name);
            e = c;
        } else {
            return e;
        }
    }
}

static expr *parse_unary(parser *P) {
    const tok *t = peek(P);
    if (t->t == TK_MINUS || t->t == TK_PLUS) {
        expr *e = mk(P, E_UNARY, t);
        next(P);
        e->op = t->t;
        e->a = parse_unary(P);
        return e;
    }
    return parse_postfix(P);
}

static expr *parse_mul(parser *P) {
    expr *e = parse_unary(P);
    while (peek(P)->t == TK_STAR || peek(P)->t == TK_SLASH || peek(P)->t == TK_PCT) {
        const tok *t = next(P);
        expr *b = mk(P, E_BINARY, t);
        b->op = t->t;
        b->a = e;
        b->b = parse_unary(P);
        e = b;
    }
    return e;
}

static expr *parse_add(parser *P) {
    expr *e = parse_mul(P);
    while (peek(P)->t == TK_PLUS || peek(P)->t == TK_MINUS) {
        const tok *t = next(P);
        expr *b = mk(P, E_BINARY, t);
        b->op = t->t;
        b->a = e;
        b->b = parse_mul(P);
        e = b;
    }
    return e;
}

static int is_cmp(int t) { return t == TK_LT || t == TK_GT || t == TK_LE || t == TK_GE || t == TK_EQ || t == TK_NE; }

static expr *parse_cmp(parser *P) {
    expr *e = parse_add(P);
    if (is_cmp(peek(P)->t)) {
        const tok *t = next(P);
        expr *b = mk(P, E_BINARY, t);
        b->op = t->t;
        b->a = e;
        b->b = parse_add(P);
        e = b;
        if (is_cmp(peek(P)->t))
            perr(P, peek(P), "comparisons don't chain: write `a < b and b < c`");
    }
    if (peek(P)->t == TK_ASSIGN) perr(P, peek(P), "'=' is not a comparison: use '=='");
    return e;
}

static expr *parse_not(parser *P) {
    const tok *t = peek(P);
    if (t->t == TK_NOT) {
        expr *e = mk(P, E_UNARY, t);
        next(P);
        e->op = TK_NOT;
        e->a = parse_not(P);
        return e;
    }
    return parse_cmp(P);
}

static expr *parse_and(parser *P) {
    expr *e = parse_not(P);
    while (peek(P)->t == TK_AND) {
        const tok *t = next(P);
        expr *b = mk(P, E_BINARY, t);
        b->op = TK_AND;
        b->a = e;
        b->b = parse_not(P);
        e = b;
    }
    return e;
}

static expr *parse_or(parser *P) {
    expr *e = parse_and(P);
    while (peek(P)->t == TK_OR) {
        const tok *t = next(P);
        expr *b = mk(P, E_BINARY, t);
        b->op = TK_OR;
        b->a = e;
        b->b = parse_and(P);
        e = b;
    }
    return e;
}

/* Lambda: `x => body` or `(a, b) => body` or `() => body`. */
static int lambda_ahead(parser *P) {
    int k;
    if (peek(P)->t == TK_ID && peekn(P, 1)->t == TK_ARROW) return 1;
    if (peek(P)->t != TK_LP) return 0;
    k = 1;
    if (peekn(P, k)->t == TK_RP) return peekn(P, k + 1)->t == TK_ARROW;
    for (;;) {
        if (peekn(P, k)->t != TK_ID) return 0;
        k++;
        if (peekn(P, k)->t == TK_COMMA) {
            k++;
            continue;
        }
        if (peekn(P, k)->t == TK_RP) return peekn(P, k + 1)->t == TK_ARROW;
        return 0;
    }
}

static expr *parse_expr(parser *P) {
    if (lambda_ahead(P)) {
        const tok *t = peek(P);
        expr *e = mk(P, E_LAMBDA, t);
        const char *names[16];
        int n = 0, i;
        if (t->t == TK_ID) {
            names[n++] = tok_str(P, next(P));
        } else {
            next(P);
            while (peek(P)->t == TK_ID) {
                if (n == 16) perr(P, peek(P), "too many parameters");
                names[n++] = tok_str(P, next(P));
                for (i = 0; i < n - 1; i++)
                    if (!strcmp(names[i], names[n - 1])) perr(P, t, "parameter '%s' named twice", names[n - 1]);
                if (peek(P)->t == TK_COMMA) next(P);
            }
            expect(P, TK_RP, "')'");
        }
        expect(P, TK_ARROW, "'=>'");
        e->n = n;
        e->keys = PL_NEW(&P->p->arena, const char *, n + 1);
        memcpy((void *)e->keys, names, sizeof(char *) * (size_t)n);
        e->a = parse_expr(P);
        return e;
    }
    return parse_or(P);
}

/* ------------------------------------------------------------------ statements */

static const struct {
    const char *word, *why;
} not_here[] = {
    {"for", "there are no loops: model one part, then copy it (duplicate, mirror, array)"},
    {"while", "there are no loops: model one part, then copy it (duplicate, mirror, array)"},
    {"repeat", "there are no loops: model one part, then copy it (duplicate, mirror, array)"},
    {"if", "there are no conditionals: a model file is the list of steps taken, and each runs once"},
    {"else", "there are no conditionals: a model file is the list of steps taken, and each runs once"},
    {"def", "there are no procedures: write the steps out (helpers `let name = x => ...` only compute values)"},
    {"function", "there are no procedures: write the steps out (helpers `let name = x => ...` only compute values)"},
    {"return", "there are no procedures: helpers are single expressions, `let name = x => ...`"},
    {"const", "use `let` (every name is a constant)"},
    {"var", "use `let` (every name is a constant)"},
    {"import", "files can't import anything"},
    {"include", "files can't import anything"},
    {NULL, NULL},
};

static int edit_distance(const char *a, const char *b) {
    int la = (int)strlen(a), lb = (int)strlen(b), i, j;
    int d[64][64];
    if (la > 63 || lb > 63) return 99;
    for (i = 0; i <= la; i++) d[i][0] = i;
    for (j = 0; j <= lb; j++) d[0][j] = j;
    for (i = 1; i <= la; i++)
        for (j = 1; j <= lb; j++) {
            int c = d[i - 1][j - 1] + (a[i - 1] != b[j - 1]);
            if (d[i - 1][j] + 1 < c) c = d[i - 1][j] + 1;
            if (d[i][j - 1] + 1 < c) c = d[i][j - 1] + 1;
            d[i][j] = c;
        }
    return d[la][lb];
}

static const char *suggest_op(const char *name) {
    int n, i, best = 99;
    const opdef *ops = ops_table(&n);
    const char *out = NULL;
    for (i = 0; i < n; i++) {
        int d = edit_distance(name, ops[i].name);
        const char *dot = strchr(ops[i].name, '.');
        if (dot && !strcmp(dot + 1, name)) d = 1; /* `faces` -> `select.faces` */
        if (d < best) {
            best = d;
            out = ops[i].name;
        }
    }
    return best <= 3 ? out : NULL;
}

/* `name: value, ...` up to the end of the line (positional values first). */
static void parse_args(parser *P, stmt *s) {
    arg args[64];
    int nargs = 0, seen_named = 0, i;
    char b[64];
    while (peek(P)->t != TK_NL && peek(P)->t != TK_EOF) {
        const tok *at = peek(P);
        arg *a;
        if (nargs == 64) perr(P, at, "too many arguments");
        a = &args[nargs++];
        a->line = at->line;
        a->col = at->col;
        if (at->t == TK_ID && peekn(P, 1)->t == TK_COLON) {
            a->name = tok_str(P, at);
            next(P);
            next(P);
            seen_named = 1;
            for (i = 0; i < nargs - 1; i++)
                if (args[i].name && !strcmp(args[i].name, a->name)) perr(P, at, "option '%s' given twice", a->name);
        } else {
            a->name = NULL;
            if (seen_named) perr(P, at, "positional arguments come before named options");
        }
        a->e = parse_expr(P);
        if (peek(P)->t == TK_COMMA) {
            next(P);
            if (peek(P)->t == TK_NL || peek(P)->t == TK_EOF) break;
            continue;
        }
        if (peek(P)->t != TK_NL && peek(P)->t != TK_EOF)
            perr(P, peek(P), "expected ',' or the end of the line, found %s", tok_desc(peek(P), b, sizeof b));
    }
    s->nargs = nargs;
    s->args = PL_NEW(&P->p->arena, arg, nargs + 1);
    memcpy(s->args, args, sizeof(arg) * (size_t)nargs);
}

/* A material file's statements other than `let`: `param name = value, options`, `graph ...`,
 * `output ...` (spec/materials.md). */
static int parse_mat_stmt(parser *P, stmt ***stmts, int *n, int *cap) {
    const tok *t = peek(P);
    char b[64];
    stmt *s;
    int is_param = t->len == 5 && !memcmp(t->s, "param", 5);
    if (!is_param && !(t->len == 5 && !memcmp(t->s, "graph", 5)) && !(t->len == 6 && !memcmp(t->s, "output", 6))) return 0;
    s = PL_NEW(&P->p->arena, stmt, 1);
    s->k = is_param ? S_PARAM : S_MAT;
    s->line = t->line;
    s->col = t->col;
    next(P);
    if (is_param) {
        const tok *name = peek(P);
        if (name->t != TK_ID) perr(P, name, "expected a name after `param`, found %s", tok_desc(name, b, sizeof b));
        next(P);
        expect(P, TK_ASSIGN, "'=' after the parameter's name");
        s->name = tok_str(P, name);
        s->init = parse_expr(P);
        if (peek(P)->t == TK_COMMA) next(P);
    } else s->name = t->len == 5 ? "graph" : "output";
    parse_args(P, s);
    s->end_line = P->t[P->i > 0 ? P->i - 1 : 0].line;
    PL_RESERVE(stmt *, *stmts, *cap, *n + 1);
    (*stmts)[(*n)++] = s;
    return 1;
}

static void parse_stmt(parser *P, stmt ***stmts, int *n, int *cap) {
    const tok *t = peek(P);
    char b[64];
    if (t->t != TK_ID) perr(P, t, "expected an operation or `let`, found %s", tok_desc(t, b, sizeof b));
    if (P->p->kind == PL_PROG_MATERIAL && !(t->len == 3 && !memcmp(t->s, "let", 3))) {
        if (parse_mat_stmt(P, stmts, n, cap)) {
            if (peek(P)->t != TK_NL && peek(P)->t != TK_EOF)
                perr(P, peek(P), "expected the end of the line, found %s", tok_desc(peek(P), b, sizeof b));
            return;
        }
        perr(P, t, "a material file has `let`, `param`, `graph` and `output` statements, not '%.*s'", t->len, t->s);
    }
    if (P->p->kind == PL_PROG_MODEL && t->len == 5 && !memcmp(t->s, "param", 5)) { /* `param name = value, range:` */
        parse_mat_stmt(P, stmts, n, cap);
        if (peek(P)->t != TK_NL && peek(P)->t != TK_EOF) perr(P, peek(P), "expected the end of the line, found %s", tok_desc(peek(P), b, sizeof b));
        return;
    }
    if (t->len == 3 && !memcmp(t->s, "let", 3)) {
        next(P);
        for (;;) {
            const tok *name = peek(P);
            stmt *s;
            if (name->t != TK_ID) perr(P, name, "expected a name after `let`, found %s", tok_desc(name, b, sizeof b));
            next(P);
            if (peek(P)->t == TK_COLON) perr(P, peek(P), "write `let %.*s = value`", name->len, name->s);
            expect(P, TK_ASSIGN, "'=' after the name");
            s = PL_NEW(&P->p->arena, stmt, 1);
            s->k = S_LET;
            s->line = name->line;
            s->col = name->col;
            s->name = tok_str(P, name);
            s->init = parse_expr(P);
            s->end_line = P->t[P->i > 0 ? P->i - 1 : 0].line;
            PL_RESERVE(stmt *, *stmts, *cap, *n + 1);
            (*stmts)[(*n)++] = s;
            if (peek(P)->t == TK_COMMA) {
                next(P);
                continue;
            }
            break;
        }
    } else {
        char name[128];
        int len = 0, op, i;
        stmt *s;
        arg args[64];
        int nargs = 0, seen_named = 0;
        for (i = 0; not_here[i].word; i++)
            if ((int)strlen(not_here[i].word) == t->len && !memcmp(t->s, not_here[i].word, (size_t)t->len))
                perr(P, t, "`%s`: %s", not_here[i].word, not_here[i].why);
        /* dotted name */
        for (;;) {
            const tok *part = next(P);
            if (len + part->len + 2 > (int)sizeof name) perr(P, part, "name too long");
            memcpy(name + len, part->s, (size_t)part->len);
            len += part->len;
            if (peek(P)->t == TK_DOT && peekn(P, 1)->t == TK_ID) {
                next(P);
                name[len++] = '.';
                continue;
            }
            break;
        }
        name[len] = 0;
        if (peek(P)->t == TK_ASSIGN) perr(P, t, "to define a name write `let %s = ...`", name);
        op = ops_find(name);
        if (op < 0) {
            const char *sug = suggest_op(name);
            if (sug) perr(P, t, "unknown operation '%s'; did you mean '%s'?", name, sug);
            perr(P, t, "unknown operation '%s'", name);
        }
        s = PL_NEW(&P->p->arena, stmt, 1);
        s->k = S_OP;
        s->line = t->line;
        s->col = t->col;
        s->name = ops_table(&i)[op].name;
        s->op = op;
        if (peek(P)->t == TK_LP && peekn(P, 1)->t != TK_RP) {
            /* `move([1,0,0])` is ambiguous with a parenthesized expression; allowed as an expression */
        }
        while (peek(P)->t != TK_NL && peek(P)->t != TK_EOF) {
            const tok *at = peek(P);
            arg *a;
            if (nargs == 64) perr(P, at, "too many arguments");
            a = &args[nargs++];
            a->line = at->line;
            a->col = at->col;
            if (at->t == TK_ID && peekn(P, 1)->t == TK_COLON) {
                a->name = tok_str(P, at);
                next(P);
                next(P);
                seen_named = 1;
                for (i = 0; i < nargs - 1; i++)
                    if (args[i].name && !strcmp(args[i].name, a->name)) perr(P, at, "option '%s' given twice", a->name);
            } else {
                a->name = NULL;
                if (seen_named) perr(P, at, "positional arguments come before named options");
            }
            a->e = parse_expr(P);
            if (peek(P)->t == TK_COMMA) {
                next(P);
                if (peek(P)->t == TK_NL || peek(P)->t == TK_EOF) break;
                continue;
            }
            if (peek(P)->t != TK_NL && peek(P)->t != TK_EOF)
                perr(P, peek(P), "expected ',' or the end of the line, found %s", tok_desc(peek(P), b, sizeof b));
        }
        s->nargs = nargs;
        s->args = PL_NEW(&P->p->arena, arg, nargs + 1);
        memcpy(s->args, args, sizeof(arg) * (size_t)nargs);
        s->end_line = P->t[P->i > 0 ? P->i - 1 : 0].line;
        PL_RESERVE(stmt *, *stmts, *cap, *n + 1);
        (*stmts)[(*n)++] = s;
    }
    if (peek(P)->t != TK_NL && peek(P)->t != TK_EOF)
        perr(P, peek(P), "expected the end of the line, found %s", tok_desc(peek(P), b, sizeof b));
}

program *pl_parse(const char *src, size_t len, const char *filename) { return pl_parse_kind(src, len, filename, PL_PROG_MODEL); }

program *pl_parse_kind(const char *src, size_t len, const char *filename, int kind) {
    program *p = (program *)pl_realloc(NULL, sizeof(program));
    const char *vword = kind == PL_PROG_MATERIAL ? "plobmat" : "plob3d";
    const char *const *versions = kind == PL_PROG_MATERIAL ? supported_mat_versions : supported_versions;
    lexer L;
    parser P;
    stmt **stmts = NULL;
    int n = 0, cap = 0, i;
    memset(p, 0, sizeof *p);
    p->ok = 1;
    p->kind = kind;
    p->filename = pl_strndup(&p->arena, filename ? filename : "<input>", strlen(filename ? filename : "<input>"));
    p->src = pl_strndup(&p->arena, src, len);
    p->srclen = len;

    memset(&L, 0, sizeof L);
    L.p = p;
    L.s = p->src;
    L.n = len;
    L.line = 1;
    L.col = 1;
    lex(&L);

    memset(&P, 0, sizeof P);
    P.p = p;
    P.t = L.toks;
    P.n = L.ntoks;
    /* skip leading blank lines */
    while (peek(&P)->t == TK_NL) next(&P);
    /* version line */
    {
        const tok *t = peek(&P);
        if (t->t == TK_ID && t->len == (int)strlen(vword) && !memcmp(t->s, vword, strlen(vword))) {
            const tok *v = peekn(&P, 1);
            const char *const *sv;
            int known = 0;
            if (v->t != TK_NUM || v->len >= (int)sizeof p->version) {
                prog_diag(p, PLOB_ERROR, "version", t->line, t->col, "the version line is `%s MAJOR.MINOR`, e.g. `%s %s`", vword, vword,
                          versions[0]);
            } else {
                memcpy(p->version, v->s, (size_t)v->len);
                p->version[v->len] = 0;
                for (sv = versions; *sv; sv++)
                    if (!strcmp(*sv, p->version)) known = 1;
                if (!known)
                    prog_diag(p, PLOB_ERROR, "version", v->line, v->col, "this engine implements %s %s, not %s",
                              kind == PL_PROG_MATERIAL ? "plobmat" : "PLOB3D", versions[0], p->version);
            }
            next(&P);
            if (peek(&P)->t == TK_NUM) next(&P);
            if (peek(&P)->t != TK_NL && peek(&P)->t != TK_EOF)
                prog_diag(p, PLOB_ERROR, "version", peek(&P)->line, peek(&P)->col, "unexpected text after the version");
            while (peek(&P)->t != TK_NL && peek(&P)->t != TK_EOF) next(&P);
        } else {
            prog_diag(p, PLOB_ERROR, "version", t->line ? t->line : 1, t->col ? t->col : 1, "a %s file starts with its version line: `%s %s`",
                      kind == PL_PROG_MATERIAL ? "material" : "PLOB3D", vword, versions[0]);
        }
    }
    while (peek(&P)->t != TK_EOF) {
        if (peek(&P)->t == TK_NL) {
            next(&P);
            continue;
        }
        if (setjmp(P.jb) == 0) {
            parse_stmt(&P, &stmts, &n, &cap);
        } else {
            /* recover: skip to the end of the statement */
            while (peek(&P)->t != TK_NL && peek(&P)->t != TK_EOF) next(&P);
        }
    }
    pl_free(L.toks);
    p->nstmts = n;
    p->stmts = PL_NEW(&p->arena, stmt *, n + 1);
    if (n) memcpy(p->stmts, stmts, sizeof(stmt *) * (size_t)n);
    pl_free(stmts);
    for (i = 0; i < n; i++)
        if (p->stmts[i]->k == S_OP) p->nsteps++;
    p->steps = PL_NEW(&p->arena, stmt *, p->nsteps + 1);
    p->nsteps = 0;
    for (i = 0; i < n; i++)
        if (p->stmts[i]->k == S_OP) {
            p->steps[p->nsteps++] = p->stmts[i];
            p->stmts[i]->step = p->nsteps;
        }
    return p;
}
