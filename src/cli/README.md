# Command-line interface (`src/cli/`)

Implements command dispatch and project/build orchestration, diagnostics, formatting, package workflows, debugging, disassembly and recovery. Keep CLI parsing, user-facing messages and toolchain documentation in sync.

## Source recovery

`cmd_recovery.c` owns the conservative x86-64 lifting path and CFG/data-flow
analysis. It emits Paxsy only for functions whose supported instruction subset
can be translated completely. Stack-slot lifting validates frame bounds,
slot alignment, width consistency, and initialization. Signed DWORD-to-QWORD
conversion is recognized only when an explicit `movsxd`/`movslq` operation
proves the sign-extension. Narrow `TEST reg,reg` + `JE/JNE` and `CMP argument, immediate` +
conditional-jump diamonds are emitted when both arms match a validated shape:
constant returns, or restricted 64-bit `mov` plus immediate `imul`/`add`/`sub`
expressions. Signed and unsigned 32-bit comparisons retain their respective
operand semantics. Other unsupported control-flow or memory patterns are
skipped instead of being emitted as guessed source. See
[`docs/llm/RecoveryArchitecture.md`](../../docs/llm/RecoveryArchitecture.md)
and the recovery regression tests in `tests/test_cli.py`.
