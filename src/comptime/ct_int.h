#ifndef PAXSY_CT_INT_H
#define PAXSY_CT_INT_H

#include "ct.h"
#include "token.h"

#define CT_MAX_STEPS 2000000L
#define CT_MAX_DEPTH 64
#define CT_MAX_FNS 128

enum { CT_INT, CT_REAL, CT_BOOL, CT_CHAR };

typedef struct { int kind; long long i; double f; } CVal;
typedef struct { const char *name; CVal v; } CBind;
typedef struct CScope { CBind *b; int n, cap; struct CScope *up; } CScope;
typedef struct { const char *name; const Node *node; } CFn;
typedef struct { const char *name; const Node *init; CVal v; int done, busy; } CConst;

typedef struct {
    Diag *diag;
    const char *path;
    CFn fns[128];
    int nfns;
    CConst consts[256];
    int nconsts;
    CScope *scope;
    long steps;
    int depth, errors;
} CE;

CVal cv_int(long long v);
CVal cv_real(double v);
CVal cv_bool(int v);
int  cv_true(CVal v);
void ct_err(CE *e, const Node *n, const char *msg);
CBind *scope_find(CScope *s, const char *name);
void scope_push(CE *e);
void scope_pop(CE *e);
void scope_put(CE *e, const char *name, CVal v);
void scope_set(CE *e, const char *name, CVal v);
CConst *const_find(CE *e, const char *name);
int eval_const(CE *e, CConst *c, CVal *out);
int eval_call(CE *e, const Node *fn, const Node *args, int nargs, CVal *out);
int eval_expr(CE *e, const Node *n, CVal *out);
int eval_stmt(CE *e, const Node *n, CVal *out, int *retf);
void ct_set_literal(Node *n, CVal v);
Token ct_tok(int kind, const char *text, int len);

#endif
