#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
REL="$ROOT/build-release/pysafe"
SAN="$ROOT/build-san/pysafe"

echo "=== 1. Compile custom C shared library /tmp/libfastmath.so ==="
cat > /tmp/fastmath.c <<'C'
#include <math.h>
#include <stdio.h>

int add_i32(int a, int b) { return a + b; }
double hyp(double a, double b) { return sqrt(a * a + b * b); }
void inc_ptr(int* p) { if (p) (*p)++; }
void fill_greeting(char* buf, const char* name) { snprintf(buf, 64, "Hello from .so, %s!", name); }
const char* version_str(void) { return "fastmath-1.0"; }
C
/usr/bin/gcc -shared -fPIC -O2 /tmp/fastmath.c -lm -o /tmp/libfastmath.so

echo "=== 2. Compare ctypes FFI output: CPython 3.14 vs PySafeVM (Release) ==="
python3 "$ROOT/tests/test_ffi.py" > /tmp/ffi_cp.txt
"$REL" "$ROOT/tests/test_ffi.py" > /tmp/ffi_ps.txt
diff -u /tmp/ffi_cp.txt /tmp/ffi_ps.txt
echo "PASS: ctypes FFI matches CPython 3.14 byte-for-byte!"

echo "=== 3. Direct 'import fastmath' loading /tmp/libfastmath.so via FFI ==="
OUT="$(PYTHONPATH=/tmp "$REL" -c "import fastmath; print('direct_so:', fastmath.add_i32(100, 23))")"
test "$OUT" = "direct_so: 123"
echo "PASS: Direct .so import works: $OUT"

echo "=== 4. Compile FFI script to standalone native ELF (--emit-elf) ==="
"$REL" --emit-elf "$ROOT/tests/test_ffi.py" -o /tmp/ffi_app.elf
/tmp/ffi_app.elf > /tmp/ffi_elf.txt
diff -u /tmp/ffi_cp.txt /tmp/ffi_elf.txt
echo "PASS: Standalone ELF binary with .so FFI matches CPython 3.14 byte-for-byte!"

echo "=== 5. Verify FFI under Clang ASan + UBSan + LeakSanitizer ==="
ASAN_OPTIONS=detect_leaks=1 "$SAN" "$ROOT/tests/test_ffi.py" > /tmp/ffi_san.txt
diff -u /tmp/ffi_cp.txt /tmp/ffi_san.txt
echo "PASS: ASan + UBSan + LeakSanitizer clean for FFI!"
