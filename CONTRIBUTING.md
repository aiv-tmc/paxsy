# Paxsy Language and Compiler Developer Guide

This document is for people extending the Paxsy language, compiler, standard library, or tooling. It complements rather than replaces the user-facing [Toolchain User Manual](docs/lang/ToolchainUserManual.md) and [Language Specification](docs/lang/LanguageSpecification.md).

## 1. Contribution principles

1. **Follow the pipeline.** A language feature is not complete when the parser accepts it. It must have defined semantics, diagnostics, HIR representation, backend behaviour, tests, and documentation.
2. **Preserve observable semantics.** Optimisations must not change program output, error propagation, memory effects, or evaluation order.
3. **Fail conservatively.** If an analysis cannot prove a transformation safe, leave the original representation intact or emit a clear diagnostic. Never interpret allocation failure as permission to use partial analysis results.
4. **Measure before claiming speedups.** Use `--profile`, focused microbenchmarks, and `make bench-full`. Report compiler time, runtime, and code size separately.
5. **Keep the spec honest.** Mark proposals and unsupported syntax explicitly. Do not describe a parser-only feature as implemented.

## 2. Compiler pipeline

The main source path is:

```text
.px source
   │
   ▼
source loading ──► lexer ──► parser / AST
                                │
                                ▼
                     project semantic analysis
                                │
                                ▼
                         AST → HIR lowering
                                │
                                ▼
                         HIR type inference
                                │
                                ▼
                     compile-time constant expansion
                                │
                                ▼
                         HIR optimisation
                                │
                                ▼
                       backend / code emission
                                │
                                ▼
                          native linker
```

Relevant implementation directories:

| Directory | Responsibility | Entry points / notable files |
|---|---|---|
| `src/lex/` | Source buffers, tokens, lexical analysis, numeric literals | `lexer.c`, `token.h`, `numlit.c` |
| `src/parse/` | AST nodes, recursive-descent parser, parser pipeline | `parser.c`, `parser_decl.c`, `parser_expr.c`, `ast.h` |
| `src/sema/` | Name registration, scopes, module resolution, semantic checks | `sema.c`, `sema_walk.c`, `sema_mod.c` |
| `src/hir/` | HIR, lowering, type inference, constant evaluation, optimisation | `hir.h`, `lower*.c`, `tyinfer.c`, `opt*.c`, `fold.c` |
| `src/emit/` | C/LLVM-like/MLIR/CUDA and native emitters | `nemit/`, `cemit.c`, `llic.c`, `mlir_emit.c` |
| `src/cli/` | Commands, build orchestration, profiling, diagnostics presentation | `cmd_compile.c`, `cmd_check.c`, `banner.c` |
| `src/util/` | Filesystem, TOML, package and source utilities | `fsutil.c`, `toml.c`, `pkgdir.c` |
| `lib/std/` | Paxsy standard library source | module files under `lib/std/src/` |
| `tests/` | Language, CLI, backend, optimiser and regression tests | `test_*.py`, `run_all.sh` |
| `benches/` | Stable benchmark corpus and measurement harnesses | `bench_full_language.py`, `full_language/` |

The multi-file build orchestration is in `src/cli/cmd_compile.c`. It parses all project sources, performs project-wide semantic analysis, lowers modules, type-checks all HIR modules together, and then optimises each module before backend emission. Cross-module features must respect this ordering.

## 3. AST and parser extension workflow

When adding a syntax construct:

1. Add the token/keyword to `src/lex/token.h` and keyword lookup in `token.c` if needed.
2. Add a node kind and documented flag bits in `src/parse/ast.h`.
3. Implement parsing in the narrowest appropriate parser file (`parser_decl.c`, `parser_stmt.c`, `parser_expr.c`, or `parser_type.c`).
4. Update AST dumping in `src/parse/dump.c`.
5. Add semantic traversal and validation in `src/sema/`.
6. Lower to an explicit HIR form or emit a clear unsupported-feature diagnostic.
7. Add positive and negative tests: valid programs, invalid placement, duplicate names, shadowing, type mismatch, and control-flow edge cases.
8. Update the language specification and this guide.

The parser is recursive descent. Respect the existing precedence/associativity table and parser recovery strategy. Add tests to `tests/test_parser_precedence.py` whenever an operator or expression form changes.

## 4. HIR invariants

HIR is the compiler's typed, backend-facing representation. Important conventions:

- Module-level declarations are children of `HK_MODULE` roots.
- Functions store parameters in `items`, the return type in `type`, and their body in `child[3]`.
- Local slots are unique per binding within a function; shadowing gets a new slot.
- `HK_GLOBAL_REF` is resolved by type inference against the project-wide binding table.
- HIR nodes are owned by an `HModule`; allocate new nodes with `hir_node(owner, ...)` so module destruction can reclaim them.
- Type objects are interned in the process-wide type arena.
- `flags` carries effects and semantic markers. When adding a flag, document its propagation and ensure it does not collide with position-only flags.
- `lflags()` propagates child effect flags. Do not assume arbitrary flag bits should propagate; inspect its mask.

A pass that rewrites a tree must preserve type pointers, source tokens, effect flags, and ownership. Do not share a mutable HIR subtree between multiple parents unless every consumer treats it as immutable.

## 5. Optimiser architecture and safety

The pass manager is in `src/hir/opt.c`. The public optimisation levels are `0` through `3`: level `0` disables HIR passes, level `1` runs basic local/tree passes, level `2` adds CFG/SSA, GVN and dead-store elimination, and level `3` adds SROA and the full 32-round convergence budget. `PAXSY_NO_OPT=1` is an internal reference path for regression/benchmark comparison, not a supported user optimisation level.

The pipeline includes:

- conservative scalar replacement of aggregates;
- CFG reachability and pruning;
- SSA-oriented scalar analysis, Phi placement and renaming;
- SCCP-style propagation;
- global value numbering and dependency invalidation;
- integer constant folding and simplification;
- strength reduction;
- dead-store and dead-code elimination.

### Rules for a new optimisation

- Define the exact candidate set and the proof obligation before rewriting.
- Treat pointer aliasing, address-taken locals, inline assembly, calls, concurrency, `defer`, and error-control flow as barriers unless the analysis explicitly models them.
- Preserve wrapping arithmetic rules and avoid C undefined behaviour inside the compiler. In particular, guard signed division overflow (`LLONG_MIN / -1`) and division by zero.
- For CFG passes, distinguish unreachable blocks from blocks with no definitions. Phi operands are edge uses, not ordinary uses in the destination block.
- For data-flow worklists, use monotone facts and explicit convergence conditions. Ensure duplicate queue entries are suppressed when doing so is semantically safe.
- On OOM or integer-overflow risk, abort the optimisation and preserve the original HIR. Never continue with partially populated graph or bitset state.
- Add a test that fails before the change, plus a negative test proving the pass refuses an unsafe case.

### Profiling and benchmarks

```sh
paxsy build --profile
make bench-full
python3 tests/test_opt.py
```

`--profile` reports frontend and backend stages plus optimiser pass timings. `make bench-full` compares maximum optimisation with the internal no-opt reference and checks identical observable output. Use repeated runs and medians; avoid presenting a single noisy timing as a stable improvement.


For the current compile-time feature boundary, see the [Toolchain User Manual](docs/lang/ToolchainUserManual.md#compile-time-evaluation-status).
