# Paxsy benchmarks

## Full-language compiler benchmark

`full_language/` is the shared deterministic workload that anchors compiler performance work. It is one multi-source project with 96 generated arithmetic/control-flow functions plus hand-written feature probes. The project exercises:

- source modules, imports, generic function specialisation, static function values;
- functions, calls, integer and floating-point types, casts and formatted strings;
- structs, enums, unions, tuples, fixed arrays, slices/views, pointers and field/index access;
- arithmetic, bitwise operations, comparisons, branches, `match`, `while`, `do/while`, range loops and collection iteration;
- `try`/`catch`, `defer`, inline assembly, and static type and function declarations;
- repeated expression trees, dead scalar values, branch merges and loop-carried values for optimizer stress.

The harness covers exactly the construct set the compiler accepts end to end; constructs outside that set (anonymous closures and the specification's compile-time existence-check forms) are excluded rather than silently claimed as coverage.

Run:

```sh
make bench-full
PAXSY_CMD=./paxsy python3 benches/bench_full_language.py --iterations 7
```

The script builds the exact same project in temporary copies using an internal no-optimisation reference and the compiler's only supported maximum-optimisation mode. It compares program output and reports median compile wall time, per-stage and per-optimizer-pass profile, direct executable runtime, and binary size. A semantic mismatch is a hard failure. Use `--keep` to retain the generated temporary projects.

The `full_language` project also includes `scope_lookup_stress`, a function with 512 local bindings read in reverse declaration order. It stresses lowering name lookup and long-expression GVN traversal. The benchmark compares reference and maximum-optimisation builds of the exact same project and checks their observable output before reporting stage/pass timings.
