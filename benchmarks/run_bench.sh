#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BIN="$ROOT/build-release/pysafe"

for bench in bench_loop.py bench_fib.py bench_sieve.py bench_mandelbrot.py; do
    echo "------------------------------------------------------------"
    echo "Benchmark: $bench"
    echo -n "  CPython 3.14     : "
    python3 "$ROOT/benchmarks/$bench"
    echo -n "  PySafeVM (VM)    : "
    "$BIN" "$ROOT/benchmarks/$bench"
    "$BIN" --emit-elf "$ROOT/benchmarks/$bench" -o "/tmp/${bench%.py}.elf" > /dev/null
    echo -n "  PySafeVM (ELF)   : "
    "/tmp/${bench%.py}.elf"
done
echo "------------------------------------------------------------"
