#ifndef PAXSY_CT_H
#define PAXSY_CT_H

#include "ast.h"
#include "diag.h"

/* Compile-time evaluation. Rewrites the typed AST in place: calls to
 * static functions become literals, static blocks become constants, and
 * static names in array-size positions become integer literals.
 * Returns the number of errors diagnosed. */
int ct_program(Node *program, Diag *diag);

/* Project-wide variant: static declarations are collected across every
 * module so cross-module static calls fold too. */
int ct_project(Node **asts, int count, Diag *diag);

#endif
