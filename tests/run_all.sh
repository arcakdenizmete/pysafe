#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
"$ROOT/tests/run_tests.sh"
"$ROOT/tests/test_venv_pip.sh"
"$ROOT/tests/test_ffi.sh"
"$ROOT/tests/test_cpyext.sh"
"$ROOT/tests/test_stdlib_v042.sh"
echo "============================================================"
echo "ALL PYSAFEVM VERIFICATION SUITES PASSED 100%!"
echo "============================================================"
