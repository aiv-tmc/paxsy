# Regression tests (`tests/`)

This directory contains the Python-driven compiler regression suite and supporting generators. Tests are organized by subsystem and observable behaviour.

- `test_language.py`, `test_parser_*.py` — syntax and language semantics.
- `test_type_safety.py`, `test_static.py`, `test_modules.py` — type system, compile-time facilities and modules.
- `test_codegen.py`, `test_link.py`, `test_opt.py` — code generation, linking and optimization.
- `test_cli.py`, `test_pkg.py`, `test_tool.py`, `test_artifacts.py` — command-line and package workflows.
- `test_std.py` — standard-library behaviour.
- `test_fuzz.py`, `fuzz_gen.py` — parser/compiler robustness.
- `run_all.sh`, `run_asan.py`, `paxsy_testlib.py` — test orchestration and shared helpers.

Run `make test` from the repository root. For memory and undefined-behaviour checks use `make test-asan` and `make test-ubsan`. A test is not complete merely because parsing succeeds: test build/runtime behaviour when relevant.

The recovery regressions in `test_cli.py` include stack-frame bounds, unsigned
DWORD locals, signed `movsxd` stack loads, arithmetic/bitwise updates, CFG and
Phi analysis, and end-to-end rebuild/run checks for functions that can be lifted
without guessing. Structured-branch end-to-end regressions cover narrow `TEST reg,reg` +
`JE/JNE` diamonds, `CMP argument, immediate` diamonds with two
immediate-return arms, and a restricted 64-bit computed-return diamond using
`mov` plus immediate `imul`/`add`/`sub`. Tests compare original and recovered
program output, including a 64-bit overflow input. Branch-heavy functions
outside these exact shapes remain intentionally omitted.
