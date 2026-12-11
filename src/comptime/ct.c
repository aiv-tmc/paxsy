/* Compile-time evaluator for static functions and static blocks.
 * Everything here operates on the typed AST before lowering: values are
 * scalars, loops are budgeted, and every static call is folded to a
 * literal so the backends never see compile-time constructs. */
#include "ct_int.h"
#include "token.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>


CVal cv_int(long long v)  { CVal r; r.kind = CT_INT;  r.i = v; r.f = 0; return r; }
CVal cv_real(double v)    { CVal r; r.kind = CT_REAL; r.i = 0; r.f = v; return r; }
CVal cv_bool(int v)       { CVal r; r.kind = CT_BOOL; r.i = !!v; r.f = 0; return r; }
int cv_true(CVal v) {
    if (v.kind == CT_REAL) return v.f != 0;
    return v.i != 0;
}

void ct_err(CE *e, const Node *n, const char *msg) {
    if (e->errors < 8)
        diag_report(e->diag, DK_ERROR, e->path, n->tok.line, n->tok.col,
                    "compile-time evaluation: %s", msg);
    e->errors++;
}

/* Update the nearest existing binding up the chain (assignment). */
void scope_set(CE *e, const char *name, CVal v) {
    CBind *b = scope_find(e->scope, name);
    if (b) b->v = v;
    else scope_put(e, name, v);
}

CBind *scope_find(CScope *s, const char *name) {
    for (; s; s = s->up)
        for (int i = 0; i < s->n; i++)
            if (strcmp(s->b[i].name, name) == 0) return &s->b[i];
    return NULL;
}

void scope_push(CE *e) {
    CScope *s = calloc(1, sizeof(*s));
    s->up = e->scope;
    e->scope = s;
}

void scope_pop(CE *e) {
    CScope *s = e->scope;
    e->scope = s->up;
    free(s->b);
    free(s);
}

/* Bind in the current scope only, shadowing any outer binding. */
void scope_put(CE *e, const char *name, CVal v) {
    CScope *s = e->scope;
    for (int i = 0; i < s->n; i++)
        if (strcmp(s->b[i].name, name) == 0) { s->b[i].v = v; return; }
    if (s->n == s->cap) {
        s->cap = s->cap ? s->cap * 2 : 8;
        s->b = realloc(s->b, sizeof(CBind) * (size_t)s->cap);
    }
    s->b[s->n].name = name;
    s->b[s->n].v = v;
    s->n++;
}

CConst *const_find(CE *e, const char *name) {
    for (int i = 0; i < e->nconsts; i++)
        if (strcmp(e->consts[i].name, name) == 0) return &e->consts[i];
    return NULL;
}

static long long parse_int_tok(const Token *t) {
    const char *s = t->start;
    int len = t->len, i = 0;
    int neg = 0, base = 10;
    if (i < len && (s[i] == '-' || s[i] == '+')) { neg = s[i] == '-'; i++; }
    if (i + 1 < len && s[i] == '0' && (s[i + 1] == 'x' || s[i + 1] == 'X')) { base = 16; i += 2; }
    else if (i + 1 < len && s[i] == '0' && (s[i + 1] == 'b' || s[i + 1] == 'B')) { base = 2; i += 2; }
    else if (i + 1 < len && s[i] == '0' && (s[i + 1] == 'o' || s[i + 1] == 'O')) { base = 8; i += 2; }
    long long v = 0;
    for (; i < len; i++) {
        char c = s[i];
        if (c == '_') continue;
        int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10
             : c >= 'A' && c <= 'F' ? c - 'A' + 10 : 99;
        if (d >= base) break;
        v = v * base + d;
    }
    return neg ? -v : v;
}

int eval_expr(CE *e, const Node *n, CVal *out);
int eval_stmt(CE *e, const Node *n, CVal *out, int *retf);

int eval_const(CE *e, CConst *c, CVal *out) {
    if (c->done) { *out = c->v; return 0; }
    if (c->busy) { ct_err(e, c->init, "cyclic static reference"); return -1; }
    c->busy = 1;
    if (eval_expr(e, c->init, out) != 0) { c->busy = 0; return -1; }
    c->v = *out;
    c->done = 1;
    c->busy = 0;
    return 0;
}

int eval_call(CE *e, const Node *fn, const Node *args, int nargs, CVal *out) {
    if (++e->depth > CT_MAX_DEPTH) {
        ct_err(e, fn, "call depth budget exceeded");
        e->depth--;
        return -1;
    }
    if (e->steps++ > CT_MAX_STEPS) {
        ct_err(e, fn, "step budget exceeded");
        e->depth--;
        return -1;
    }
    scope_push(e);
    for (int i = 0; i < fn->item_count && i < nargs; i++) {
        CVal v;
        if (eval_expr(e, args->items[i], &v) != 0) { scope_pop(e); e->depth--; return -1; }
        scope_put(e, fn->items[i]->name, v);
    }
    int retf = 0;
    *out = cv_int(0);
    int rc = eval_stmt(e, fn->child[3], out, &retf);
    (void)retf;
    scope_pop(e);
    e->depth--;
    return rc;
}

int eval_expr(CE *e, const Node *n, CVal *out) {
    if (!n) { ct_err(e, n, "missing expression"); return -1; }
    switch (n->kind) {
    case NK_LITERAL:
        if (n->tok.kind == TK_INT_LIT) {
            *out = cv_int(parse_int_tok(&n->tok));
        }
        else if (n->tok.kind == TK_FLOAT_LIT) {
            char buf[64];
            int len = n->tok.len < 63 ? n->tok.len : 63;
            memcpy(buf, n->tok.start, (size_t)len);
            buf[len] = 0;
            *out = cv_real(strtod(buf, NULL));
        } else if (n->tok.kind == TK_CHAR_LIT) {
            long long v = 0;
            for (int i = 0; i < n->tok.len && i < 8; i++)
                v = (v << 8) | (unsigned char)n->tok.start[i];
            *out = cv_int(v);
            out->kind = CT_CHAR;
        } else if (n->tok.kind == TK_KW_TRUE) *out = cv_bool(1);
        else if (n->tok.kind == TK_KW_FALSE) *out = cv_bool(0);
        else { ct_err(e, n, "unsupported literal"); return -1; }
        return 0;
    case NK_NAME: {
        CBind *b = scope_find(e->scope, n->name);
        if (b) {
            *out = b->v; return 0;
        }
        CConst *c = const_find(e, n->name);
        if (c) return eval_const(e, c, out);
        ct_err(e, n, "unknown name in constant");
        return -1;
    }
    case NK_UNARY: {
        CVal v;
        if (eval_expr(e, n->child[0], &v) != 0) return -1;
        switch (n->op) {
        case TK_MINUS: *out = v.kind == CT_REAL ? cv_real(-v.f) : cv_int(-v.i); return 0;
        case TK_PLUS: *out = v; return 0;
        case TK_BANG: *out = cv_bool(!cv_true(v)); return 0;
        case TK_TILDE: *out = cv_int(~v.i); return 0;
        }
        ct_err(e, n, "unsupported unary operator");
        return -1;
    }
    case NK_BINARY: {
        CVal l, r;
        if (n->op == TK_ANDAND || n->op == TK_OROR) {
            if (eval_expr(e, n->child[0], &l) != 0) return -1;
            int lt = cv_true(l);
            if (n->op == TK_ANDAND && !lt) { *out = cv_bool(0); return 0; }
            if (n->op == TK_OROR && lt) { *out = cv_bool(1); return 0; }
            if (eval_expr(e, n->child[1], &r) != 0) return -1;
            *out = cv_bool(cv_true(r));
            return 0;
        }
        if (n->op == TK_ASSIGN) {
            if (n->child[0]->kind != NK_NAME) {
                ct_err(e, n, "unsupported assignment target");
                return -1;
            }
            if (eval_expr(e, n->child[1], &r) != 0) return -1;
            scope_set(e, n->child[0]->name, r);
            *out = r;
            return 0;
        }
        if (eval_expr(e, n->child[0], &l) != 0) return -1;
        if (eval_expr(e, n->child[1], &r) != 0) return -1;
        int real = l.kind == CT_REAL || r.kind == CT_REAL;
        double lf = real ? (l.kind == CT_REAL ? l.f : (double)l.i) : 0;
        double rf = real ? (r.kind == CT_REAL ? r.f : (double)r.i) : 0;
        switch (n->op) {
        case TK_PLUS:  *out = real ? cv_real(lf + rf) : cv_int(l.i + r.i); return 0;
        case TK_MINUS: *out = real ? cv_real(lf - rf) : cv_int(l.i - r.i); return 0;
        case TK_STAR:  *out = real ? cv_real(lf * rf) : cv_int(l.i * r.i); return 0;
        case TK_SLASH:
            if ((real ? rf == 0 : r.i == 0)) { ct_err(e, n, "division by zero"); return -1; }
            *out = real ? cv_real(lf / rf) : cv_int(l.i / r.i);
            return 0;
        case TK_PERCENT:
            if (r.i == 0) { ct_err(e, n, "division by zero"); return -1; }
            *out = cv_int(l.i % r.i);
            return 0;
        case TK_AMP:   *out = cv_int(l.i & r.i); return 0;
        case TK_PIPE:  *out = cv_int(l.i | r.i); return 0;
        case TK_CARET: *out = cv_int(l.i ^ r.i); return 0;
        case TK_SHL:   *out = cv_int((long long)((unsigned long long)l.i << (r.i & 63))); return 0;
        case TK_SHR:   *out = cv_int(l.i >> (r.i & 63)); return 0;
        case TK_EQ:  *out = cv_bool(real ? lf == rf : l.i == r.i); return 0;
        case TK_NE:    *out = cv_bool(real ? lf != rf : l.i != r.i); return 0;
        case TK_LT:    *out = cv_bool(real ? lf < rf : l.i < r.i); return 0;
        case TK_LE:    *out = cv_bool(real ? lf <= rf : l.i <= r.i); return 0;
        case TK_GT:    *out = cv_bool(real ? lf > rf : l.i > r.i); return 0;
        case TK_GE:    *out = cv_bool(real ? lf >= rf : l.i >= r.i); return 0;
        }
        ct_err(e, n, "unsupported binary operator");
        return -1;
    }
    case NK_CAST: {
        CVal v;
        if (eval_expr(e, n->child[0], &v) != 0) return -1;
        if (n->op == TK_KW_AS) {
            *out = v.kind == CT_REAL ? cv_int((long long)v.f) : v;
            if (v.kind == CT_REAL) out->kind = CT_INT;
        }
        return 0;
    }
    case NK_CALL: {
        const Node *fn = NULL;
        if (n->child[0] && n->child[0]->kind == NK_NAME)
            for (int i = 0; i < e->nfns; i++)
                if (strcmp(e->fns[i].name, n->child[0]->name) == 0) fn = e->fns[i].node;
        if (!fn) { ct_err(e, n, "only static functions are callable at compile time"); return -1; }
        return eval_call(e, fn, n, n->item_count, out);
    }
    default:
        ct_err(e, n, "not a compile-time constant expression");
        return -1;
    }
}

int eval_stmt(CE *e, const Node *n, CVal *out, int *retf) {
    if (!n) return 0;
    if (++e->steps > CT_MAX_STEPS) { ct_err(e, n, "step budget exceeded"); return -1; }
    switch (n->kind) {
    case NK_STATIC_BLOCK:
    case NK_BLOCK: {
        CVal last = cv_int(0);
        scope_push(e);
        for (int i = 0; i < n->item_count; i++) {
            CVal v = cv_int(0);
            int r = eval_stmt(e, n->items[i], &v, retf);
            if (r == 0 && !*retf) last = v;
            if (r != 0 || *retf) {
                scope_pop(e);
                if (r == 0) *out = v;   /* propagate the return value */
                return r;
            }
        }
        scope_pop(e);
        *out = last;
        return 0;
    }
    case NK_EXPR_STMT:
        return eval_expr(e, n->child[0], out);
    case NK_LET: {
        CVal v = cv_int(0);
        if (n->child[1] && eval_expr(e, n->child[1], &v) != 0) return -1;
        scope_put(e, n->name, v);
        *out = v;
        return 0;
    }
    case NK_IF: {
        CVal c;
        if (eval_expr(e, n->child[0], &c) != 0) return -1;
        const Node *br = cv_true(c) ? n->child[1] : n->child[2];
        return br ? eval_stmt(e, br, out, retf) : 0;
    }
    case NK_WHILE: {
        for (;;) {
            CVal c;
            if (eval_expr(e, n->child[0], &c) != 0) return -1;
            if (!cv_true(c)) return 0;
            if (eval_stmt(e, n->child[1], out, retf) != 0 || *retf) return 0;
        }
    }
    case NK_FOR: {
        /* Range form: for LO..HI |i| body. The range arrives as one
         * DOTDOT binary in child[1]; the body is child[2]. */
        CVal lo = cv_int(0), hi = cv_int(0);
        /* The range parses as one NK_RANGE node in child[0]; the body
         * is child[3]. */
        const Node *range = n->child[0];
        if (range && range->kind == NK_RANGE) {
            if (range->child[0] && eval_expr(e, range->child[0], &lo) != 0) return -1;
            if (eval_expr(e, range->child[1], &hi) != 0) return -1;
        } else if (range) {
            ct_err(e, n, "container for loops are not compile-time");
            return -1;
        }
        scope_push(e);
        const Node *fbody = n->child[3] ? n->child[3] : n->child[2];
        for (long long i = lo.i; i < hi.i; i++) {
            scope_put(e, n->name, cv_int(i));
            if (eval_stmt(e, fbody, out, retf) != 0 || *retf) break;
        }
        scope_pop(e);
        return 0;
    }
    case NK_RETURN:
        *retf = 1;
        if (n->child[0]) return eval_expr(e, n->child[0], out);
        *out = cv_int(0);
        return 0;
    case NK_STATIC_CONST: {
        CVal v = cv_int(0);
        if (n->child[1] && eval_expr(e, n->child[1], &v) != 0) return -1;
        if (e->nconsts < 256) {
            e->consts[e->nconsts].name = n->name;
            e->consts[e->nconsts].init = NULL;
            e->consts[e->nconsts].v = v;
            e->consts[e->nconsts].done = 1;
            e->nconsts++;
        }
        scope_put(e, n->name, v);
        *out = v;
        return 0;
    }
    default:
        ct_err(e, n, "unsupported statement in compile-time block");
        return -1;
    }
}

