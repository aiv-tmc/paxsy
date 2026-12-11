#!/usr/bin/env python3
"""Repeat the project's full frontend check and report median wall time."""

import os
import statistics
import subprocess
import sys
import time
from pathlib import Path


def main() -> int:
    root = Path(sys.argv[1] if len(sys.argv) > 1 else ".").resolve()
    compiler = os.environ.get("PAXSY_CMD", "paxsy")
    runs = int(os.environ.get("PAXSY_BENCH_ITERATIONS", "7"))
    if not 1 <= runs <= 101:
        raise SystemExit("PAXSY_BENCH_ITERATIONS must be in 1..101")

    command = [compiler, "check", str(root)]

    def measure() -> float:
        start = time.perf_counter()
        result = subprocess.run(command, cwd=root, check=False)
        elapsed = (time.perf_counter() - start) * 1000.0
        if result.returncode:
            raise SystemExit(result.returncode)
        return elapsed

    measure()  # warm-up
    samples = [measure() for _ in range(runs)]
    print(f"frontend check median: {statistics.median(samples):.3f} ms")
    print(f"range: {min(samples):.3f}..{max(samples):.3f} ms ({runs} measured runs)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
