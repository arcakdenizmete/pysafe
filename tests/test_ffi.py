# FFI (.so) test via standard Python ctypes — runs identically on CPython 3.14 and PySafeVM!
import ctypes

# 1. Custom C shared library (/tmp/libfastmath.so)
lib = ctypes.CDLL("/tmp/libfastmath.so")

lib.add_i32.argtypes = [ctypes.c_int, ctypes.c_int]
lib.add_i32.restype = ctypes.c_int
print("ffi_add:", lib.add_i32(19, 23))

lib.hyp.argtypes = [ctypes.c_double, ctypes.c_double]
lib.hyp.restype = ctypes.c_double
print("ffi_hyp:", round(lib.hyp(3.0, 4.0), 4))

lib.inc_ptr.argtypes = [ctypes.c_void_p]
lib.inc_ptr.restype = None
counter = ctypes.c_int(41)
lib.inc_ptr(ctypes.byref(counter))
print("ffi_byref:", counter.value)

lib.fill_greeting.argtypes = [ctypes.c_void_p, ctypes.c_char_p]
lib.fill_greeting.restype = None
buf = ctypes.create_string_buffer(64)
lib.fill_greeting(buf, b"PySafe")
print("ffi_buf:", buf.value.decode())

lib.version_str.argtypes = []
lib.version_str.restype = ctypes.c_char_p
print("ffi_str:", lib.version_str().decode())

# 2. System Linux shared libraries (libm.so.6 & libc.so.6)
libm = ctypes.CDLL("libm.so.6")
libm.sqrt.argtypes = [ctypes.c_double]
libm.sqrt.restype = ctypes.c_double
libm.pow.argtypes = [ctypes.c_double, ctypes.c_double]
libm.pow.restype = ctypes.c_double
print("libm:", round(libm.sqrt(169.0), 2), round(libm.pow(2.0, 10.0), 2))

libc = ctypes.CDLL("libc.so.6")
libc.strlen.argtypes = [ctypes.c_char_p]
libc.strlen.restype = ctypes.c_size_t
print("libc_strlen:", libc.strlen(b"Hello FFI!"))
print("FFI_CTYPES_ALL_OK")
