# Compiler source (`src/`)

The compiler is implemented in C99 and organized by compilation phase. Keep phase boundaries explicit and avoid adding language semantics only in the backend.

- `lex/` — source buffers, tokens, keywords, numeric literals.
- `parse/` — AST definitions, recursive-descent parser, AST dump and parse pipeline.
- `sema/` — scopes, symbol registration, module resolution and semantic validation.
- `hir/` — AST lowering, typed HIR, inference, constant folding and optimization passes.
- `emit/` — native and alternate code-generation backends.
- `cli/` — command dispatch, project/build orchestration, diagnostics, debug/disassembly/recovery commands.
- `util/` — filesystem, TOML, package, source-directory and allocation helpers.

For a new syntax feature, trace it through lexer → parser → semantic analysis → HIR → emitter. Add tests for valid and invalid programs and document backend coverage. See [developer guide](../CONTRIBUTING.md).
