# Semantic analysis (`src/sema/`)

Resolves declarations, names, scopes and modules, and validates language-level constraints after parsing. Keep diagnostics precise and avoid duplicating backend-specific validation here unless it is a language-wide rule.
