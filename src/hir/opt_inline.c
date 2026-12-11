/* Same-module function inliner. Statement-position calls (`let x = f(a)`,
 * `return f(a)`, and bare `f(a);`) whose callee is a small, side-effect
 * free function with a single tail return are expanded in place, and the
 * existing fold/DCE passes clean up afterwards. The pass runs inside the
 * optimisation fixpoint, so cascaded inlining happens across iterations. */
#include "hir.h"
#include <string.h>
#include <stdlib.h>

#define IMAX_BODY 24      /* nodes in the callee body                 */
#define IMAX_FNS 128

typedef struct {
    const char *name;
    const HNode *fn;
    int ok;               /* eligibility computed once                */
    int nodes;            /* body node count                          */
} IFn;

typedef struct {
    HModule *m;
    IFn fns[IMAX_FNS];
    int nfns;
    int base;             /* fresh local index base for one callee    */
    const char *cur;      /* function currently being rewritten       */
} ICtx;

static int isideeffect(HNodeKind k) {
    switch (k) {
    case HK_DEFER: case HK_SEND: case HK_RECV:
    case HK_CLOSE: case HK_ASYNC: case HK_GO_ROUTINE:
    case HK_NEW_CHAN: case HK_SELECT: case HK_FMT:
    case HK_INLINE_ASM:
        return 1;
    default:
        return 0;
    }
}

static int icount(const HNode *n) {
    if (!n) return 0;
    int c = 1;
    for (int i = 0; i < 4; i++) c += icount(n->child[i]);
    for (int i = 0; i < n->nitems; i++) c += icount(n->items[i]);
    return c;
}

static int ihas_side_effect(const HNode *n) {
    if (!n) return 0;
    if (isideeffect(n->kind)) return 1;
    for (int i = 0; i < 4; i++)
        if (ihas_side_effect(n->child[i])) return 1;
    for (int i = 0; i < n->nitems; i++)
        if (ihas_side_effect(n->items[i])) return 1;
    return 0;
}

static int itrivial(const HNode *n) {
    return n && (n->kind == HK_CONST_INT || n->kind == HK_CONST_FLOAT ||
                 n->kind == HK_CONST_CHAR ||
                 n->kind == HK_LOCAL || n->kind == HK_PARAM);
}

/* Eligibility: body present, small, no side-effect constructs, exactly
 * one return and it is the last body statement with a trivial value. */
static int ieligible(ICtx *cx, IFn *f) {
    (void)cx;
    if (f->ok) return f->ok > 0;
    f->ok = -1;
    const HNode *fn = f->fn;
    if (!fn || fn->kind != HK_FUNC || !fn->child[3]) return -1;
    const HNode *body = fn->child[3];
    if (body->kind != HK_BLOCK || body->nitems < 1) return -1;
    f->nodes = icount(body);
    if (f->nodes > IMAX_BODY) return -1;
    if (ihas_side_effect(body)) return -1;
    int nret = 0;
    const HNode *rv = NULL;
    for (int i = 0; i < body->nitems; i++) {
        const HNode *it = body->items[i];
        if (it->kind == HK_RETURN) {
            nret++;
            if (i != body->nitems - 1) return -1;
            rv = it->child[0];
        }
    }
    if (nret != 1) return -1;
    if (rv && !itrivial(rv)) return -1;
    /* no direct self-recursion */
    for (int i = 0; i < body->nitems; i++) {
        const HNode *c = body->items[i];
        if (c->kind == HK_EXPR_STMT && c->child[0] &&
            c->child[0]->kind == HK_CALL && c->child[0]->child[0] &&
            c->child[0]->child[0]->name &&
            strcmp(c->child[0]->child[0]->name, f->name) == 0)
            return -1;
    }
    f->ok = 1;
    return 1;
}

static IFn *ifind(ICtx *cx, const char *name) {
    for (int i = 0; i < cx->nfns; i++)
        if (cx->fns[i].name && strcmp(cx->fns[i].name, name) == 0)
            return &cx->fns[i];
    return NULL;
}

static int imaxlocal(const HNode *n, int mx) {
    if (!n) return mx;
    if (n->kind == HK_LOCAL && n->u.index > mx) mx = n->u.index;
    for (int i = 0; i < 4; i++) mx = imaxlocal(n->child[i], mx);
    for (int i = 0; i < n->nitems; i++) mx = imaxlocal(n->items[i], mx);
    return mx;
}

/* Deep clone with parameter substitution and local remapping. */
static HNode *icln(ICtx *cx, const HNode *n, HNode **args, int nargs,
                   int base) {
    if (!n) return NULL;
    if (n->kind == HK_PARAM) {
        /* Arguments are caller expressions: their locals keep their
         * caller indices, so clone them without the callee remap. */
        if (n->u.index < nargs)
            return icln(cx, args[n->u.index], NULL, 0, 0);
        HNode *z = hir_node(cx->m, HK_CONST_INT, n->tok);
        z->u.ival = 0;
        z->type = n->type;
        return z;
    }
    HNode *c = hir_node(cx->m, n->kind, n->tok);
    c->name = n->name;
    c->type = n->type;
    c->flags = n->flags;
    c->aux = n->aux;
    c->u = n->u;
    /* Every frame-slot index in the callee's slot space moves to the
     * caller's fresh indices so writes and reads agree. Missing a kind
     * here collides with caller slots and corrupts the SSA rename. */
    if (n->kind == HK_LOCAL || n->kind == HK_LET ||
        n->kind == HK_FOR || n->kind == HK_CATCH)
        c->u.index = base + n->u.index;
    for (int i = 0; i < 4; i++)
        c->child[i] = icln(cx, n->child[i], args, nargs, base);
    for (int i = 0; i < n->nitems; i++)
        hir_add(c, icln(cx, n->items[i], args, nargs, base));
    if (n->kind == HK_SELECT)
        for (int i = 0; i < c->nitems; i++)
            if (c->items[i] && c->items[i]->name)
                c->items[i]->u.index = base + c->items[i]->u.index;
    return c;
}

/* Try to inline the call. Returns a malloc'd vector of `m` slots: the
 * callee's statements (return dropped) plus the return value expr (or
 * NULL for a Void callee). */
static HNode **iexpand(ICtx *cx, const HNode *call, int *outm) {
    if (call->kind != HK_CALL || !call->child[0] ||
        call->child[0]->kind != HK_GLOBAL_REF || !call->child[0]->name)
        return NULL;
    IFn *f = ifind(cx, call->child[0]->name);
    /* ieligible returns -1 for ineligible callees, which is truthy:
     * compare against <= 0 or the pass expands bodies it must skip. */
    if (!f || ieligible(cx, f) <= 0) return NULL;
    const HNode *fn = f->fn;
    const HNode *body = fn->child[3];
    if ((int)fn->nitems != call->nitems) return NULL;
    int base = cx->base;
    cx->base += imaxlocal(body, -1) + 1;
    int nstmts = body->nitems - 1;   /* drop the tail return */
    HNode **v = calloc((size_t)nstmts + 1, sizeof(HNode *));
    for (int i = 0; i < nstmts; i++)
        v[i] = icln(cx, body->items[i], call->items,
                    (int)call->nitems, base);
    const HNode *ret = body->items[body->nitems - 1];
    v[nstmts] = ret->child[0]
        ? icln(cx, ret->child[0], call->items, (int)call->nitems, base)
        : NULL;
    *outm = nstmts + 1;
    return v;
}

/* Replace items[i..i] of `n` with the vector `v` (m entries, NULLs
 * skipped). The old items array is freed; the new one is malloc'd the
 * same way hir_add grows it (plain realloc array). */
static int isplice(ICtx *cx, HNode *n, int i, HNode **v, int m) {
    int nn = 0;
    for (int k = 0; k < m; k++) if (v[k]) nn++;
    HNode **ni = malloc((size_t)(n->nitems + nn - 1 + 1) * sizeof(HNode *));
    int w = i;
    memcpy(ni, n->items, (size_t)i * sizeof(HNode *));
    memcpy(ni + i + nn, n->items + i + 1,
           (size_t)(n->nitems - i - 1) * sizeof(HNode *));
    for (int k = 0; k < m; k++)
        if (v[k]) ni[w++] = v[k];
    free(n->items);
    n->items = ni;
    n->nitems = w + (n->nitems - i - 1);
    (void)cx;
    return nn;
}

/* Rewrite one subtree in place; returns the inline count. */
static long iwalk(ICtx *cx, HNode *n) {
    long done = 0;
    if (!n) return 0;
    for (int i = 0; i < 4; i++) done += iwalk(cx, n->child[i]);
    for (int i = 0; i < n->nitems; i++) {
        HNode *it = n->items[i];
        const HNode *call = NULL;
        int mode = 0;   /* 1 = stmt, 2 = let, 3 = return */
        if (it->kind == HK_EXPR_STMT && it->child[0] &&
            it->child[0]->kind == HK_CALL) {
            call = it->child[0];
            mode = 1;
        } else if (it->kind == HK_LET && it->child[1] &&
                   it->child[1]->kind == HK_CALL) {
            call = it->child[1];
            mode = 2;
        } else if (it->kind == HK_RETURN && it->child[0] &&
                   it->child[0]->kind == HK_CALL) {
            call = it->child[0];
            mode = 3;
        }
        if (call) {
            int m = 0;
            HNode **v = iexpand(cx, call, &m);
            if (v) {
                if (mode == 2) {
                    it->child[1] = v[m - 1];
                    v[m - 1] = it;
                } else if (mode == 3) {
                    it->child[0] = v[m - 1];
                    v[m - 1] = it;
                } else if (!v[m - 1]) {
                    /* bare call to a Void callee: statements only */
                } else {
                    HNode *es = hir_node(cx->m, HK_EXPR_STMT, it->tok);
                    es->child[0] = v[m - 1];
                    v[m - 1] = es;
                }
                int nn = isplice(cx, n, i, v, m);
                free(v);
                done++;
                i += nn - 1;
                continue;
            }
        }
        done += iwalk(cx, it);
    }
    return done;
}

long opt_inline(HModule *m) {
    ICtx cx;
    memset(&cx, 0, sizeof(cx));
    cx.m = m;
    const HNode *root = hir_root(m);
    if (!root) return 0;
    for (int i = 0; i < root->nitems && cx.nfns < IMAX_FNS; i++) {
        const HNode *d = root->items[i];
        if (d->kind == HK_FUNC && d->name && d->child[3]) {
            cx.fns[cx.nfns].name = d->name;
            cx.fns[cx.nfns].fn = d;
            cx.fns[cx.nfns].ok = 0;
            cx.nfns++;
        }
    }
    long total = 0;
    for (int i = 0; i < cx.nfns; i++) {
        /* Library internals are compiled as-is; the pass targets the
         * project's own functions. */
        if (strncmp(cx.fns[i].name, "std::", 5) == 0) continue;
        cx.base = imaxlocal(cx.fns[i].fn->child[3], -1) + 1;
        cx.cur = cx.fns[i].name;
        total += iwalk(&cx, cx.fns[i].fn->child[3]);
    }
    return total;
}
