#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
REL="$ROOT/build-release/pysafe"
SAN="$ROOT/build-san/pysafe"

echo "=== 1. Core Test Suite (CPython vs PySafeVM Release) ==="
python3 "$ROOT/tests/test_suite.py" > /tmp/pysafe_cp1.txt
"$REL" --stats "$ROOT/tests/test_suite.py" > /tmp/pysafe_rel1.txt
diff -u /tmp/pysafe_cp1.txt /tmp/pysafe_rel1.txt
echo "PASS: Core suite matches CPython 3 byte-for-byte!"

echo "=== 2. Full Python 3 + Stdlib + Direct Pip Package Test ==="
python3 "$ROOT/tests/test_full_python.py" > /tmp/pysafe_cp2.txt
"$REL" --stats "$ROOT/tests/test_full_python.py" > /tmp/pysafe_rel2.txt
diff -u /tmp/pysafe_cp2.txt /tmp/pysafe_rel2.txt
echo "PASS: Full Python 3 + stdlib + pip (anyascii) matches CPython 3 byte-for-byte!"

echo "=== 2b. CPython 3.12-3.14 Subtle Syntax Parity Test ==="
python3 "$ROOT/tests/test_cpython_parity.py" > /tmp/pysafe_cp3.txt
"$REL" --stats "$ROOT/tests/test_cpython_parity.py" > /tmp/pysafe_rel3.txt
diff -u /tmp/pysafe_cp3.txt /tmp/pysafe_rel3.txt
echo "PASS: CPython 3.12-3.14 parity suite matches CPython 3.14 byte-for-byte!"

echo "=== 3. Bytecode Compiler Mode (.psbc) ==="
"$REL" --compile "$ROOT/tests/test_suite.py" -o /tmp/test_suite.psbc
"$REL" --stats /tmp/test_suite.psbc > /tmp/pysafe_bc.txt
diff -u /tmp/pysafe_cp1.txt /tmp/pysafe_bc.txt
echo "PASS: Precompiled .psbc bytecode matches CPython 3 byte-for-byte!"

echo "=== 4. Native Linux ELF Compiler Mode (--emit-elf) ==="
"$REL" --emit-elf "$ROOT/tests/test_full_python.py" -o /tmp/test_full.elf
file /tmp/test_full.elf
if ldd /tmp/test_full.elf | grep -qi python; then
    echo "FAIL: ELF binary unexpectedly links against libpython!"
    exit 1
fi
/tmp/test_full.elf > /tmp/pysafe_elf.txt
diff -u /tmp/pysafe_cp2.txt /tmp/pysafe_elf.txt
echo "PASS: Standalone ELF binary (zero libpython!) matches CPython 3 byte-for-byte!"

echo "=== 5. ASan + UBSan + LeakSanitizer Verification ==="
ASAN_OPTIONS=detect_leaks=1 "$SAN" --stats "$ROOT/tests/test_suite.py" > /tmp/pysafe_san1.txt
diff -u /tmp/pysafe_cp1.txt /tmp/pysafe_san1.txt
ASAN_OPTIONS=detect_leaks=1 "$SAN" --stats "$ROOT/tests/test_full_python.py" > /tmp/pysafe_san2.txt
diff -u /tmp/pysafe_cp2.txt /tmp/pysafe_san2.txt
ASAN_OPTIONS=detect_leaks=1 "$SAN" --stats "$ROOT/tests/test_cpython_parity.py" > /tmp/pysafe_san3.txt
diff -u /tmp/pysafe_cp3.txt /tmp/pysafe_san3.txt
echo "PASS: ASan + UBSan + LeakSanitizer clean on ALL suites!"
