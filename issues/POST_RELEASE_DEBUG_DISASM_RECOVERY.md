# Debug and source recovery

The Paxsy 1.0.x toolchain ships two reverse-engineering-facing commands:
`paxsy debug` and `paxsy recovery`. This document defines their current
capabilities and their exact boundaries.

## Scope

The language, standard library, compiler feature set, optimisation pipeline,
and user manuals are complete for the 1.0.x line. Compiler-side development
is confined to the dedicated optimisation of `debug`, its debug-information
path, and the `recovery` workstream described here.

## `paxsy recovery` — current capability

Recovery reconstructs source-level information from a compiled artifact and
emits an ordinary Paxsy project. Its output is exact by construction in the
following sense: `src/` contains only functions whose translation is complete;
every emitted fact is machine-level truth, and nothing is fabricated.

- Recovered instructions are grouped into one Paxsy `asm` statement per
  symbol so that labels share a scope.
- Local conditional and unconditional branch destinations are mapped from
  linked addresses to generated local labels. Only actual destinations receive
  labels; the native assembler's bounded label table is never exhausted by
  synthetic labels.
- Foreign-binary recovery emits English per-instruction annotations for
  control-flow, call/return, stack, move/address, arithmetic, bitwise, and
  no-op instructions. Each generated project carries a `RECOVERY.md` that
  separates exact machine-level facts from source-level information the
  binary does not carry.
- A symbolic-expression pass materialises instruction-indexed nodes for
  register copies, integer add/subtract/multiply, bitwise AND/OR/XOR,
  comparisons, tests, and `lea` address computations.
- A post-dominator pass with a synthetic exit node identifies common branch
  joins. Each function is reported as recovered or skipped, with the reason.
- Per-flag reaching-definition replay attributes a conditional jump to a
  concrete `CMP` or `TEST` producer when every required RFLAGS bit reaches
  the same instruction; both explicit Intel-syntax operands of the producer
  are parsed and reflected in the recovered expression.

## Boundaries of recovery

Recovery is annotated machine-code recovery. It is not a decompiler:

- Functions without a complete semantic translation are omitted from the
  emitted source. The omission is explicit in the report, never silent.
- Unsupported instructions exclude the whole function from source output;
  unsupported operand forms remain unrecovered rather than approximated.
- The dominator relation validates loop back edges but does not recover loop
  bodies, induction variables, or source-level loop conditions.
- High-level data-flow and structured-control-flow reconstruction are
  outside the current capability. Recovery emits valid, formatted `.px` code
  only for constructs whose semantics are fully determined by the binary.

Every recovered fact carries one of four provenance classes: **exact**
(backed by embedded source/debug metadata or unambiguous binary structure),
**derived** (follows from control-flow/data-flow constraints by a documented
deterministic inference), **heuristic** (plausible, possibly alternative), or
**unknown** (not reliably recoverable). Unknown variable names receive stable
generated names; inferred types are marked as inferred. The output never
pretends to restore original names, comments, or formatting.

## `paxsy debug` — current capability and contract

The debugger supports breakpoints, single-stepping, register inspection,
trace modes, and clean teardown on normal exit, signals, failed `ptrace`
operations, and malformed debug metadata. Optimised builds retain
source/function/variable mappings where the metadata permits. Trace
formatting and I/O are performed only for enabled trace modes.
Debugger-specific benchmarks and regression tests cover breakpoints,
stepping, register inspection, trace modes, process exit, and error cleanup;
sanitiser runs pass for the code paths exercisable under sanitizers.
Performance claims rest on measured workloads only.

## Non-goals

- No new language syntax or semantic features.
- No expansion of the optimisation pipeline beyond `debug`-specific work.
- `recovery` is not a decompiler and does not claim byte-for-byte
  restoration of original source from a stripped, optimised binary.
- No documentation describes future functionality as current.
