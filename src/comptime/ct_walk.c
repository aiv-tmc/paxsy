/* Compile-time driver: collects static declarations, folds every
 * static call to a literal, evaluates static blocks, and substitutes
 * static names in array-size positions. */
#include "ct_int.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void collect_decls(CE *e, const Node *n) {
    if (!n) return;
    if ((n->kind == NK_STATIC_FN || n->kind == NK_STATIC_CONST) && n->name) {
        if (n->kind == NK_STATIC_FN) {
            if (e->nfns < CT_MAX_FNS) {
                e->fns[e->nfns].name = n->name;
                e->fns[e->nfns].node = n;
                e->nfns++;
            }
        } else if (e->nconsts < 256 && n->child[1]) {
            e->consts[e->nconsts].name = n->name;
            e->consts[e->nconsts].init = n->child[1];
            e->consts[e->nconsts].done = 0;
            e->consts[e->nconsts].busy = 0;
            e->nconsts++;
        }
    }
    for (int i = 0; i < 4; i++) collect_decls(e, n->child[i]);
    for (int i = 0; i < n->item_count; i++) collect_decls(e, n->items[i]);
}

/* A fabricated token's text must live as long as the AST, so it is
 * heap-allocated and never freed: the compiler exits after lowering. */
Token ct_tok(int kind, const char *text, int len) {
    Token t;
    memset(&t, 0, sizeof(t));
    t.kind = kind;
    char *buf = malloc((size_t)len + 1);
    memcpy(buf, text, (size_t)len);
    buf[len] = 0;
    t.start = buf;
    t.len = len;
    return t;
}

void ct_set_literal(Node *n, CVal v) {
    char buf[64];
    Token t;
    if (v.kind == CT_REAL) {
        int len = snprintf(buf, sizeof(buf), "%.17g", v.f);
        t = ct_tok(TK_FLOAT_LIT, buf, len);
    } else if (v.kind == CT_BOOL) {
        t = ct_tok(v.i ? TK_KW_TRUE : TK_KW_FALSE, v.i ? "true" : "false",
                   v.i ? 4 : 5);
    } else if (v.kind == CT_CHAR) {
        char bytes[8];
        int len = 1;
        if (v.i > 0xFFFFFF) len = 4;
        else if (v.i > 0xFFFF) len = 3;
        else if (v.i > 0xFF) len = 2;
        for (int k = 0; k < len; k++)
            bytes[k] = (char)(v.i >> (8 * (len - 1 - k)));
        t = ct_tok(TK_CHAR_LIT, bytes, len);
    } else {
        int len = snprintf(buf, sizeof(buf), "%lld", v.i);
        t = ct_tok(TK_INT_LIT, buf, len);
    }
    n->kind = NK_LITERAL;
    n->tok = t;
    n->op = 0;
    n->name = NULL;
    for (int i = 0; i < 4; i++) n->child[i] = NULL;
    free(n->items);
    n->items = NULL;
    n->item_count = 0;
    n->item_cap = 0;
}

static void rewrite(CE *e, Node *n);

static void rewrite_children(CE *e, Node *n) {
    for (int i = 0; i < 4; i++)
        if (n->child[i]) rewrite(e, n->child[i]);
    for (int i = 0; i < n->item_count; i++)
        if (n->items[i]) rewrite(e, n->items[i]);
}

static void rewrite(CE *e, Node *n) {
    if (!n) return;
    /* A static function body is evaluated with its own parameter scope
     * each time it is called; folding its inner calls standalone would
     * fail on the parameter names. */
    if (n->kind == NK_STATIC_FN) return;
    rewrite_children(e, n);

    if (n->kind == NK_CALL && n->child[0] &&
        n->child[0]->kind == NK_NAME) {
        const Node *fn = NULL;
        for (int i = 0; i < e->nfns; i++)
            if (strcmp(e->fns[i].name, n->child[0]->name) == 0)
                fn = e->fns[i].node;
        if (fn) {
            CVal v;
            if (eval_call(e, fn, n, n->item_count, &v) == 0)
                ct_set_literal(n, v);
        }
        return;
    }
    if (n->kind == NK_STATIC_BLOCK && n->name) {
        /* Evaluate the block and redeclare it as a constant. */
        CScope *saved = e->scope;
        e->scope = NULL;
        CVal v = cv_int(0);
        int retf = 0;
        if (eval_stmt(e, n, &v, &retf) == 0) {
            n->kind = NK_STATIC_CONST;
            n->child[0] = NULL;
            Node *lit = calloc(1, sizeof(Node));
            ct_set_literal(lit, v);
            n->child[1] = lit;
            if (e->nconsts < 256) {
                e->consts[e->nconsts].name = n->name;
                e->consts[e->nconsts].init = NULL;
                e->consts[e->nconsts].v = v;
                e->consts[e->nconsts].done = 1;
                e->nconsts++;
            }
        }
        e->scope = saved;
        return;
    }
    if (n->kind == NK_TYPE_ARRAY && n->child[1] &&
        n->child[1]->kind == NK_NAME) {
        CConst *c = const_find(e, n->child[1]->name);
        if (c) {
            CVal v;
            if (eval_const(e, c, &v) == 0)
                ct_set_literal(n->child[1], v);
        }
    }
}

int ct_program(Node *program, Diag *diag) {
    CE e;
    memset(&e, 0, sizeof(e));
    e.diag = diag;
    e.path = "<compile-time>";
    collect_decls(&e, program);
    rewrite(&e, program);
    return e.errors;
}

int ct_project(Node **asts, int count, Diag *diag) {
    CE e;
    memset(&e, 0, sizeof(e));
    e.diag = diag;
    e.path = "<compile-time>";
    for (int i = 0; i < count; i++)
        if (asts[i]) collect_decls(&e, asts[i]);
    for (int i = 0; i < count; i++)
        if (asts[i]) rewrite(&e, asts[i]);
    return e.errors;
}
