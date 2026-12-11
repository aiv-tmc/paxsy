# Editor integrations (`editors/`)

Editor support is optional and must not be required to build the compiler.

- `vscode/` — Visual Studio Code extension, language configuration and packaging script.
- `vim/` — Vim file detection and syntax highlighting.

Paxsy source files use the `.px` extension. Keep keyword lists and syntax highlighting aligned with the language reference; do not advertise parser-only or unsupported constructs as implemented.
