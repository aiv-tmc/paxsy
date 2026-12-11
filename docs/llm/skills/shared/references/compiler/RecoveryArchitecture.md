# Recovery Architecture

`paxsy recovery` reconstructs source-level information from a compiled artifact. Its output is an ordinary Paxsy project, not an analysis bundle: `src/` contains only functions translated completely, and the project root contains a valid `<name>.toml` manifest. It does not create placeholder source files, synthetic tests or benchmarks, documentation, assets, or a generated `RECOVERY.md`. If no function can be translated completely and no embedded Paxsy source archive exists, the command fails and removes the empty output directory instead of presenting an empty project as a successful recovery.

Embedded-source recovery restores the archived source files byte-for-byte and creates only the minimal project manifest needed to build them. It does not invent missing project metadata or additional directories. For binaries without embedded source, the semantic lifter currently supports a narrow x86-64 System V subset; unsupported functions are omitted rather than replaced by assembly or fabricated names. Analysis counters are printed as a short command-line summary and are not mixed into the recovered application.

## Recovery levels

### 1. Embedded Paxsy source archive

Paxsy builds may contain a source archive. When its metadata is valid and compatible, recovery restores the original files byte-for-byte. This is the only path that can promise exact source restoration.

### 2. High-level instruction lifting

The current semantic lifter targets a deliberately narrow, well-defined ABI and instruction subset:

- Input format: little-endian ELF64.
- Machine: x86-64 (`EM_X86_64`).
- Calling convention: System V AMD64.
- Function shape: straight-line integer data flow ending in `ret`, with a limited conditional-move form when a signed `cmp` supplies still-valid condition flags. A narrow frame-pointer stack-local form is also supported when every accessed slot is a fixed, aligned `QWORD PTR` or `DWORD PTR [rbp - constant]` location and all reads are preceded by a recognized write. DWORD values are modeled as zero-extended unsigned 32-bit values; signed narrow-type reconstruction is not inferred. The lifter bounds slots either by the explicit `sub rsp, size` frame allocation or, for leaf functions without an allocation, by the 128-byte System V red zone.
- Register inputs: `RDI`, `RSI`, `RDX`, `RCX`, `R8`, and `R9`.
- Return value: `RAX`.
- Supported operations: 64-bit register moves, zero-extension from 8/16/32-bit registers, integer add/subtract/multiply, bitwise AND/OR/XOR, logical and arithmetic shifts, increment/decrement, selected `lea` base/index/scale expressions, zeroing XOR, and return. The stack-local subset additionally accepts 32-bit moves and arithmetic when their zero-extension/wraparound behavior is explicit.

The lifter performs symbolic register propagation. Each incoming argument register starts with a concise Paxsy parameter value (`a`, `b`, `c`, ...). Supported instructions update the symbolic value associated with their destination register. At `ret`, the final `RAX` expression is emitted as a typed Paxsy function returning `Int64`.

Each translated function is wrapped in a local module named after its binary symbol, so other source files can import it with `use symbol;`. The function itself keeps the binary symbol name and uses concise parameter identifiers. Short English comments describe the verified operation in the reconstructed expression (for example, scaling by a constant or applying a bitwise mask); domain-specific intent and original names are used only when source metadata preserves them.

### 3. Basic-block and CFG analysis

The recovery pass requests Intel syntax from `objdump` because its operand analysis and current lifter use destination-first operand order. It constructs a conservative intraprocedural control-flow graph from that disassembly before attempting semantic lifting:

- A leader is the first instruction, an in-function branch destination, or the instruction after a branch or return.
- Each basic block ends at its final instruction and receives fallthrough, conditional, or unconditional successor edges as appropriate. Predecessor lists are built at the same time, with duplicate edges removed.
- Reachability is computed from the function entry with an iterative DFS, avoiding recursion on large generated functions.
- Immediate dominators are computed over reverse postorder using the Cooper-Harvey-Kennedy iterative algorithm. Unreachable blocks do not participate in dominator or loop classification.
- Address-order retreating edges remain useful loop candidates, but are distinguished from natural-loop back edges: a natural-loop header must dominate the source block. Distinct natural-loop headers are counted separately.
- Branch destinations outside the current function are recorded as unresolved rather than attached to an invented block.
- A forward reaching-definitions fixed point tracks recognized writes to the 16 general-purpose x86-64 registers. Values are instruction-definition ids, entry values, undefined values, or stable block/register merge ids. Partial-register writes conservatively kill the whole parent register.
- Joins with at least two reachable predecessors and distinct incoming definitions are reported as register merge / Phi candidates. Internal counters track the incoming predecessor values associated with those candidates.
- A conservative syntactic operand scan identifies explicit register reads and replays each block from its converged reaching-definition state. It reports resolved uses, uses that currently resolve to a merge value, and unresolved uses. This remains a def-use estimate: implicit register operands, partial-register value semantics, memory aliasing, and architecture-specific side effects are not represented.
- A compatibility forward dataflow still tracks one coarse condition-code value for the earlier compatibility counters. In parallel, a new per-bit forward dataflow independently tracks CF, PF, AF, ZF, SF, and OF. It computes the exact condition-bit dependency mask for common Jcc/CMOVcc/SETcc aliases (including unsigned, signed, parity, overflow, and zero conditions), and creates independent merge values at CFG joins.
- A symbolic-expression pass materializes temporary instruction-indexed nodes for register copies, integer add/subtract/multiply, bitwise AND/OR/XOR, comparisons, tests, and `lea` address calculations. Each node records its operation kind, destination register when recognized, and the reaching-definition ids of its explicit register inputs. Its operand parser splits Intel-syntax operands while respecting bracket nesting and classifies register, immediate, memory, and unknown operands. Register aliases carry 8/16/32/64-bit width where recognized; memory operands retain their original normalized address text and an explicit width when an Intel `PTR` qualifier is present. Immediate values are parsed with checked signed integer conversion. Internal counters track each operand category and unknown operands. This is a typed operand layer attached to symbolic nodes. Memory operands additionally attempt a bounded address decomposition into base register, index register, scale, and signed displacement (including RIP-relative bases); malformed or unsupported forms remain explicitly unresolved. Destination writes record their width, including the x86-64 zero-extension property of 32-bit GPR writes. Eight- and sixteen-bit writes are still treated conservatively as invalidating the parent-register reaching definition rather than preserving untouched bit slices. Each symbolic node now has a stable function-local id (instruction index + 1). Typed register operands retain their reaching-definition id and, when that definition has a symbolic node, a direct expression-node link; Phi-valued inputs retain the Phi id. Parsed memory addresses also link their base and index registers to the reaching definitions active at that instruction. These links make the instruction-indexed records a persistent-for-the-analysis expression graph with explicit def-use edges, but not a fully renamed SSA graph: entry/unknown values remain sentinel ids, Phi values are references to the existing register-merge records, and memory contents are not represented as values. Signedness, overflow, exact partial-register slices, memory aliasing, and path predicates remain unmodelled, and these nodes are not emitted as recovered Paxsy.
- The new per-bit model accounts for partial flag effects: `inc`/`dec` preserve CF while defining PF/AF/ZF/SF/OF; logical operations define CF/PF/ZF/SF/OF while treating AF as undefined; shifts remain fully conservative because zero counts preserve flags while OF/AF and carry results depend on count and operand width; unknown and carry-dependent instructions invalidate all affected bits. Multiply and less-common flag effects remain conservative. The earlier coarse counters are retained for compatibility and should not be interpreted as the new per-bit result.
- A post-dominator pass uses a synthetic exit node and iterative bit-set intersection to identify common branch joins. It reports reachable blocks processed by the pass and functions skipped by its size limit, conditional branches with a common real join, and the narrow simple-diamond case where each arm is empty or one block that flows directly to the join. For each such candidate it materializes a temporary `RecoveryIfRegion` record with header, true/taken entry, false/fall-through entry, and join block. Recognized Jcc mnemonics retain both the taken-edge predicate and its inverse for the false edge; unsupported loop/count branches remain unresolved. At each region join, predecessor-labelled register Phi operands are matched to the terminal predecessor of the true and false arms (the header itself for an empty arm, otherwise the single arm block). The Phi record retains both reaching-definition ids and the originating branch header; a pair counts as resolved only when the two arm predecessors are distinct, the Phi has exactly two incoming CFG operands, and neither input is UNDEF. Joins with extra or missing predecessor edges are counted as ambiguous and unresolved instead of being mistaken for a simple conditional value. This is still diagnostic data, not a source-level assignment or expression, and multiple/overlapping regions are not yet represented by a persistent region tree. Large CFGs above the conservative analysis limit are skipped rather than consuming unbounded memory.
- The analyzer retains detailed counters for reachable blocks, control-flow edges, branches, loops, post-dominator joins, Phi candidates, reaching definitions, register and flag dataflow, symbolic expressions, typed operands, and memory-address decomposition. The CLI prints only a compact summary; detailed analysis data is not written into the recovered application directory.

This analysis is not a general source reconstruction pass. The dominator relation validates loop back edges but does not recover loop bodies, induction variables, or source-level loop conditions. Post-dominator joins remain structural hints; temporary `RecoveryIfRegion` records and Phi input ids are not a persistent region tree. A separate, deliberately narrow emitter recognizes one exact branch-return shape (documented under Next77 below); it does not consume arbitrary region records or prove branch-side effects equivalent. Indirect jumps, exception edges, jump tables, nested/overlapping regions, and interprocedural control flow are not resolved. Other unsupported branches are still omitted from `.px` output.

### 4. Semantic output policy

If a function contains an unsupported instruction, memory access, call, conditional branch, complex stack frame, or unsupported ABI, the high-level lifter declines the entire function. It does not emit an instruction block or fabricate a high-level implementation. The command-line result reports whether translation succeeded; generated `.px` files contain only complete semantic translations.

This all-or-nothing policy prevents a partially translated function from being mistaken for a production implementation.

## Correctness rules

- ABI selection is gated by the ELF class, byte order, and machine identifier. The System V argument map is not applied to PE binaries or other architectures.
- Arithmetic and value propagation use 64-bit register aliases. Explicit zero-extension from an 8-, 16-, or 32-bit source is represented as an equivalent bit mask; other narrow-width operations are not silently treated as `Int64` operations.
- A function is lifted only when every instruction before its return is recognised by the current subset.
- A conditional branch defers source generation unless the function matches the narrow Next77 TEST/Jcc return-diamond rule below. Non-stack memory operands, unsupported-width or non-RBP-relative stack accesses, calls, unknown register values, and unsupported instructions still defer the whole function. The current stack model is a bounded set of exact, aligned, negative RBP-relative DWORD/QWORD slots. DWORD slots preserve x86-64 zero-extension and 32-bit wraparound; they are not promoted as signed source-language types. Explicit frame allocations are limited to 1 MiB and accesses must fall inside the reserved range; leaf functions without an explicit allocation may use only the 128-byte System V red zone. Positive RBP offsets (incoming stack arguments), overlapping/unaligned slots, arrays, structs, address escapes, dynamic indices, RSP-relative locals, and arbitrary memory effects are not inferred.
- CFG analysis remains diagnostic evidence except for the separately validated Next77 branch-return pattern; no general CFG-to-source conversion is implied.
- Unsupported functions remain omitted until additional semantic passes can translate them completely.
- Generated source uses only semantics supported by the current analysis pass.

## Current validation

The CLI regression suite compiles small C/assembly functions, recovers them, checks emitted Paxsy expressions, and runs `paxsy check` and runtime comparisons where applicable. Cases cover arithmetic, scaled `lea`, bitwise operations, stack slots, signed widening, and one TEST/Jcc two-return diamond. More complex branching functions verify that incomplete translations are not emitted as application source and that an empty project is never reported as success. CFG fixtures exercise dominators, post-dominators, Phi inputs, per-bit flag provenance, and CMP/TEST operand classification; the user-facing output is deliberately limited to a compact terminal summary.

## Analysis scope

The recovery pipeline is a conservative lifter with a documented boundary. Its present scope:

1. **Instruction records:** instructions are handled as structured opcode, operand, width, address, and target records alongside their text form.
2. **Instruction-level symbolic execution:** the analysis-lifetime graph tracks SSA renaming, Phi edge typing, memory address expressions, and typed operands linked to register definitions. Flag semantics cover the supported x86 instruction families; undefined flag values are modelled explicitly. CFG dominators and predecessor-labelled register/flag merges anchor definition placement and renaming.
3. **Memory model:** recovery covers stack slots, loads/stores, pointer arithmetic, and selected global references within the bounded frame rules described above.
4. **ABI and calls:** call arguments, return values, callee-saved registers, and calling conventions outside the validated patterns are not inferred.
5. **Control-flow structuring:** `if`, loops, switch-like dispatch, early returns, and irreducible control flow are not reconstructed; validated branch shapes are reported as descriptors only.
6. **Type inference:** operation widths, sign-extension, debug metadata, and data-layout evidence are combined where they are unambiguous.
7. **Differential validation:** validation is evidence-based per reconstructed region; no execution of recovered code is implied.
8. **Architecture backends:** instruction lifters and ABI descriptions are x86-64 specific.

## Fundamental limit

Optimisation can erase distinctions that were present in source code. Inlining, constant propagation, dead-code elimination, loop transformations, register allocation, and link-time optimisation can remove or merge original constructs. The original language and source identifiers are not generally encoded in machine code. Consequently, recovery aims for a readable, behavior-oriented reconstruction.


## Conditional predicate provenance (Next62)

The per-flag reaching-definition replay inspects each direct conditional jump before applying that instruction's effects. A predicate is attributed to `CMP` or `TEST` only when every flag bit required by the jump has the same concrete reaching definition and that definition is the corresponding instruction. Flag-Phi inputs are counted separately; missing, clobbered, mixed-origin, and unsupported producers remain unresolved. This is provenance analysis, not a reconstructed source-level comparison: the pass does not emit `if` statements or infer operand expressions. A separate post-dominator pass reports common joins and simple diamond candidates, and creates temporary `RecoveryIfRegion` descriptors for the narrow supported shape. These descriptors preserve taken/fall-through orientation and known Jcc/inverse pairs; they are analysis records and do not by themselves emit source-level branches.

## CMP/Jcc relation classification (Next67)

When a conditional jump's required flags are all traced to one concrete `CMP`, the analyzer classifies the Jcc mnemonic into an equality, signed-order, unsigned-order, overflow/sign, or parity relation family. The classifier respects the Intel-syntax `CMP destination, source` convention: the machine comparison computes destination minus source. The classification is intentionally a relation-family tag, not yet an operand-level predicate AST: it does not infer signed source types, rewrite operands into Paxsy expressions, or emit source code. Unsupported condition aliases remain counted as unclassified rather than guessed. `TEST`-derived predicates retain their separate provenance category because their semantics are bit-mask tests, not ordinary two-operand comparisons.


## Typed branch predicate operands (Next68)

When a conditional branch's required RFLAGS bits all reach the same concrete `CMP` or `TEST` instruction, the analyzer follows that producer instruction and parses its two explicit Intel-syntax operands with the existing typed-operand parser. For `CMP`, operand zero is retained as the destination/left operand and operand one as the source/right operand, matching Intel's destination-first subtraction semantics. `TEST` operands are retained in the same order; their source-level meaning remains a bit-mask predicate rather than an ordinary comparison. The analysis reports how many CMP and TEST predicates have two recognized typed operands and how many traced predicates have incomplete operand information. Simple diamond records retain the branch and producer instruction indices, relation-family code, and typed operand records for later control-flow reconstruction. This stage deliberately does not infer source-language signed types, create a full boolean expression tree, or emit `if` statements; unsupported or unknown operand forms remain unresolved.

## Bounded stack-slot recovery (Next71–Next72)

The straight-line lifter validates the storage region before accepting an RBP-relative local. A single explicit `sub rsp, size` reserves at most 1 MiB; recovered slots must be negative, naturally aligned to their access width, and fully inside that allocation. For leaf functions that do not adjust `rsp`, the lifter accepts only the 128-byte System V red zone. Positive RBP offsets, out-of-frame accesses, repeated or unbalanced stack adjustments, overlapping slots, and unsupported widths remain unsupported.

Next72 extends the local-slot model from QWORD to DWORD accesses. A DWORD store/load is represented using zero-extension to the 64-bit expression model, and 32-bit arithmetic applies a `0xffffffff` mask to preserve machine wraparound. This is a machine-level unsigned interpretation, not signed-type inference: the lifter does not claim to recover whether an original C `int` was signed or unsigned. Narrow signed values, sign-extending loads, and ambiguous mixed-width aliases remain outside this rule.

Next73 extends read-modify-write handling for fixed stack slots. In addition to `add`/`sub`, the lifter translates memory-destination `and`, `or`, `xor`, logical/arithmetic shifts, and `inc`/`dec` when the instruction width matches the already initialized slot. DWORD results are masked after every operation to preserve 32-bit wraparound and zero-extension. Unsupported addressing modes and width changes still reject the whole function. `imul` remains register-destination only, as required by the x86 instruction encoding; it is not accepted as a memory-destination operation.

Regression coverage exercises the implicit red zone, an explicit frame allocation forced with `-mno-red-zone`, a volatile unsigned 32-bit local, and a hand-written DWORD stack slot updated with OR/XOR/shift/INC. The recovered source is checked by the Paxsy frontend; the test does not claim broader ABI or signedness reconstruction.

## Signed 32-bit stack values

The conservative source lifter recognizes `movsxd`/`movslq` when the source is either a previously initialized, aligned `DWORD PTR [rbp-offset]` slot inside the validated frame (or supported red-zone window), or a tracked 32-bit register. It emits an explicit signed reinterpretation and widening:

```px
((value as Int32) as Int64)
```

This is distinct from a plain 32-bit `mov`, whose recovered value is treated as a zero-extended unsigned bit pattern and masked to `0xffffffff`. The lifter does not infer arbitrary signedness from a 32-bit store; the sign-extension instruction is the evidence for the signed interpretation. Unknown slot widths, uninitialized slots, out-of-frame offsets, or unsupported source operands cause the function to be omitted rather than guessed.

## Structured branch-return subsets (Next77–Next79)

The source emitter recognizes a small set of fully checked two-arm branch shapes. Next77 added a single `test reg, reg` immediately followed by `je`/`jz` or `jne`/`jnz`, with both the taken and fall-through paths containing exactly `mov eax, immediate; ret`. The tested register must be one of the six integer argument registers in the x86-64 System V ABI. For a 32-bit TEST, the source parameter is masked to `0xffffffff` before the zero comparison, preserving the tested register's width.

Next78 adds one `cmp argument-register, immediate` followed immediately by a supported conditional jump and the same two immediate-return arms. The compared register must be a System V integer argument register; the right operand must be a signed 32-bit immediate, matching the sign-extended immediate encoding used by x86-64 CMP. Equality/inequality, signed 32-bit ordering, and unsigned 32-bit ordering are mapped separately. Signed 32-bit predicates explicitly cast the masked low 32 bits to `Int32`; unsigned predicates compare the masked non-negative `Int64` value. For 64-bit operands, only equality/inequality is emitted by the constant-return rule; unsigned 64-bit ordering remains deferred.

Next79 adds a second CMP/Jcc rule for a computed 64-bit return on each arm. The comparison must be the first instruction, the conditional jump the second, and the left operand must be one of the six System V integer argument registers in its 64-bit form. The immediate must fit the sign-extended 32-bit CMP encoding. Each arm must begin with `mov rax, <same compared argument>` and may then contain only immediate `imul rax, rax, imm`, `add rax, imm`, or `sub rax, imm`, followed by `ret`. Each arithmetic immediate must fit signed 32-bit range, matching x86-64's sign-extended immediate encodings. The taken arm becomes the `then` expression and the fall-through arm becomes `else`; each operation is emitted as a Paxsy arithmetic expression. Paxsy integer arithmetic is defined to wrap at the integer width, matching the x86-64 low-64-bit result for this subset. The regression includes a `LLONG_MAX` input to exercise multiplication wraparound.

All three rules validate the instruction layout, ABI argument, branch target, arm boundaries, operands, and return terminators before writing source. End-to-end regressions assemble representative TEST and CMP functions, compare original and recovered program output, and run `paxsy check`, `build`, and `run` on the recovered project. The computed-arm rule does not support 32-bit arithmetic, arbitrary source registers, memory operands, side effects, multiple branches, common continuation blocks, Phi merges, nested conditions, extra jumps, loops, or general CFG region trees. A mismatch declines the structured rule and falls back to the straight-line lifter; if that also cannot translate the function completely, the function is omitted.
