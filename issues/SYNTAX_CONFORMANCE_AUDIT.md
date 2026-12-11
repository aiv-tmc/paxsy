# Syntax conformance

- Scope: source grammar, parser/AST contracts, semantic acceptance, public
  language specification.
- The audits below are complete; the rules they record are enforced by the
  parser and covered by negative and runtime conformance tests.

## Enforced rules

### Return-statement terminator

The parser requires every `return` statement to end in `;`, unconditionally,
including before `}`. Negative conformance cases cover `return;` and
`return value` without the terminator.

### `static let` type annotation

The supported form is `static let NAME: Type = expression;`. A runtime-local
`static let` is an ordinary local binding and performs no compile-time
evaluation.

### Value-position block terminator

The final expression of a value-producing block may omit its semicolon; HIR
value marking uses the final expression statement with or without the
semicolon. The public specification states this rule for value-producing
`if`, `match`, and `catch` blocks; nested and single-statement value blocks
are pinned by tests.

### Operator spelling and precedence

The specification distinguishes bitwise `$`, delimiter `|`, and logical `||`,
and documents `&&` and `||` as symbolic aliases for `and` and `or`. Runtime
conformance tests cover `$` precedence and associativity, the `<<<` shift
alias, logical aliases, and bitwise compound assignments.

### Catch binding and error-path semantics

The catch binding is typed as `Int64`, matching the native error-code
register, before the handler body is typed; the binding's local-slot index
is recorded in `HK_CATCH`; the native selector clears `RDX` after saving the
binding and before emitting the handler body.

## Continuous conformance checks

The conformance suite exercises every public syntax example as an executable
test; every parser production carries documented precedence, associativity,
terminator, and ambiguity rules; parser-only constructs and backend feature
coverage are audited separately; type annotation omissions and inference
defaults are checked for consistency; malformed delimiters, incomplete
operators, invalid type suffixes, and illegal trailing tokens have negative
tests.

## Verified conformance matrix

| Area | Source shape | Result |
|---|---|---|
| Tuple type annotation | `let n: (Int, Int) = {1, 2};` | Accepted and executable |
| Flat tuple destructuring | `let (a, b): Int = n;` | Accepted and executable |
| Nested tuple destructuring, left branch | `let ((a, b), c): Int = value;` | Accepted, built and executed |
| Nested tuple destructuring, right branch | `let (a, (b, c)) = value;` | Accepted, built and executed |
| Nested tuple literal, left branch | `let x: ((Int, Int), Int) = {{1, 2}, 3};` | Accepted, built and executed |
| Nested tuple literal, right branch | `let x: (Int, (Int, Int)) = {4, {5, 6}};` | Accepted, built and executed |
| Three-level nested tuple literal | `let x: ((Int, (Int, Int)), Int) = {{7, {8, 9}}, 10};` | Accepted, built and executed |
| Per-binding annotations | `let (small: Int8, wide: Int16) = {6, 7};` | Accepted and executable |
| Tuple literal arity | Two-element annotation with three literal elements | Rejected |
| Destructuring operand | `let (a, b) = 42;` | Rejected |
| Expression precedence | Mixed arithmetic, shifts, comparisons and parentheses | Executed against the Pratt parser |
| Long mixed infix chain | Arithmetic, shifts, bitwise and logical operators | Built and executed; left associativity verified |

The trailing annotation in `let (a, b): Int = pair;` is a common annotation for
every binding without an individual annotation; it is not an annotation for
the tuple as a whole. An individual binding's annotation takes precedence over
the common one.

## Parser contract

All ordinary infix operators are parsed by one Pratt engine. Token-to-operator
classification is a constant-time `switch`; precedence and the normalised token
kind are returned together. Left associativity is expressed by the
`precedence + 1` right-binding-power rule. The legacy public precedence entry
points remain as thin compatibility wrappers for statement and postfix parsing
sites; they implement no separate grammars.

Every `return` statement requires its terminating `;`, including immediately
before `}`. `static let` accepts `static let NAME: Type = expression;`; a
runtime-local `static let` is an ordinary local binding and performs no
compile-time evaluation. In a value-producing block, the final expression may
omit its semicolon; HIR value marking uses the final expression statement
whether or not the semicolon is written. This rule governs value-producing
`if`, `match`, and `catch` blocks, including nested and single-statement forms.

The specification distinguishes bitwise `$`, the delimiter `|`, and logical
`||`; `&&` and `||` are symbolic aliases for `and` and `or`. The `<<<` shift
alias, bitwise compound assignments, and the precedence/associativity of every
operator are covered by runtime conformance tests.
