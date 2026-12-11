#!/usr/bin/env python3
"""Reproducible full-project Paxsy compile/optimizer benchmark.

Runs the exact same source corpus with maximum optimization and with an
internal no-optimization reference build, checks identical program output,
and reports median wall/phase/pass times plus executable size. The benchmark
uses public optimisation level 3; the reference mode is reserved for
correctness and performance comparison.
"""

from __future__ import annotations

import argparse
import os
import re
import shutil
import statistics
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PROJECT = ROOT / "benches" / "full_language"
PHASES = (
    "source loading", "lexing", "parsing", "semantics", "lowering",
    "HIR typing", "optimization", "code generation",
)
PASSES = (
    "CFG", "propagation", "GVN", "fold", "strength", "dead-store",
    "DCE", "simplify", "SROA",
)


def invoke(command: list[str], *, cwd: Path, check: bool = True) -> subprocess.CompletedProcess[str]:
    result = subprocess.run(command, cwd=cwd, text=True, capture_output=True)
    if check and result.returncode:
        sys.stderr.write(result.stdout)
        sys.stderr.write(result.stderr)
        raise SystemExit(result.returncode)
    return result


def set_optimization(config: Path) -> None:
    text = config.read_text()
    updated, count = re.subn(r"(?m)^optimization\s*=\s*\d+\s*$",
                             "optimization = 3", text, count=1)
    if count != 1:
        raise RuntimeError(f"could not update build.optimization in {config}")
    config.write_text(updated)


def parse_profile(stderr: str) -> tuple[dict[str, float], dict[str, tuple[float, int, int]]]:
    phases: dict[str, float] = {}
    passes: dict[str, tuple[float, int, int]] = {}
    for line in stderr.splitlines():
        for name in PHASES:
            match = re.match(rf"\s*{re.escape(name)}\s*:\s*([0-9.]+)\s*ms", line)
            if match:
                phases[name] = float(match.group(1))
        for name in PASSES:
            match = re.match(rf"\s*{re.escape(name)}\s+([0-9.]+)\s+(\d+)\s+(-?\d+)\s*$", line)
            if match:
                passes[name] = (float(match.group(1)), int(match.group(2)),
                                int(match.group(3)))
    if len(phases) != len(PHASES):
        raise RuntimeError("compiler profile output is incomplete; use a compiler with per-stage profiling")
    return phases, passes


def median_dict(samples: list[dict[str, float]]) -> dict[str, float]:
    keys = samples[0].keys()
    return {key: statistics.median(sample[key] for sample in samples) for key in keys}


def median_passes(samples: list[dict[str, tuple[float, int, int]]]
                  ) -> dict[str, tuple[float, int, int]]:
    keys = samples[0].keys()
    return {
        key: (statistics.median(sample[key][0] for sample in samples),
              int(statistics.median(sample[key][1] for sample in samples)),
              int(statistics.median(sample[key][2] for sample in samples)))
        for key in keys
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--iterations", type=int, default=int(os.environ.get("PAXSY_BENCH_ITERATIONS", "5")))
    parser.add_argument("--compiler", default=os.environ.get("PAXSY_CMD", "paxsy"))
    parser.add_argument("--keep", action="store_true", help="keep temporary benchmark projects")
    args = parser.parse_args()
    if not 1 <= args.iterations <= 30:
        parser.error("--iterations must be in 1..30")
    compiler = shutil.which(args.compiler) if not Path(args.compiler).exists() else str(Path(args.compiler).resolve())
    if not compiler:
        parser.error(f"compiler not found: {args.compiler}")

    expected_output: str | None = None
    print(f"Paxsy full-language benchmark: {args.iterations} measured build(s) per mode")
    print(f"source: {PROJECT}")
    print("modes: reference (internal no-optimization), maximum (supported)\n")

    temp_root = Path(tempfile.mkdtemp(prefix="paxsy-full-bench-"))
    results = []
    try:
        for mode in ("reference", "maximum"):
            project = temp_root / mode / "project"
            project.parent.mkdir(parents=True)
            shutil.copytree(PROJECT, project)
            config = project / "full_language.toml"
            set_optimization(config)
            build_samples: list[float] = []
            phase_samples: list[dict[str, float]] = []
            pass_samples: list[dict[str, tuple[float, int, int]]] = []

            # One warm-up build is excluded from timing statistics.
            env = os.environ.copy()
            if mode == "reference":
                env["PAXSY_NO_OPT"] = "1"
            else:
                env.pop("PAXSY_NO_OPT", None)
            warmup = subprocess.run([compiler, "build", str(project), "--profile"], cwd=project,
                                    text=True, capture_output=True, env=env)
            if warmup.returncode:
                sys.stderr.write(warmup.stdout + warmup.stderr)
                raise SystemExit(warmup.returncode)

            for _ in range(args.iterations):
                start = time.perf_counter()
                build = subprocess.run([compiler, "build", str(project), "--profile"], cwd=project,
                                        text=True, capture_output=True, env=env)
                elapsed = (time.perf_counter() - start) * 1000.0
                if build.returncode:
                    sys.stderr.write(build.stdout + build.stderr)
                    raise SystemExit(build.returncode)
                phases, passes = parse_profile(build.stderr)
                build_samples.append(elapsed)
                phase_samples.append(phases)
                pass_samples.append(passes)

            binary = project / "build" / "paxsy_full_language_bench"
            if not binary.is_file():
                raise RuntimeError(f"expected executable was not produced: {binary}")
            run_samples: list[float] = []
            output = ""
            for _ in range(max(3, args.iterations)):
                run_start = time.perf_counter()
                # Direct execution excludes the compiler driver's startup cost.
                run = subprocess.run([str(binary)], cwd=project, text=True, capture_output=True)
                run_samples.append((time.perf_counter() - run_start) * 1000.0)
                if run.returncode:
                    sys.stderr.write(run.stdout + run.stderr)
                    raise SystemExit(run.returncode)
                output = run.stdout.strip()
            if expected_output is None:
                expected_output = output
            elif output != expected_output:
                raise RuntimeError(
                    f"semantic mismatch in {mode} mode:\n"
                    f"expected: {expected_output}\nactual:   {output}"
                )
            phases = median_dict(phase_samples)
            passes = median_passes(pass_samples) if pass_samples and pass_samples[0] else {}
            result = {
                "mode": mode,
                "wall_ms": statistics.median(build_samples),
                "binary_bytes": binary.stat().st_size,
                "runtime_ms": statistics.median(run_samples),
                "phases": phases,
                "passes": passes,
                "output": output,
            }
            results.append(result)
            print(f"{mode}: build median {result['wall_ms']:.3f} ms | "
                  f"runtime median {result['runtime_ms']:.3f} ms | "
                  f"binary {result['binary_bytes']:,} bytes | {output}")
            print("    phases: " + ", ".join(f"{key} {value:.3f} ms" for key, value in phases.items()))
            if passes:
                print("    passes: " + ", ".join(
                    f"{key} {value[0]:.3f} ms / {value[1]} calls / {value[2]} changes"
                    for key, value in passes.items()))
            print()

        print("Semantic check: PASS (reference and maximum optimization outputs match)")
        reference, optimized = results
        runtime_ratio = (reference["runtime_ms"] / optimized["runtime_ms"]
                         if optimized["runtime_ms"] else 0.0)
        compile_ratio = (reference["wall_ms"] / optimized["wall_ms"]
                         if optimized["wall_ms"] else 0.0)
        print(f"maximum vs reference runtime: {runtime_ratio:.3f}x (higher is faster)")
        print(f"maximum vs reference compile time: {compile_ratio:.3f}x (higher is faster)")
        print("Note: executable size is a code-quality indicator, not a substitute for runtime benchmarking.")
    finally:
        if args.keep:
            print(f"temporary projects retained at: {temp_root}")
        else:
            shutil.rmtree(temp_root, ignore_errors=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
