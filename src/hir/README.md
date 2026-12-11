# High-level intermediate representation (`src/hir/`)

Contains HIR definitions, AST lowering, type inference, constant folding and optimization passes. Preserve explicit typing and evaluation order. Optimizations must be conservative when aliasing, control flow or side effects cannot be proven.
