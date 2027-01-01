#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
PYSAFE="$ROOT/build-release/pysafe"
PYSAFE_SAN="$ROOT/build-san/pysafe"
TEST_PY="$ROOT/tests/test_stdlib_v042.py"

echo "=== v0.4.2 Stdlib & VM Parity (CPython 3.14 vs PySafeVM Release) ==="
diff -u <(python3 "$TEST_PY") <("$PYSAFE" "$TEST_PY")
echo "PASS: v0.4.2 stdlib + VM parity matches CPython 3.14 byte-for-byte!"

if [[ -x "$PYSAFE_SAN" ]]; then
    echo "=== v0.4.2 Stdlib & VM Parity under Clang ASan + UBSan + LeakSanitizer ==="
    "$PYSAFE_SAN" "$TEST_PY" > /dev/null
    echo "PASS: ASan + UBSan + LeakSanitizer clean for v0.4.2 stdlib suite!"
fi
