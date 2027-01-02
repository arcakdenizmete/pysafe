# Real CPython 3.14 C-API extension + new stdlib modules test
# Runs identically on CPython 3.14 AND PySafeVM (zero libpython!)
import _cextdemo
import contextvars
import struct
import io
import threading
import types
import errno
import cmath

print("cext_const:", _cextdemo.MAGIC, _cextdemo.TAG)
print("cext_add:", _cextdemo.add_pair(19, 23))
print("cext_sum_list:", _cextdemo.sum_list([10, 20, 30, 40]))
print("cext_dict:", _cextdemo.make_info()["status"], _cextdemo.make_info()["code"])
print("cext_fast:", round(_cextdemo.scale_fast(2.5, 4.0), 2))

try:
    _cextdemo.must_positive(-5)
except ValueError:
    print("cext_err: caught_ValueError")

# New stdlib modules
cv = contextvars.ContextVar("req_id", default=0)
tok = cv.set(99)
print("ctxvar:", cv.get())

packed = struct.pack("<ihd", 42, -7, 3.5)
print("struct:", struct.calcsize("<ihd"), struct.unpack("<ihd", packed))

sio = io.StringIO()
sio.write("hello ")
sio.write("io")
print("io:", sio.getvalue())

with threading.Lock():
    ns = types.SimpleNamespace(a=1, b="ok")
    print("ns_errno:", ns.a, ns.b, errno.ENOENT, round(cmath.phase(1 + 1j), 4))

import _mpdemo
print("pep489:", _mpdemo.PEP489_VER, _mpdemo.MODE, _mpdemo.triple(14))

import fnmatch, string, shutil, tempfile, subprocess
print("fnmatch_str:", fnmatch.fnmatch("test_1.py", "*.py"), len(string.digits), shutil.which("sh") is not None)
out = subprocess.check_output(["echo", "hi_pysafe"])
print("subproc:", out.strip() if isinstance(out, str) else out.decode().strip())

import _typedemo
dt_date, dt_delta = _typedemo.datetime_capi_check()
print("dt_capi:", dt_date.year, dt_date.month, dt_date.day, dt_delta.days, dt_delta.seconds)
ctr = _typedemo.Counter(10)
print("ctype:", _typedemo.type_ready_flags(), ctr.get(), ctr.inc(5), ctr.inc(), ctr.get())

print("CPYEXT_AND_STDLIB_ALL_OK")
