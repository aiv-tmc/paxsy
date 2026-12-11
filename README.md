<div align="center">

<img src="logo.png" alt="Paxsy" width="180" />

# Paxsy

### A systems language. A compiler you can inspect. A toolchain you can build on.

[![CI](https://github.com/aiv-tmc/paxsy/actions/workflows/ci.yml/badge.svg)](https://github.com/aiv-tmc/paxsy/actions/workflows/ci.yml)
[![License: Apache-2.0](https://img.shields.io/badge/License-Apache--2.0-blue.svg)](LICENSE)
[![Language: C99](https://img.shields.io/badge/Compiler-C99-informational.svg)](src/)

[Documentation](docs/README.md) · [Language reference](docs/lang/README.md) · [Contribution guide](CONTRIBUTING.md) · [LLM skills](docs/llm/README.md) · [Website](https://paxsy.org)

</div>

---

Paxsy is a statically typed systems programming language with a native compiler and an integrated developer toolchain. It is built around a practical idea: **make program structure explicit, make compilation observable, and keep the path from source code to machine code understandable.**

The repository contains the compiler, project and package commands, a standard library, native code generation, optimisation passes, debugging and inspection tools, and editor support. The compiler itself is written in C99, so contributors can follow the implementation from lexer to backend without first learning a large compiler framework.

> [!IMPORTANT]
> Paxsy 1.0.4 is the current maintenance release, built on the 1.0.0 language contract. The [language specification](docs/lang/README.md), [toolchain manual](docs/lang/ToolchainUserManual.md), and the compiler's tests describe the accepted contract. The implementation-status sections identify backend and feature boundaries; never assume that every specified construct is accepted by every backend.

## Why Paxsy?

- **Systems-level control** — explicit types, pointers, allocation, aggregate layout, and native code generation.
- **A coherent toolchain** — one `paxsy` executable covers project creation, build, check, package management, formatting, linting, debugging, and binary inspection and recovery.
- **An optimisation pipeline you can inspect** — HIR passes, CFG/SSA analysis, profiling, reproducible stress benchmarks, and regression tests live in the same repository.
- **A language designed for real projects** — modules, generic specialisation, error-carrying types, `defer`, aggregate types, and concurrency constructs are part of the language design.
- **Hackable compiler architecture** — a compact C99 implementation with distinct lexer, parser, semantic analysis, HIR, optimisation, and backend layers.
- **Open collaboration** — Apache License 2.0, developer documentation, and a dedicated guide for AI-assisted language work.

## Get started

### Build Paxsy from source

Requirements: a C99 compiler, GNU Make, and a POSIX-like build environment.

```sh
git clone https://github.com/aiv-tmc/paxsy.git
cd paxsy
make -j"$(nproc)"
make test
```

The compiler is produced as `./paxsy`. Install it with:

```sh
sudo make install
```

For sanitizer and stress checks, see the [Toolchain User Manual](docs/lang/ToolchainUserManual.md#2-installation-and-building-the-compiler).

### Create and run a project

```sh
paxsy new hello
cd hello
paxsy check
paxsy build
paxsy run
```

`paxsy new` creates the project and starter source. There is no `init` command. The generated project uses a TOML manifest and `.px` source files.

### A small Paxsy example

```paxsy
use std::inout;

static GREETING = "Hello from Paxsy";

func twice(value: Int32): Int32 {
    return value * 2;
}

func main(): Void! {
    let answer: Int32 = twice(21);
    try std::inout::println("{GREETING}: {answer}");
}
```

The example illustrates the language's surface style; consult the specification and tests for exact feature and backend coverage.

## Toolchain at a glance

| Command | Purpose |
|---|---|
| `paxsy new` | Create a project scaffold |
| `paxsy check` | Parse, resolve, and type-check without producing an executable |
| `paxsy build` | Compile and link the configured target |
| `paxsy run` | Run the configured native, QEMU, Docker, or custom runtime profile |
| `paxsy test` | Compile, discover, and execute test functions |
| `paxsy bench` | Measure source lexer throughput |
| `paxsy fmt` | Format Paxsy sources |
| `paxsy clippy` | Run code-quality checks |
| `paxsy debug` | Start the integrated debugger |
| `paxsy recovery` | Reconstruct source facts from a compiled binary |
| `paxsy fetch/search/install/add` | Work with packages |

> [!NOTE]
> `paxsy test` compiles test sources, discovers test functions, and executes them, reporting each pass or failure. `paxsy bench` measures lexer throughput; sources that define `main` are also built and timed end to end (build time, binary size, median run time). The full compiler stress benchmark runs separately with `make bench-full`.

## Optimisation and performance work

Paxsy exposes four HIR optimisation levels: `0` disables optimisation, `1` enables inexpensive local passes, `2` adds CFG/SSA analysis and global value numbering, and `3` enables the full pipeline including scalar replacement. New projects use level `3` by default. The optimiser includes constant folding, propagation, global value numbering, strength reduction, dead-store elimination, dead-code elimination, CFG simplification, conservative scalar replacement, and SSA-oriented analyses. A multi-source full-language benchmark compares the maximum optimisation pipeline with an internal no-optimisation reference and verifies output equivalence.

```sh
# Per-stage and per-pass compiler timings
paxsy build --profile

# Parse modules with an exact worker count
paxsy build --threads=8

# Select a configured runtime environment (native, qemu, docker, ...)
paxsy run --profile qemu

# Full compiler / generated-program stress corpus
make bench-full

# Regression and undefined-behaviour checks
make test
make test-ubsan
```

Performance claims rest on repeatable benchmark runs on the target machine. The benchmark harness reports build time, runtime, and executable size; a single machine's results are not universal claims.

## Compile-time features: current boundary

Paxsy uses `static` for compile-time declarations and type-level facilities. `comptime` is not a keyword and serves as an ordinary identifier. The compile-time implementation covers static type aliases, compile-time type parameters and monomorphisation, static functions, and static blocks: scalar expressions, conditionals, and bounded loops evaluate at compile time, calls between static functions fold to constants, and statics are accepted in constant positions such as array sizes. Unused scalar constant storage is removed; address-taken constants retain storage. Evaluation is bounded and conservative: it performs no runtime effects, diagnoses cycles and budget overruns, and rejects unsupported constructs with a precise diagnostic.

> [!NOTE]
> `static` functions and `static` blocks are compile-time evaluated: scalar expressions, control flow (bounded loops), and calls between static functions fold to constants before code generation, and statics are accepted in constant positions such as array sizes. `comptime` is an ordinary identifier, not a compile-time modifier. See [Compile-time evaluation status](docs/lang/ToolchainUserManual.md#compile-time-evaluation-status) for the supported subset and the evaluation budgets.

## Documentation

Documentation is organized by audience:

- [Language reference](docs/lang/README.md) — the complete language contract in one specification document.
- [LLM skills and guide](docs/llm/README.md) — installable GPT, Claude, and Grok knowledge and skill bundles.
- [Contribution guide](CONTRIBUTING.md) — compiler architecture, contribution workflow, and implementation practices.
- [Documentation index](docs/README.md) — complete navigation.

## Editor support

- **Visual Studio Code:** `editors/vscode` contains the language extension source and syntax configuration. Package it with `editors/vscode/package.sh` after installing `@vscode/vsce`.
- **Vim:** syntax highlighting and file detection are in `editors/vim`.

## Contributing

Contributions are welcome, especially focused changes accompanied by tests and documentation. Before changing syntax or semantics, read the [Contribution guide](CONTRIBUTING.md). For language proposals, include examples, expected diagnostics, edge cases, and a note about backend implications.

A useful contribution is more than a parser acceptance test: it demonstrates the feature through semantic analysis, HIR lowering, code generation, and observable runtime behaviour wherever those stages apply.

## Project status

Paxsy 1.0.4 is the current maintenance release; the language contract remains compatible with the 1.0.0 baseline. The native compiler's primary target is x86-64; output formats and language-feature coverage vary by backend. The compiler's tests and manuals are the authoritative record of shipped behaviour. Active work centres on `debug`-pipeline optimisation and the source-recovery programme; see [documentation organization](docs/README.md) and the [recovery/debug tooling note](issues/POST_RELEASE_DEBUG_DISASM_RECOVERY.md).

## License

Paxsy is distributed under the [Apache License, Version 2.0](LICENSE). See [NOTICE](NOTICE) for attribution information.
