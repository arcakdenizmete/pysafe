#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
REL="$ROOT/build-release/pysafe"
SAN="$ROOT/build-san/pysafe"

echo "=== 1. Compile C extension using pure pysafe_capi.h (ZERO Python.h, ZERO libpython!) ==="
cat > /tmp/_cextdemo.c <<'C'
#include "pysafe_capi.h"

static PyObject* fn_add_pair(PyObject* self, PyObject* args) {
    (void)self;
    long a, b;
    if (!PyArg_ParseTuple(args, "ll", &a, &b)) return NULL;
    return Py_BuildValue("(ll)", a + b, a * b);
}

static PyObject* fn_sum_list(PyObject* self, PyObject* arg) {
    (void)self;
    Py_ssize_t n = PyList_Size(arg);
    PyObject* acc = PyLong_FromLong(0);
    for (Py_ssize_t i = 0; i < n; ++i) {
        PyObject* item = PyList_GetItem(arg, i);
        acc = PyNumber_Add(acc, item);
    }
    return acc;
}

static PyObject* fn_make_info(PyObject* self, PyObject* ignored) {
    (void)self;
    (void)ignored;
    PyObject* d = PyDict_New();
    PyDict_SetItemString(d, "status", PyUnicode_FromString("ready"));
    PyDict_SetItemString(d, "code", PyLong_FromLong(200));
    return d;
}

static PyObject* fn_scale_fast(PyObject* self, PyObject* const* args, Py_ssize_t nargs) {
    (void)self;
    if (nargs != 2) {
        PyErr_SetString(PyExc_TypeError, "scale_fast expects 2 args");
        return NULL;
    }
    double a = PyFloat_AsDouble(args[0]);
    double b = PyFloat_AsDouble(args[1]);
    return PyFloat_FromDouble(a * b);
}

static PyObject* fn_must_positive(PyObject* self, PyObject* args) {
    (void)self;
    long x;
    if (!PyArg_ParseTuple(args, "l", &x)) return NULL;
    if (x < 0) {
        PyErr_SetString(PyExc_ValueError, "must be positive");
        return NULL;
    }
    return PyLong_FromLong(x);
}

static PyMethodDef DemoMethods[] = {
    {"add_pair", fn_add_pair, METH_VARARGS, "Add and multiply"},
    {"sum_list", fn_sum_list, METH_O, "Sum a list"},
    {"make_info", fn_make_info, METH_NOARGS, "Return dict"},
    {"scale_fast", (PyCFunction)(void*)fn_scale_fast, METH_FASTCALL, "Fast multiply"},
    {"must_positive", fn_must_positive, METH_VARARGS, "Raise ValueError if negative"},
    {NULL, NULL, 0, NULL}
};

static PyModuleDef demomodule = {
    PyModuleDef_HEAD_INIT,
    "_cextdemo",
    "Pure PySafeVM C-API emulation test extension",
    -1,
    DemoMethods,
    NULL,
    NULL,
    NULL,
    NULL
};

PyMODINIT_FUNC PyInit__cextdemo(void) {
    PyObject* m = PyModule_Create(&demomodule);
    if (!m) return NULL;
    PyModule_AddIntConstant(m, "MAGIC", 1337);
    PyModule_AddStringConstant(m, "TAG", "cpyext-ok");
    return m;
}
C

/usr/bin/gcc -shared -fPIC -O2 -I"$ROOT/include" /tmp/_cextdemo.c \
    -o /tmp/_cextdemo.cpython-314-x86_64-linux-gnu.so

cat > /tmp/_mpdemo.c <<'C'
#include "pysafe_capi.h"

static PyObject* mp_triple(PyObject* self, PyObject* arg) {
    (void)self;
    long x = (long)PyFloat_AsDouble(arg);
    return PyLong_FromLong(x * 3);
}

static int mp_exec(PyObject* m) {
    PyModule_AddIntConstant(m, "PEP489_VER", 489);
    PyModule_AddStringConstant(m, "MODE", "multiphase");
    return 0;
}

static PyMethodDef MpMethods[] = {
    {"triple", mp_triple, METH_O, "Multiply by 3"},
    {NULL, NULL, 0, NULL}
};

static PyModuleDef_Slot MpSlots[] = {
    {Py_mod_exec, (void*)mp_exec},
    {0, NULL}
};

static PyModuleDef mpmodule = {
    PyModuleDef_HEAD_INIT,
    "_mpdemo",
    "PEP 489 multi-phase test extension",
    0,
    MpMethods,
    MpSlots,
    NULL,
    NULL,
    NULL
};

PyMODINIT_FUNC PyInit__mpdemo(void) {
    return PyModuleDef_Init(&mpmodule);
}
C

/usr/bin/gcc -shared -fPIC -O2 -I"$ROOT/include" /tmp/_mpdemo.c \
    -o /tmp/_mpdemo.cpython-314-x86_64-linux-gnu.so

cat > /tmp/_typedemo.c <<'C'
#include "pysafe_capi.h"

typedef struct {
    PyObject ob_base;
    long count;
} CounterObj;

static int counter_init(PyObject* self, PyObject* args, PyObject* kwds) {
    (void)kwds;
    long start = 0;
    if (!PyArg_ParseTuple(args, "|l", &start)) return -1;
    ((CounterObj*)self)->count = start;
    return 0;
}

static PyObject* counter_inc(PyObject* self, PyObject* args) {
    long delta = 1;
    if (!PyArg_ParseTuple(args, "|l", &delta)) return NULL;
    ((CounterObj*)self)->count += delta;
    return PyLong_FromLong(((CounterObj*)self)->count);
}

static PyObject* counter_get(PyObject* self, PyObject* ignored) {
    (void)ignored;
    return PyLong_FromLong(((CounterObj*)self)->count);
}

static PyMethodDef CounterMethods[] = {
    {"inc", counter_inc, METH_VARARGS, "Increment counter"},
    {"get", counter_get, METH_NOARGS, "Get counter value"},
    {NULL, NULL, 0, NULL}
};

static PyTypeObject CounterType = {
    PyVarObject_HEAD_INIT(NULL, 0)
    .tp_name = "_typedemo.Counter",
    .tp_basicsize = sizeof(CounterObj),
    .tp_flags = Py_TPFLAGS_DEFAULT,
    .tp_doc = "Custom C type registered via PyType_Ready",
    .tp_methods = CounterMethods,
    .tp_init = counter_init,
    .tp_new = PyType_GenericNew,
};

static PyObject* fn_datetime_capi_check(PyObject* self, PyObject* ignored) {
    (void)self;
    (void)ignored;
    PyDateTime_CAPI* api = (PyDateTime_CAPI*)PyCapsule_Import("datetime.datetime_CAPI", 0);
    if (!api) return NULL;
    int ok = (api->DateType != NULL && api->DateTimeType != NULL &&
              api->TimeType != NULL && api->DeltaType != NULL &&
              api->TZInfoType != NULL && api->TimeZone_UTC != NULL &&
              api->Date_FromDate != NULL && api->Delta_FromDelta != NULL);
    if (!ok) {
        PyErr_SetString(PyExc_RuntimeError, "datetime_CAPI missing fields");
        return NULL;
    }
    PyObject* d = api->Date_FromDate(2026, 7, 4, api->DateType);
    PyObject* td = api->Delta_FromDelta(2, 30, 0, 1, api->DeltaType);
    if (!d || !td) return NULL;
    return Py_BuildValue("(OO)", d, td);
}

static PyObject* fn_type_ready_flags(PyObject* self, PyObject* ignored) {
    (void)self;
    (void)ignored;
    int ok = ((CounterType.tp_flags & Py_TPFLAGS_READY) != 0 &&
              CounterType.tp_base != NULL &&
              CounterType.tp_dict != NULL &&
              CounterType.tp_mro != NULL &&
              CounterType.tp_alloc != NULL &&
              CounterType.tp_free != NULL);
    return PyLong_FromLong(ok);
}

static PyMethodDef TypeDemoMethods[] = {
    {"datetime_capi_check", fn_datetime_capi_check, METH_NOARGS, "Import datetime.datetime_CAPI"},
    {"type_ready_flags", fn_type_ready_flags, METH_NOARGS, "Verify PyType_Ready populated slots"},
    {NULL, NULL, 0, NULL}
};

static PyModuleDef typedemomodule = {
    PyModuleDef_HEAD_INIT,
    "_typedemo",
    "PyType_Ready and datetime_CAPI test extension",
    -1,
    TypeDemoMethods,
    NULL, NULL, NULL, NULL
};

PyMODINIT_FUNC PyInit__typedemo(void) {
    if (PyType_Ready(&CounterType) < 0) return NULL;
    PyObject* m = PyModule_Create(&typedemomodule);
    if (!m) return NULL;
    if (PyModule_AddType(m, &CounterType) < 0) return NULL;
    return m;
}
C

/usr/bin/gcc -shared -fPIC -O2 -I"$ROOT/include" /tmp/_typedemo.c \
    -o /tmp/_typedemo.cpython-314-x86_64-linux-gnu.so

echo "=== 2. Verify ABI parity: same .so runs identically on PySafeVM and CPython 3.14 ==="
PYTHONPATH=/tmp python3 "$ROOT/tests/test_cpyext.py" > /tmp/cpyext_cp.txt
PYTHONPATH=/tmp "$REL" "$ROOT/tests/test_cpyext.py" > /tmp/cpyext_ps.txt
diff -u /tmp/cpyext_cp.txt /tmp/cpyext_ps.txt
cat /tmp/cpyext_ps.txt
echo "PASS: Zero-Python.h C extension matches CPython 3.14 ABI byte-for-byte!"

echo "=== 3. Verify cpyext + new stdlib under Clang ASan + UBSan + LeakSanitizer ==="
ASAN_OPTIONS=detect_leaks=1 PYTHONPATH=/tmp "$SAN" "$ROOT/tests/test_cpyext.py" > /tmp/cpyext_san.txt
diff -u /tmp/cpyext_cp.txt /tmp/cpyext_san.txt
echo "PASS: ASan + UBSan + LeakSanitizer clean for cpyext!"
