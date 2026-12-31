#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
REL="$ROOT/build-release/pysafe"
SAN="$ROOT/build-san/pysafe"
VENV_DIR="/tmp/pysafe_test_venv"
WHL_PATH="/tmp/demo_pkg-1.2.3-py3-none-any.whl"

rm -rf "$VENV_DIR" /tmp/pysafe_py_venv "$WHL_PATH"

echo "=== 1. Create isolated venv via 'pysafe -m venv' ==="
"$REL" -m venv "$VENV_DIR"
test -f "$VENV_DIR/pyvenv.cfg"
test -x "$VENV_DIR/bin/pysafe"
test -x "$VENV_DIR/bin/python"
test -x "$VENV_DIR/bin/pip"
test -f "$VENV_DIR/bin/activate"
echo "PASS: venv structure created cleanly!"

echo "=== 2. Verify venv isolation (system site-packages excluded) ==="
if "$VENV_DIR/bin/pysafe" -c "import anyascii" 2>/dev/null; then
    echo "FAIL: isolated venv unexpectedly saw system site-packages!"
    exit 1
fi
echo "PASS: venv is properly isolated from system site-packages!"

echo "=== 3. Build a real PEP 427 .whl wheel and install via '<venv>/bin/pip install' ==="
python3 - <<'PY'
import zipfile
with zipfile.ZipFile("/tmp/demo_pkg-1.2.3-py3-none-any.whl", "w", zipfile.ZIP_DEFLATED) as zf:
    zf.writestr("demo_pkg/__init__.py",
                '__version__ = "1.2.3"\ndef greet(who):\n    return f"Hello from wheel, {who}!"\n')
    zf.writestr("demo_pkg-1.2.3.dist-info/METADATA",
                "Metadata-Version: 2.1\nName: demo-pkg\nVersion: 1.2.3\nSummary: Pure-Python wheel test\nAuthor: PySafe\nLicense: MIT\n")
    zf.writestr("demo_pkg-1.2.3.dist-info/RECORD",
                "demo_pkg/__init__.py,,\ndemo_pkg-1.2.3.dist-info/METADATA,,\ndemo_pkg-1.2.3.dist-info/RECORD,,\n")
PY

"$VENV_DIR/bin/pip" install "$WHL_PATH"
"$VENV_DIR/bin/pip" list
"$VENV_DIR/bin/pip" freeze | grep -q "^demo-pkg==1.2.3$"
"$VENV_DIR/bin/pip" show demo-pkg | grep -q "Summary: Pure-Python wheel test"

OUT="$("$VENV_DIR/bin/pysafe" -c "import demo_pkg; print(demo_pkg.greet('PySafe'), demo_pkg.__version__)")"
test "$OUT" = "Hello from wheel, PySafe! 1.2.3"
echo "PASS: wheel extracted, imported, and executed inside venv: $OUT"

echo "=== 4. Uninstall package via '<venv>/bin/pip uninstall' ==="
"$VENV_DIR/bin/pip" uninstall -y demo-pkg
if "$VENV_DIR/bin/pysafe" -c "import demo_pkg" 2>/dev/null; then
    echo "FAIL: demo_pkg still importable after uninstall!"
    exit 1
fi
echo "PASS: pip uninstall removed all package files cleanly!"

echo "=== 5. Test 'pip install -e .' (editable install with live source reload) ==="
EDIT_DIR="/tmp/pysafe_editable_proj"
rm -rf "$EDIT_DIR"
mkdir -p "$EDIT_DIR/src/myedit"
cat > "$EDIT_DIR/pyproject.toml" <<'TOML'
[project]
name = "myedit-pkg"
version = "0.5.0"
description = "Editable install test"
TOML
cat > "$EDIT_DIR/src/myedit/__init__.py" <<'PY'
def msg():
    return "editable-v1"
PY

(cd "$EDIT_DIR" && "$VENV_DIR/bin/pip" install -e .)
OUT1="$("$VENV_DIR/bin/pysafe" -c "import myedit; print(myedit.msg())")"
test "$OUT1" = "editable-v1"

# Modify source live without reinstalling!
cat > "$EDIT_DIR/src/myedit/__init__.py" <<'PY'
def msg():
    return "editable-v2-live"
PY
OUT2="$("$VENV_DIR/bin/pysafe" -c "import myedit; print(myedit.msg())")"
test "$OUT2" = "editable-v2-live"
"$VENV_DIR/bin/pip" show myedit-pkg | grep -q "Version: 0.5.0"
"$VENV_DIR/bin/pip" uninstall -y myedit-pkg
if "$VENV_DIR/bin/pysafe" -c "import myedit" 2>/dev/null; then
    echo "FAIL: myedit still importable after uninstall!"
    exit 1
fi
echo "PASS: pip install -e . live edit + uninstall verified!"

echo "=== 6. Test 'pip install git+file:///...@tag' (Git repo with tag checkout) ==="
GIT_REPO="/tmp/pysafe_git_demo"
rm -rf "$GIT_REPO"
mkdir -p "$GIT_REPO/gitpkg"
cat > "$GIT_REPO/pyproject.toml" <<'TOML'
[project]
name = "gitpkg"
version = "1.0.0"
description = "Git repo test"
TOML
cat > "$GIT_REPO/gitpkg/__init__.py" <<'PY'
def tag_ver():
    return "from-v1"
PY
git -C "$GIT_REPO" init -q
git -C "$GIT_REPO" config user.email "test@pysafe.local"
git -C "$GIT_REPO" config user.name "PySafe Test"
git -C "$GIT_REPO" add .
git -C "$GIT_REPO" commit -q -m "v1"
git -C "$GIT_REPO" tag v1.0

cat > "$GIT_REPO/pyproject.toml" <<'TOML'
[project]
name = "gitpkg"
version = "2.0.0"
description = "Git repo test v2"
TOML
cat > "$GIT_REPO/gitpkg/__init__.py" <<'PY'
def tag_ver():
    return "from-v2-tag"
PY
git -C "$GIT_REPO" add .
git -C "$GIT_REPO" commit -q -m "v2"
git -C "$GIT_REPO" tag v2.0

"$VENV_DIR/bin/pip" install "git+file://$GIT_REPO@v2.0"
OUTG="$("$VENV_DIR/bin/pysafe" -c "import gitpkg; print(gitpkg.tag_ver())")"
test "$OUTG" = "from-v2-tag"
"$VENV_DIR/bin/pip" freeze | grep -q "^gitpkg==2.0.0$"
"$VENV_DIR/bin/pip" uninstall -y gitpkg
echo "PASS: pip install git+url@tag verified!"

echo "=== 7. Verify 'import venv', '-e .', and 'git+' under ASan + UBSan + LeakSanitizer ==="
ASAN_OPTIONS=detect_leaks=1 "$SAN" -c "import venv, pip; venv.create('/tmp/pysafe_py_venv', prompt='san-env'); print('PY_API_OK')"
test -f /tmp/pysafe_py_venv/pyvenv.cfg
ASAN_OPTIONS=detect_leaks=1 "$SAN" -m pip install --target /tmp/pysafe_py_venv/lib/python3.14/site-packages "$WHL_PATH"
ASAN_OPTIONS=detect_leaks=1 "$SAN" -m pip uninstall -y --target /tmp/pysafe_py_venv/lib/python3.14/site-packages demo-pkg
ASAN_OPTIONS=detect_leaks=1 "$SAN" -m pip install --target /tmp/pysafe_py_venv/lib/python3.14/site-packages -e "$EDIT_DIR"
ASAN_OPTIONS=detect_leaks=1 "$SAN" -m pip install --target /tmp/pysafe_py_venv/lib/python3.14/site-packages "git+file://$GIT_REPO@v1.0"
echo "PASS: ASan + UBSan + LeakSanitizer clean for venv + wheel + editable + git+!"
