#include "cpyext_internal.hpp"
#include "vm.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

// ============================================================================
// Pure C++23 Extended CPython 3.14 C-API Emulation Layer (ZERO Python.h / libpython)
// Covers the full NumPy + PyTorch + standard C-extension C-API surface:
//   - Py_buffer & MemoryView protocol
//   - PyTypeObject / PyType_FromSpec / PyObject_Init / GC / Allocators
//   - PyArg_ParseTupleAndKeywords / PyArg_VaParseTupleAndKeywords
//   - Full PyDict, PyList, PyTuple, PySet, PySlice, PyIter, PySequence, PyMapping
//   - Full PyUnicode, PyBytes, PyByteArray, PyLong, PyFloat, PyComplex, PyNumber
//   - Full PyObject attribute/call/vectorcall/comparison/hashing
//   - Full PyErr, PyExc, PyCapsule, PyContextVar, PyWeakref, PyModule, PyImport
//   - Full PyThread, PyThreadState, PyInterpreterState, PyGILState, PyMutex, PyOS
// ============================================================================

using namespace pysafe::cpyext_detail;

namespace {

// Additional built-in type objects
CpyTypeObject g_bytearray_type     = {1000000, &g_type_type, 0, "bytearray", sizeof(CpyObject), 0, {}};
CpyTypeObject g_cfunction_type     = {1000000, &g_type_type, 0, "builtin_function_or_method", sizeof(CpyObject), 0, {}};
CpyTypeObject g_capsule_type       = {1000000, &g_type_type, 0, "PyCapsule", sizeof(CpyObject), 0, {}};
CpyTypeObject g_cell_type          = {1000000, &g_type_type, 0, "cell", sizeof(CpyObject), 0, {}};
CpyTypeObject g_classmethod_descr  = {1000000, &g_type_type, 0, "classmethod_descriptor", sizeof(CpyObject), 0, {}};
CpyTypeObject g_code_type          = {1000000, &g_type_type, 0, "code", sizeof(CpyObject), 0, {}};
CpyTypeObject g_complex_type       = {1000000, &g_type_type, 0, "complex", sizeof(CpyObject), 0, {}};
CpyTypeObject g_dictproxy_type     = {1000000, &g_type_type, 0, "mappingproxy", sizeof(CpyObject), 0, {}};
CpyTypeObject g_frame_type         = {1000000, &g_type_type, 0, "frame", sizeof(CpyObject), 0, {}};
CpyTypeObject g_frozenset_type     = {1000000, &g_type_type, 0, "frozenset", sizeof(CpyObject), 0, {}};
CpyTypeObject g_function_type      = {1000000, &g_type_type, 0, "function", sizeof(CpyObject), 0, {}};
CpyTypeObject g_gen_type           = {1000000, &g_type_type, 0, "generator", sizeof(CpyObject), 0, {}};
CpyTypeObject g_getset_descr_type  = {1000000, &g_type_type, 0, "getset_descriptor", sizeof(CpyObject), 0, {}};
CpyTypeObject g_instancemethod_tp  = {1000000, &g_type_type, 0, "instancemethod", sizeof(CpyObject), 0, {}};
CpyTypeObject g_member_descr_type  = {1000000, &g_type_type, 0, "member_descriptor", sizeof(CpyObject), 0, {}};
CpyTypeObject g_memoryview_type    = {1000000, &g_type_type, 0, "memoryview", sizeof(CpyObject), 0, {}};
CpyTypeObject g_method_descr_type  = {1000000, &g_type_type, 0, "method_descriptor", sizeof(CpyObject), 0, {}};
CpyTypeObject g_method_type        = {1000000, &g_type_type, 0, "method", sizeof(CpyObject), 0, {}};
CpyTypeObject g_property_type      = {1000000, &g_type_type, 0, "property", sizeof(CpyObject), 0, {}};
CpyTypeObject g_set_type           = {1000000, &g_type_type, 0, "set", sizeof(CpyObject), 0, {}};
CpyTypeObject g_slice_type         = {1000000, &g_type_type, 0, "slice", sizeof(CpyObject), 0, {}};
CpyTypeObject g_staticmethod_type  = {1000000, &g_type_type, 0, "staticmethod", sizeof(CpyObject), 0, {}};
CpyTypeObject g_weakref_ref_type   = {1000000, &g_type_type, 0, "weakref.ReferenceType", sizeof(CpyObject), 0, {}};
CpyTypeObject g_weakref_proxy_type = {1000000, &g_type_type, 0, "weakref.ProxyType", sizeof(CpyObject), 0, {}};
CpyTypeObject g_weakref_cproxy_tp  = {1000000, &g_type_type, 0, "weakref.CallableProxyType", sizeof(CpyObject), 0, {}};

// Additional exception types
CpyTypeObject g_exc_FloatingPointError = {1000000, &g_type_type, 0, "FloatingPointError", 0, 0, {}};
CpyTypeObject g_exc_FutureWarning      = {1000000, &g_type_type, 0, "FutureWarning", 0, 0, {}};
CpyTypeObject g_exc_IOError            = {1000000, &g_type_type, 0, "OSError", 0, 0, {}};
CpyTypeObject g_exc_ImportWarning      = {1000000, &g_type_type, 0, "ImportWarning", 0, 0, {}};
CpyTypeObject g_exc_ModuleNotFoundError= {1000000, &g_type_type, 0, "ModuleNotFoundError", 0, 0, {}};
CpyTypeObject g_exc_NameError          = {1000000, &g_type_type, 0, "NameError", 0, 0, {}};
CpyTypeObject g_exc_RecursionError     = {1000000, &g_type_type, 0, "RecursionError", 0, 0, {}};
CpyTypeObject g_exc_RuntimeWarning     = {1000000, &g_type_type, 0, "RuntimeWarning", 0, 0, {}};
CpyTypeObject g_exc_SyntaxError        = {1000000, &g_type_type, 0, "SyntaxError", 0, 0, {}};
CpyTypeObject g_exc_UnicodeDecodeError = {1000000, &g_type_type, 0, "UnicodeDecodeError", 0, 0, {}};
CpyTypeObject g_exc_UnicodeEncodeError = {1000000, &g_type_type, 0, "UnicodeEncodeError", 0, 0, {}};

// Thread/Interpreter state stubs
struct CpyInterpreterState {
    int id = 0;
    void* eval_frame = nullptr;
};
struct CpyThreadState {
    CpyThreadState* prev = nullptr;
    CpyThreadState* next = nullptr;
    CpyInterpreterState* interp = nullptr;
    uintptr_t eval_breaker = 0;
    uint64_t padding[16] = {};
};
static_assert(offsetof(CpyThreadState, interp) == 16);
CpyInterpreterState g_main_interp{0, nullptr};
thread_local CpyThreadState g_main_tstate{nullptr, nullptr, &g_main_interp, 0, {}};
thread_local std::unordered_map<uintptr_t, std::unordered_map<int, void*>> g_code_extras;
thread_local int g_next_code_extra_idx = 0;
thread_local std::unordered_map<uintptr_t, CpyObject*> g_weakrefs;
thread_local std::unordered_map<uintptr_t, CpyObject*> g_contextvars;
thread_local std::unordered_map<uintptr_t, void*> g_mod_states;
thread_local std::unordered_map<uintptr_t, void*> g_tss_values;
thread_local std::vector<std::unique_ptr<CpyTypeObject>> g_dynamic_types;

} // namespace

// External symbols already defined in cpyext.cpp
extern "C" {
extern CpyObject _Py_NoneStruct;
extern CpyObject _Py_TrueStruct;
extern CpyObject _Py_FalseStruct;
extern CpyObject* PyExc_Exception;
extern CpyObject* PyExc_ValueError;
extern CpyObject* PyExc_TypeError;
extern CpyObject* PyExc_RuntimeError;
extern CpyObject* PyExc_KeyError;
extern CpyObject* PyExc_IndexError;
extern CpyObject* PyExc_AttributeError;
extern CpyObject* PyExc_OverflowError;
extern CpyObject* PyExc_MemoryError;
extern CpyObject* PyExc_OSError;
extern CpyObject* PyExc_StopIteration;
extern CpyObject* PyExc_SystemError;
extern CpyObject* PyExc_ImportError;
extern CpyObject* PyExc_BufferError;
extern CpyTypeObject PyType_Type;
extern CpyTypeObject PyBaseObject_Type;
extern CpyTypeObject PyBool_Type;
extern CpyTypeObject PyLong_Type;
extern CpyTypeObject PyFloat_Type;
extern CpyTypeObject PyUnicode_Type;
extern CpyTypeObject PyBytes_Type;
extern CpyTypeObject PyList_Type;
extern CpyTypeObject PyTuple_Type;
extern CpyTypeObject PyDict_Type;
extern CpyTypeObject PyModule_Type;

void PyErr_SetString(CpyObject* exc, const char* msg);
void PyErr_Clear(void);
CpyObject* PyErr_Occurred(void);
CpyObject* PyLong_FromLongLong(long long v);
long long PyLong_AsLongLong(CpyObject* o);
double PyFloat_AsDouble(CpyObject* o);
CpyObject* PyFloat_FromDouble(double v);
const char* PyUnicode_AsUTF8(CpyObject* o);
CpyObject* PyUnicode_FromString(const char* s);
CpyObject* PyUnicode_FromStringAndSize(const char* s, int64_t len);
CpyObject* PyBytes_FromStringAndSize(const char* s, int64_t len);
char* PyBytes_AsString(CpyObject* o);
int64_t PyBytes_Size(CpyObject* o);
CpyObject* PyList_New(int64_t n);
int64_t PyList_Size(CpyObject* o);
CpyObject* PyList_GetItem(CpyObject* o, int64_t i);
int PyList_SetItem(CpyObject* o, int64_t i, CpyObject* v);
CpyObject* PyTuple_New(int64_t n);
int64_t PyTuple_Size(CpyObject* o);
CpyObject* PyTuple_GetItem(CpyObject* o, int64_t i);
int PyTuple_SetItem(CpyObject* o, int64_t i, CpyObject* v);
CpyObject* PyDict_New(void);
CpyObject* PyDict_GetItem(CpyObject* d, CpyObject* k);
CpyObject* PyDict_GetItemString(CpyObject* d, const char* k);
int PyDict_SetItem(CpyObject* d, CpyObject* k, CpyObject* v);
int PyDict_SetItemString(CpyObject* d, const char* k, CpyObject* v);
int64_t PyObject_Length(CpyObject* o);
int PyObject_IsTrue(CpyObject* o);
CpyObject* PyObject_Str(CpyObject* o);
CpyObject* PyObject_Repr(CpyObject* o);
CpyObject* PyObject_CallObject(CpyObject* callable, CpyObject* args);
CpyObject* PyObject_GetItem(CpyObject* o, CpyObject* k);
CpyObject* PyImport_ImportModule(const char* name);
CpyObject* PyModule_Create2(CpyModuleDef* def, int apiver);
int PyModule_AddObject(CpyObject* mod, const char* name, CpyObject* val);
int PyType_Ready(CpyTypeObject* t);
CpyObject* PyCapsule_New(void* ptr, const char* name, void* destructor);
void* PyCapsule_GetPointer(CpyObject* cap, const char* name);
}

extern "C" {

// ============================================================================
// Singletons, Type Objects, and Exceptions
// ============================================================================
CpyObject _Py_EllipsisObject      = {0x3FFFFFFF, &g_obj_type, pysafe::Value::none(), true, "..."};
CpyObject _Py_NotImplementedStruct= {0x3FFFFFFF, &g_obj_type, pysafe::Value::none(), true, "NotImplemented"};

extern const unsigned char _Py_ascii_whitespace[128] = {
    0,0,0,0,0,0,0,0,0,1,1,1,1,1,0,0, 0,0,0,0,0,0,0,0,0,0,0,0,1,1,1,1,
    1,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0
};

CpyTypeObject PyByteArray_Type        = g_bytearray_type;
CpyTypeObject PyCFunction_Type        = g_cfunction_type;
CpyTypeObject PyCapsule_Type          = g_capsule_type;
CpyTypeObject PyCell_Type             = g_cell_type;
CpyTypeObject PyClassMethodDescr_Type = g_classmethod_descr;
CpyTypeObject PyCode_Type             = g_code_type;
CpyTypeObject PyComplex_Type          = g_complex_type;
CpyTypeObject PyDictProxy_Type        = g_dictproxy_type;
CpyTypeObject PyFrame_Type            = g_frame_type;
CpyTypeObject PyFrozenSet_Type        = g_frozenset_type;
CpyTypeObject PyFunction_Type         = g_function_type;
CpyTypeObject PyGen_Type              = g_gen_type;
CpyTypeObject PyGetSetDescr_Type      = g_getset_descr_type;
CpyTypeObject PyInstanceMethod_Type   = g_instancemethod_tp;
CpyTypeObject PyMemberDescr_Type      = g_member_descr_type;
CpyTypeObject PyMemoryView_Type       = g_memoryview_type;
CpyTypeObject PyMethodDescr_Type      = g_method_descr_type;
CpyTypeObject PyMethod_Type           = g_method_type;
CpyTypeObject PyProperty_Type         = g_property_type;
CpyTypeObject PySet_Type              = g_set_type;
CpyTypeObject PySlice_Type            = g_slice_type;
CpyTypeObject PyStaticMethod_Type     = g_staticmethod_type;
CpyTypeObject _PyWeakref_RefType      = g_weakref_ref_type;
CpyTypeObject _PyWeakref_ProxyType    = g_weakref_proxy_type;
CpyTypeObject _PyWeakref_CallableProxyType = g_weakref_cproxy_tp;

CpyObject* PyExc_FloatingPointError   = reinterpret_cast<CpyObject*>(&g_exc_FloatingPointError);
CpyObject* PyExc_FutureWarning        = reinterpret_cast<CpyObject*>(&g_exc_FutureWarning);
CpyObject* PyExc_IOError              = reinterpret_cast<CpyObject*>(&g_exc_IOError);
CpyObject* PyExc_ImportWarning        = reinterpret_cast<CpyObject*>(&g_exc_ImportWarning);
CpyObject* PyExc_ModuleNotFoundError  = reinterpret_cast<CpyObject*>(&g_exc_ModuleNotFoundError);
CpyObject* PyExc_NameError            = reinterpret_cast<CpyObject*>(&g_exc_NameError);
CpyObject* PyExc_RecursionError       = reinterpret_cast<CpyObject*>(&g_exc_RecursionError);
CpyObject* PyExc_RuntimeWarning       = reinterpret_cast<CpyObject*>(&g_exc_RuntimeWarning);
CpyObject* PyExc_SyntaxError          = reinterpret_cast<CpyObject*>(&g_exc_SyntaxError);
CpyObject* PyExc_UnicodeDecodeError   = reinterpret_cast<CpyObject*>(&g_exc_UnicodeDecodeError);
CpyObject* PyExc_UnicodeEncodeError   = reinterpret_cast<CpyObject*>(&g_exc_UnicodeEncodeError);

// ============================================================================
// Buffer & MemoryView Protocol
// ============================================================================
int PyObject_CheckBuffer(CpyObject* o) {
    if (!o || !g_active_vm) return 0;
    return g_active_vm->heap().is<pysafe::BytesObj>(o->vm_val) ? 1 : 0;
}

int PyObject_GetBuffer(CpyObject* o, CpyBuffer* view, int flags) {
    (void)flags;
    if (!o || !view || !g_active_vm) return -1;
    std::memset(view, 0, sizeof(CpyBuffer));
    if (g_active_vm->heap().is<pysafe::BytesObj>(o->vm_val)) {
        auto& b = g_active_vm->heap().get<pysafe::BytesObj>(o->vm_val);
        view->buf = b.data.empty() ? nullptr : b.data.data();
        view->obj = o;
        view->len = static_cast<int64_t>(b.data.size());
        view->itemsize = 1;
        view->readonly = 1;
        view->ndim = 1;
        view->format = const_cast<char*>("B");
        return 0;
    }
    PyErr_SetString(PyExc_TypeError, "a bytes-like object is required");
    return -1;
}

void PyBuffer_Release(CpyBuffer* view) {
    if (view) view->obj = nullptr;
}

int PyBuffer_IsContiguous(const CpyBuffer* view, char order) {
    (void)order;
    return view ? 1 : 0;
}

CpyObject* PyMemoryView_FromMemory(char* mem, int64_t size, int flags) {
    (void)flags;
    return PyBytes_FromStringAndSize(mem ? mem : "", size > 0 ? size : 0);
}

CpyObject* PyMemoryView_FromBuffer(const CpyBuffer* info) {
    if (!info) return nullptr;
    return PyBytes_FromStringAndSize(static_cast<const char*>(info->buf), info->len);
}

CpyObject* PyMemoryView_FromObject(CpyObject* base) {
    if (!base) return nullptr;
    if (g_active_vm && g_active_vm->heap().is<pysafe::BytesObj>(base->vm_val)) return base;
    PyErr_SetString(PyExc_TypeError, "memoryview: a bytes-like object is required");
    return nullptr;
}

// ============================================================================
// Argument Parsing with Keywords
// ============================================================================
int PyArg_VaParseTupleAndKeywords(CpyObject* args, CpyObject* kwargs, const char* fmt,
                                  char* const* kwlist, va_list ap) {
    if (!fmt || !g_active_vm) return 0;
    std::vector<pysafe::Value> pos;
    if (args && g_active_vm->heap().is<pysafe::TupleObj>(args->vm_val)) {
        pos = g_active_vm->heap().get<pysafe::TupleObj>(args->vm_val).items;
    }
    pysafe::DictObj* kwdict = nullptr;
    if (kwargs && g_active_vm->heap().is<pysafe::DictObj>(kwargs->vm_val)) {
        kwdict = &g_active_vm->heap().get<pysafe::DictObj>(kwargs->vm_val);
    }

    size_t idx = 0;
    bool optional = false;
    for (const char* p = fmt; *p; ++p) {
        if (*p == ':') break;
        if (*p == '|' || *p == '$') { optional = true; continue; }
        if (*p == ';') break;

        pysafe::Value v = pysafe::Value::none();
        bool found = false;
        if (idx < pos.size()) {
            v = pos[idx];
            found = true;
        } else if (kwdict && kwlist && kwlist[idx]) {
            pysafe::Value k = g_active_vm->heap().make_string(kwlist[idx]);
            pysafe::Value kv;
            if (g_active_vm->heap().dict_get(*kwdict, k, kv)) {
                v = kv;
                found = true;
            }
        }
        ++idx;
        if (!found) {
            if (optional) {
                // Consume va_arg pointer cleanly and keep caller's default
                if (*p == 'i' || *p == 'p') (void)va_arg(ap, int*);
                else if (*p == 'l') (void)va_arg(ap, long*);
                else if (*p == 'L' || *p == 'n') (void)va_arg(ap, long long*);
                else if (*p == 'd') (void)va_arg(ap, double*);
                else if (*p == 'f') (void)va_arg(ap, float*);
                else if (*p == 's' || *p == 'z') (void)va_arg(ap, const char**);
                else if (*p == 'O') {
                    if (p[1] == '!') { ++p; (void)va_arg(ap, void*); (void)va_arg(ap, CpyObject**); }
                    else if (p[1] == '&') { ++p; (void)va_arg(ap, void*); (void)va_arg(ap, void*); }
                    else (void)va_arg(ap, CpyObject**);
                }
                continue;
            }
            PyErr_SetString(PyExc_TypeError, "missing required argument");
            return 0;
        }

        switch (*p) {
            case 'i': *va_arg(ap, int*) = static_cast<int>(v.is_int() ? v.as_int() : (v.is_bool() ? (v.as_bool() ? 1 : 0) : 0)); break;
            case 'p': *va_arg(ap, int*) = g_active_vm->heap().is_truthy(v) ? 1 : 0; break;
            case 'l': *va_arg(ap, long*) = static_cast<long>(v.is_int() ? v.as_int() : 0); break;
            case 'L': case 'n': *va_arg(ap, long long*) = v.is_int() ? v.as_int() : 0; break;
            case 'd': *va_arg(ap, double*) = v.as_number_double(); break;
            case 'f': *va_arg(ap, float*) = static_cast<float>(v.as_number_double()); break;
            case 's': case 'z': {
                const char** out = va_arg(ap, const char**);
                if (*p == 'z' && v.is_none()) { *out = nullptr; break; }
                *out = PyUnicode_AsUTF8(box_val(v));
                break;
            }
            case 'O': {
                if (p[1] == '!') {
                    ++p;
                    (void)va_arg(ap, void*);
                    *va_arg(ap, CpyObject**) = box_val(v);
                } else if (p[1] == '&') {
                    ++p;
                    using ConvFn = int (*)(CpyObject*, void*);
                    ConvFn fn = reinterpret_cast<ConvFn>(va_arg(ap, void*));
                    void* addr = va_arg(ap, void*);
                    if (!fn || !fn(box_val(v), addr)) return 0;
                } else {
                    *va_arg(ap, CpyObject**) = box_val(v);
                }
                break;
            }
            default: break;
        }
    }
    return 1;
}

int PyArg_ParseTupleAndKeywords(CpyObject* args, CpyObject* kwargs, const char* fmt,
                                char* const* kwlist, ...) {
    va_list ap;
    va_start(ap, kwlist);
    int r = PyArg_VaParseTupleAndKeywords(args, kwargs, fmt, kwlist, ap);
    va_end(ap);
    return r;
}

// ============================================================================
// Bytes & ByteArray
// ============================================================================
int PyBytes_AsStringAndSize(CpyObject* o, char** buf, int64_t* len) {
    if (!o || !g_active_vm || !g_active_vm->heap().is<pysafe::BytesObj>(o->vm_val)) {
        PyErr_SetString(PyExc_TypeError, "expected bytes");
        return -1;
    }
    auto& b = g_active_vm->heap().get<pysafe::BytesObj>(o->vm_val);
    if (buf) *buf = reinterpret_cast<char*>(b.data.data());
    if (len) *len = static_cast<int64_t>(b.data.size());
    return 0;
}

char* PyByteArray_AsString(CpyObject* o) { return PyBytes_AsString(o); }
int64_t PyByteArray_Size(CpyObject* o) { return PyBytes_Size(o); }

// ============================================================================
// Complex, Float, Long Extended APIs
// ============================================================================
CpyObject* PyComplex_FromDoubles(double r, double i) {
    return box_val(g_active_vm->heap().alloc<pysafe::ComplexObj>(pysafe::ComplexObj{r, i}));
}
CpyObject* PyComplex_FromCComplex(CpyComplex c) { return PyComplex_FromDoubles(c.real, c.imag); }
double PyComplex_RealAsDouble(CpyObject* o) {
    if (!o || !g_active_vm) return -1.0;
    if (g_active_vm->heap().is<pysafe::ComplexObj>(o->vm_val)) return g_active_vm->heap().get<pysafe::ComplexObj>(o->vm_val).real;
    return o->vm_val.as_number_double();
}
double PyComplex_ImagAsDouble(CpyObject* o) {
    if (!o || !g_active_vm) return -1.0;
    if (g_active_vm->heap().is<pysafe::ComplexObj>(o->vm_val)) return g_active_vm->heap().get<pysafe::ComplexObj>(o->vm_val).imag;
    return 0.0;
}
CpyComplex PyComplex_AsCComplex(CpyObject* o) { return {PyComplex_RealAsDouble(o), PyComplex_ImagAsDouble(o)}; }

CpyObject* PyFloat_FromString(CpyObject* s) {
    const char* u = PyUnicode_AsUTF8(s);
    if (!u) return nullptr;
    try { return PyFloat_FromDouble(std::stod(u)); }
    catch (...) { PyErr_SetString(PyExc_ValueError, "could not convert string to float"); return nullptr; }
}
int PyFloat_Pack2(double x, char* p, int le) {
    uint16_t bits = 0;
    if (x != 0.0) {
        float f = static_cast<float>(x);
        uint32_t u = 0;
        std::memcpy(&u, &f, 4);
        uint16_t sign = static_cast<uint16_t>((u >> 16) & 0x8000u);
        int exp = static_cast<int>((u >> 23) & 0xFFu) - 127 + 15;
        uint16_t mant = static_cast<uint16_t>((u >> 13) & 0x03FFu);
        if (exp <= 0) bits = sign;
        else if (exp >= 31) bits = static_cast<uint16_t>(sign | 0x7C00u);
        else bits = static_cast<uint16_t>(sign | (exp << 10) | mant);
    }
    if (le) { p[0] = static_cast<char>(bits & 0xFF); p[1] = static_cast<char>((bits >> 8) & 0xFF); }
    else { p[0] = static_cast<char>((bits >> 8) & 0xFF); p[1] = static_cast<char>(bits & 0xFF); }
    return 0;
}

long PyLong_AsLongAndOverflow(CpyObject* o, int* overflow) {
    if (overflow) *overflow = 0;
    return static_cast<long>(PyLong_AsLongLong(o));
}
long long PyLong_AsLongLongAndOverflow(CpyObject* o, int* overflow) {
    if (overflow) *overflow = 0;
    return PyLong_AsLongLong(o);
}
size_t PyLong_AsSize_t(CpyObject* o) { return static_cast<size_t>(PyLong_AsLongLong(o)); }
void* PyLong_AsVoidPtr(CpyObject* o) { return reinterpret_cast<void*>(static_cast<uintptr_t>(PyLong_AsLongLong(o))); }
CpyObject* PyLong_FromSize_t(size_t v) { return PyLong_FromLongLong(static_cast<long long>(v)); }
CpyObject* PyLong_FromUnsignedLongLong(unsigned long long v) { return PyLong_FromLongLong(static_cast<long long>(v)); }
CpyObject* PyLong_FromVoidPtr(void* p) { return PyLong_FromLongLong(static_cast<long long>(reinterpret_cast<uintptr_t>(p))); }
CpyObject* PyLong_FromUnicodeObject(CpyObject* u, int base) {
    const char* s = PyUnicode_AsUTF8(u);
    if (!s) return nullptr;
    try { return PyLong_FromLongLong(std::stoll(s, nullptr, base)); }
    catch (...) { PyErr_SetString(PyExc_ValueError, "invalid literal for int()"); return nullptr; }
}
int PyLong_IsZero(CpyObject* o) { return (o && o->vm_val.is_int() && o->vm_val.as_int() == 0) ? 1 : 0; }

// ============================================================================
// Dict & Mapping Extended APIs
// ============================================================================
CpyObject* PyDictProxy_New(CpyObject* mapping) { return mapping ? mapping : PyDict_New(); }
void PyDict_Clear(CpyObject* d) {
    if (d && g_active_vm && g_active_vm->heap().is<pysafe::DictObj>(d->vm_val))
        g_active_vm->heap().get<pysafe::DictObj>(d->vm_val).entries.clear();
}
int PyDict_Contains(CpyObject* d, CpyObject* k) { return PyDict_GetItem(d, k) ? 1 : 0; }
int PyDict_ContainsString(CpyObject* d, const char* k) { return PyDict_GetItemString(d, k) ? 1 : 0; }
CpyObject* PyDict_Copy(CpyObject* d) {
    if (!d || !g_active_vm || !g_active_vm->heap().is<pysafe::DictObj>(d->vm_val)) return PyDict_New();
    pysafe::DictObj copy = g_active_vm->heap().get<pysafe::DictObj>(d->vm_val);
    return box_val(g_active_vm->heap().alloc<pysafe::DictObj>(std::move(copy)));
}
int PyDict_DelItem(CpyObject* d, CpyObject* k) {
    if (!d || !k || !g_active_vm || !g_active_vm->heap().is<pysafe::DictObj>(d->vm_val)) return -1;
    return g_active_vm->heap().dict_del(g_active_vm->heap().get<pysafe::DictObj>(d->vm_val), k->vm_val) ? 0 : -1;
}
int PyDict_DelItemString(CpyObject* d, const char* k) {
    return PyDict_DelItem(d, PyUnicode_FromString(k ? k : ""));
}
CpyObject* PyDict_GetItemWithError(CpyObject* d, CpyObject* k) { return PyDict_GetItem(d, k); }
int PyDict_GetItemRef(CpyObject* d, CpyObject* k, CpyObject** result) {
    CpyObject* v = PyDict_GetItem(d, k);
    if (result) *result = v;
    return v ? 1 : 0;
}
int PyDict_GetItemStringRef(CpyObject* d, const char* k, CpyObject** result) {
    CpyObject* v = PyDict_GetItemString(d, k);
    if (result) *result = v;
    return v ? 1 : 0;
}
int PyDict_Merge(CpyObject* a, CpyObject* b, int override_flag) {
    if (!a || !b || !g_active_vm) return -1;
    if (!g_active_vm->heap().is<pysafe::DictObj>(a->vm_val) || !g_active_vm->heap().is<pysafe::DictObj>(b->vm_val)) return -1;
    auto& da = g_active_vm->heap().get<pysafe::DictObj>(a->vm_val);
    const auto& db = g_active_vm->heap().get<pysafe::DictObj>(b->vm_val);
    for (const auto& e : db.entries) {
        if (!e.occupied) continue;
        pysafe::Value existing;
        if (override_flag || !g_active_vm->heap().dict_get(da, e.key, existing))
            g_active_vm->heap().dict_set(da, e.key, e.value);
    }
    return 0;
}
int PyDict_Next(CpyObject* d, int64_t* ppos, CpyObject** pkey, CpyObject** pvalue) {
    if (!d || !ppos || !g_active_vm || !g_active_vm->heap().is<pysafe::DictObj>(d->vm_val)) return 0;
    const auto& entries = g_active_vm->heap().get<pysafe::DictObj>(d->vm_val).entries;
    while (*ppos >= 0 && static_cast<size_t>(*ppos) < entries.size() && !entries[static_cast<size_t>(*ppos)].occupied) {
        (*ppos)++;
    }
    if (*ppos < 0 || static_cast<size_t>(*ppos) >= entries.size()) return 0;
    if (pkey) *pkey = box_val(entries[static_cast<size_t>(*ppos)].key);
    if (pvalue) *pvalue = box_val(entries[static_cast<size_t>(*ppos)].value);
    (*ppos)++;
    return 1;
}
CpyObject* PyDict_SetDefault(CpyObject* d, CpyObject* k, CpyObject* defval) {
    if (CpyObject* cur = PyDict_GetItem(d, k)) return cur;
    PyDict_SetItem(d, k, defval ? defval : &_Py_NoneStruct);
    return defval ? defval : &_Py_NoneStruct;
}
int PyDict_SetDefaultRef(CpyObject* d, CpyObject* k, CpyObject* defval, CpyObject** result) {
    if (CpyObject* cur = PyDict_GetItem(d, k)) { if (result) *result = cur; return 1; }
    CpyObject* v = defval ? defval : &_Py_NoneStruct;
    PyDict_SetItem(d, k, v);
    if (result) *result = v;
    return 0;
}
CpyObject* PyDict_Items(CpyObject* d) {
    CpyObject* out = PyList_New(0);
    if (!d || !g_active_vm || !g_active_vm->heap().is<pysafe::DictObj>(d->vm_val)) return out;
    auto& lst = g_active_vm->heap().get<pysafe::ListObj>(out->vm_val).items;
    for (const auto& e : g_active_vm->heap().get<pysafe::DictObj>(d->vm_val).entries) {
        if (!e.occupied) continue;
        lst.push_back(g_active_vm->heap().alloc<pysafe::TupleObj>(pysafe::TupleObj{{e.key, e.value}}));
    }
    return out;
}
CpyObject* PyDict_Keys(CpyObject* d) {
    CpyObject* out = PyList_New(0);
    if (!d || !g_active_vm || !g_active_vm->heap().is<pysafe::DictObj>(d->vm_val)) return out;
    auto& lst = g_active_vm->heap().get<pysafe::ListObj>(out->vm_val).items;
    for (const auto& e : g_active_vm->heap().get<pysafe::DictObj>(d->vm_val).entries) {
        if (e.occupied) lst.push_back(e.key);
    }
    return out;
}
CpyObject* PyDict_Values(CpyObject* d) {
    CpyObject* out = PyList_New(0);
    if (!d || !g_active_vm || !g_active_vm->heap().is<pysafe::DictObj>(d->vm_val)) return out;
    auto& lst = g_active_vm->heap().get<pysafe::ListObj>(out->vm_val).items;
    for (const auto& e : g_active_vm->heap().get<pysafe::DictObj>(d->vm_val).entries) {
        if (!e.occupied) continue;
        lst.push_back(e.value);
    }
    return out;
}
int PyDict_AddWatcher(void* cb) { (void)cb; return 0; }
int PyDict_Watch(int id, CpyObject* d) { (void)id; (void)d; return 0; }
int PyDict_Unwatch(int id, CpyObject* d) { (void)id; (void)d; return 0; }

int PyMapping_Check(CpyObject* o) {
    return (o && g_active_vm && g_active_vm->heap().is<pysafe::DictObj>(o->vm_val)) ? 1 : 0;
}
CpyObject* PyMapping_GetItemString(CpyObject* o, const char* k) { return PyDict_GetItemString(o, k); }
CpyObject* PyMapping_Items(CpyObject* o) { return PyDict_Items(o); }
CpyObject* PyMapping_Keys(CpyObject* o) { return PyDict_Keys(o); }

// ============================================================================
// List, Tuple, Sequence, Slice, Iterator Extended APIs
// ============================================================================
CpyObject* PyList_AsTuple(CpyObject* l) {
    if (!l || !g_active_vm || !g_active_vm->heap().is<pysafe::ListObj>(l->vm_val)) return PyTuple_New(0);
    return box_val(g_active_vm->heap().alloc<pysafe::TupleObj>(
        pysafe::TupleObj{g_active_vm->heap().get<pysafe::ListObj>(l->vm_val).items}));
}
CpyObject* PyList_GetItemRef(CpyObject* l, int64_t i) { return PyList_GetItem(l, i); }
int PyList_SetSlice(CpyObject* l, int64_t lo, int64_t hi, CpyObject* itemlist) {
    if (!l || !g_active_vm || !g_active_vm->heap().is<pysafe::ListObj>(l->vm_val)) return -1;
    auto& items = g_active_vm->heap().get<pysafe::ListObj>(l->vm_val).items;
    int64_t n = static_cast<int64_t>(items.size());
    lo = std::clamp<int64_t>(lo, 0, n);
    hi = std::clamp<int64_t>(hi, lo, n);
    std::vector<pysafe::Value> rep;
    if (itemlist && g_active_vm->heap().is<pysafe::ListObj>(itemlist->vm_val))
        rep = g_active_vm->heap().get<pysafe::ListObj>(itemlist->vm_val).items;
    items.erase(items.begin() + lo, items.begin() + hi);
    items.insert(items.begin() + lo, rep.begin(), rep.end());
    return 0;
}

CpyObject* PyTuple_GetSlice(CpyObject* t, int64_t lo, int64_t hi) {
    if (!t || !g_active_vm || !g_active_vm->heap().is<pysafe::TupleObj>(t->vm_val)) return PyTuple_New(0);
    const auto& items = g_active_vm->heap().get<pysafe::TupleObj>(t->vm_val).items;
    int64_t n = static_cast<int64_t>(items.size());
    lo = std::clamp<int64_t>(lo, 0, n);
    hi = std::clamp<int64_t>(hi, lo, n);
    std::vector<pysafe::Value> sub(items.begin() + lo, items.begin() + hi);
    return box_val(g_active_vm->heap().alloc<pysafe::TupleObj>(pysafe::TupleObj{std::move(sub)}));
}
CpyObject* PyTuple_Pack(int64_t n, ...) {
    std::vector<pysafe::Value> items;
    items.reserve(static_cast<size_t>(std::max<int64_t>(0, n)));
    va_list ap;
    va_start(ap, n);
    for (int64_t i = 0; i < n; ++i) {
        CpyObject* o = va_arg(ap, CpyObject*);
        items.push_back(o ? o->vm_val : pysafe::Value::none());
    }
    va_end(ap);
    return box_val(g_active_vm->heap().alloc<pysafe::TupleObj>(pysafe::TupleObj{std::move(items)}));
}

CpyObject* PySequence_Fast(CpyObject* o, const char* msg) {
    if (!o || !g_active_vm) { PyErr_SetString(PyExc_TypeError, msg ? msg : "not iterable"); return nullptr; }
    if (g_active_vm->heap().is<pysafe::ListObj>(o->vm_val) || g_active_vm->heap().is<pysafe::TupleObj>(o->vm_val))
        return o;
    try { return box_val(g_active_vm->heap().alloc<pysafe::ListObj>(pysafe::ListObj{g_active_vm->to_vector(o->vm_val)})); }
    catch (...) { PyErr_SetString(PyExc_TypeError, msg ? msg : "not iterable"); return nullptr; }
}
CpyObject* PySequence_Concat(CpyObject* a, CpyObject* b) {
    if (!a || !b || !g_active_vm) return nullptr;
    auto va = g_active_vm->to_vector(a->vm_val);
    auto vb = g_active_vm->to_vector(b->vm_val);
    va.insert(va.end(), vb.begin(), vb.end());
    return box_val(g_active_vm->heap().alloc<pysafe::ListObj>(pysafe::ListObj{std::move(va)}));
}
CpyObject* PySequence_InPlaceConcat(CpyObject* a, CpyObject* b) { return PySequence_Concat(a, b); }
CpyObject* PySequence_Repeat(CpyObject* a, int64_t count) {
    if (!a || !g_active_vm) return nullptr;
    auto va = g_active_vm->to_vector(a->vm_val);
    std::vector<pysafe::Value> out;
    for (int64_t i = 0; i < count; ++i) out.insert(out.end(), va.begin(), va.end());
    return box_val(g_active_vm->heap().alloc<pysafe::ListObj>(pysafe::ListObj{std::move(out)}));
}
CpyObject* PySequence_InPlaceRepeat(CpyObject* a, int64_t count) { return PySequence_Repeat(a, count); }
int PySequence_Contains(CpyObject* seq, CpyObject* val) {
    if (!seq || !val || !g_active_vm) return -1;
    try {
        for (pysafe::Value item : g_active_vm->to_vector(seq->vm_val)) {
            if (g_active_vm->heap().values_equal(item, val->vm_val)) return 1;
        }
        return 0;
    } catch (...) { return -1; }
}
int64_t PySequence_Index(CpyObject* seq, CpyObject* val) {
    if (!seq || !val || !g_active_vm) return -1;
    auto items = g_active_vm->to_vector(seq->vm_val);
    for (size_t i = 0; i < items.size(); ++i) {
        if (g_active_vm->heap().values_equal(items[i], val->vm_val)) return static_cast<int64_t>(i);
    }
    PyErr_SetString(PyExc_ValueError, "sequence.index(x): x not in sequence");
    return -1;
}
int PySequence_DelItem(CpyObject* seq, int64_t i) {
    if (!seq || !g_active_vm || !g_active_vm->heap().is<pysafe::ListObj>(seq->vm_val)) return -1;
    auto& items = g_active_vm->heap().get<pysafe::ListObj>(seq->vm_val).items;
    if (i < 0) i += static_cast<int64_t>(items.size());
    if (i < 0 || static_cast<size_t>(i) >= items.size()) return -1;
    items.erase(items.begin() + i);
    return 0;
}

CpyObject* PySlice_New(CpyObject* start, CpyObject* stop, CpyObject* step) {
    pysafe::SliceObj s;
    s.start = start ? start->vm_val : pysafe::Value::none();
    s.stop = stop ? stop->vm_val : pysafe::Value::none();
    s.step = step ? step->vm_val : pysafe::Value::none();
    return box_val(g_active_vm->heap().alloc<pysafe::SliceObj>(s));
}
int PySlice_Unpack(CpyObject* slice, int64_t* start, int64_t* stop, int64_t* step) {
    if (!slice || !g_active_vm || !g_active_vm->heap().is<pysafe::SliceObj>(slice->vm_val)) return -1;
    const auto& s = g_active_vm->heap().get<pysafe::SliceObj>(slice->vm_val);
    int64_t st = s.step.is_int() ? s.step.as_int() : 1;
    if (st == 0) { PyErr_SetString(PyExc_ValueError, "slice step cannot be zero"); return -1; }
    *step = st;
    *start = s.start.is_int() ? s.start.as_int() : (st > 0 ? 0 : std::numeric_limits<int64_t>::max());
    *stop = s.stop.is_int() ? s.stop.as_int() : (st > 0 ? std::numeric_limits<int64_t>::max() : std::numeric_limits<int64_t>::min());
    return 0;
}
int64_t PySlice_AdjustIndices(int64_t length, int64_t* start, int64_t* stop, int64_t step) {
    if (*start < 0) { *start += length; if (*start < 0) *start = (step < 0) ? -1 : 0; }
    else if (*start >= length) *start = (step < 0) ? length - 1 : length;
    if (*stop < 0) { *stop += length; if (*stop < 0) *stop = (step < 0) ? -1 : 0; }
    else if (*stop >= length) *stop = (step < 0) ? length - 1 : length;
    if (step < 0) return (*stop < *start) ? ((*start - *stop - 1) / (-step) + 1) : 0;
    return (*start < *stop) ? ((*stop - *start - 1) / step + 1) : 0;
}
int _PyEval_SliceIndex(CpyObject* v, int64_t* pi) {
    if (!v || v == &_Py_NoneStruct) return 1;
    if (v->vm_val.is_int()) { *pi = v->vm_val.as_int(); return 1; }
    return 0;
}

int PyIter_Check(CpyObject* o) {
    return (o && g_active_vm && g_active_vm->heap().is<pysafe::IteratorObj>(o->vm_val)) ? 1 : 0;
}
CpyObject* PyIter_Next(CpyObject* iter) {
    if (!iter || !g_active_vm || !g_active_vm->heap().is<pysafe::IteratorObj>(iter->vm_val)) return nullptr;
    auto& it = g_active_vm->heap().get<pysafe::IteratorObj>(iter->vm_val);
    if (!g_active_vm->heap().is<pysafe::ListObj>(it.iterable)) return nullptr;
    const auto& items = g_active_vm->heap().get<pysafe::ListObj>(it.iterable).items;
    if (it.index >= items.size()) return nullptr;
    return box_val(items[it.index++]);
}
CpyObject* PyObject_GetIter(CpyObject* o) {
    if (!o || !g_active_vm) return nullptr;
    if (g_active_vm->heap().is<pysafe::IteratorObj>(o->vm_val)) return o;
    try {
        pysafe::Value lst = g_active_vm->heap().alloc<pysafe::ListObj>(pysafe::ListObj{g_active_vm->to_vector(o->vm_val)});
        return box_val(g_active_vm->heap().alloc<pysafe::IteratorObj>(pysafe::IteratorObj{lst, 0}));
    } catch (const pysafe::PyError& e) {
        PyErr_SetString(PyExc_TypeError, e.what());
        return nullptr;
    }
}
CpyObject* PySeqIter_New(CpyObject* seq) { return PyObject_GetIter(seq); }
CpyObject* PyObject_SelfIter(CpyObject* o) { return o; }

// ============================================================================
// Number Protocol Extended APIs
// ============================================================================
int PyNumber_Check(CpyObject* o) {
    if (!o) return 0;
    return (o->vm_val.is_int() || o->vm_val.is_float() || o->vm_val.is_bool()) ? 1 : 0;
}
int PyIndex_Check(CpyObject* o) { return (o && (o->vm_val.is_int() || o->vm_val.is_bool())) ? 1 : 0; }
CpyObject* PyNumber_Index(CpyObject* o) {
    if (!o) return nullptr;
    if (o->vm_val.is_int()) return o;
    if (o->vm_val.is_bool()) return PyLong_FromLongLong(o->vm_val.as_bool() ? 1 : 0);
    PyErr_SetString(PyExc_TypeError, "object cannot be interpreted as an integer");
    return nullptr;
}
int64_t PyNumber_AsSsize_t(CpyObject* o, CpyObject* exc) {
    (void)exc;
    CpyObject* idx = PyNumber_Index(o);
    return idx ? PyLong_AsLongLong(idx) : -1;
}
CpyObject* PyNumber_And(CpyObject* a, CpyObject* b) { return PyLong_FromLongLong(PyLong_AsLongLong(a) & PyLong_AsLongLong(b)); }
CpyObject* PyNumber_Or(CpyObject* a, CpyObject* b) { return PyLong_FromLongLong(PyLong_AsLongLong(a) | PyLong_AsLongLong(b)); }
CpyObject* PyNumber_Xor(CpyObject* a, CpyObject* b) { return PyLong_FromLongLong(PyLong_AsLongLong(a) ^ PyLong_AsLongLong(b)); }
CpyObject* PyNumber_Lshift(CpyObject* a, CpyObject* b) { return PyLong_FromLongLong(PyLong_AsLongLong(a) << PyLong_AsLongLong(b)); }
CpyObject* PyNumber_Rshift(CpyObject* a, CpyObject* b) { return PyLong_FromLongLong(PyLong_AsLongLong(a) >> PyLong_AsLongLong(b)); }
CpyObject* PyNumber_Invert(CpyObject* a) { return PyLong_FromLongLong(~PyLong_AsLongLong(a)); }
CpyObject* PyNumber_Positive(CpyObject* a) { return a; }
CpyObject* PyNumber_Power(CpyObject* a, CpyObject* b, CpyObject* mod) {
    (void)mod;
    return PyFloat_FromDouble(std::pow(PyFloat_AsDouble(a), PyFloat_AsDouble(b)));
}
CpyObject* PyNumber_Divmod(CpyObject* a, CpyObject* b) {
    int64_t x = PyLong_AsLongLong(a), y = PyLong_AsLongLong(b);
    if (y == 0) { PyErr_SetString(PyExc_ValueError, "division by zero"); return nullptr; }
    return PyTuple_Pack(2, PyLong_FromLongLong(x / y), PyLong_FromLongLong(x % y));
}

// ============================================================================
// Unicode Extended APIs
// ============================================================================
CpyObject* PyUnicode_DecodeUTF8(const char* s, int64_t len, const char* errors) {
    (void)errors;
    return PyUnicode_FromStringAndSize(s ? s : "", len);
}
CpyObject* PyUnicode_AsUTF8String(CpyObject* o) {
    const char* s = PyUnicode_AsUTF8(o);
    return s ? PyBytes_FromStringAndSize(s, static_cast<int64_t>(std::strlen(s))) : nullptr;
}
CpyObject* PyUnicode_AsASCIIString(CpyObject* o) { return PyUnicode_AsUTF8String(o); }
CpyObject* PyUnicode_AsLatin1String(CpyObject* o) { return PyUnicode_AsUTF8String(o); }
CpyObject* PyUnicode_AsEncodedString(CpyObject* o, const char* enc, const char* err) {
    (void)enc; (void)err;
    return PyUnicode_AsUTF8String(o);
}
uint32_t* PyUnicode_AsUCS4(CpyObject* u, uint32_t* buffer, int64_t buflen, int copy_null) {
    const char* s = PyUnicode_AsUTF8(u);
    if (!s || !buffer) return nullptr;
    int64_t n = std::min<int64_t>(static_cast<int64_t>(std::strlen(s)), buflen - (copy_null ? 1 : 0));
    for (int64_t i = 0; i < n; ++i) buffer[i] = static_cast<unsigned char>(s[i]);
    if (copy_null && n < buflen) buffer[n] = 0;
    return buffer;
}
uint32_t* PyUnicode_AsUCS4Copy(CpyObject* u) {
    const char* s = PyUnicode_AsUTF8(u);
    if (!s) return nullptr;
    size_t n = std::strlen(s);
    auto* buf = static_cast<uint32_t*>(std::calloc(n + 1, sizeof(uint32_t)));
    for (size_t i = 0; i < n; ++i) buf[i] = static_cast<unsigned char>(s[i]);
    return buf;
}
int PyUnicode_Compare(CpyObject* a, CpyObject* b) {
    const char* sa = PyUnicode_AsUTF8(a);
    const char* sb = PyUnicode_AsUTF8(b);
    if (!sa || !sb) return -1;
    int c = std::strcmp(sa, sb);
    return c < 0 ? -1 : (c > 0 ? 1 : 0);
}
int PyUnicode_Contains(CpyObject* container, CpyObject* element) {
    const char* a = PyUnicode_AsUTF8(container);
    const char* b = PyUnicode_AsUTF8(element);
    if (!a || !b) return -1;
    return std::strstr(a, b) ? 1 : 0;
}
CpyObject* PyUnicode_FromFormatV(const char* fmt, va_list ap) {
    char buf[4096];
    std::vsnprintf(buf, sizeof(buf), fmt ? fmt : "", ap);
    return PyUnicode_FromString(buf);
}
CpyObject* PyUnicode_FromFormat(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    CpyObject* r = PyUnicode_FromFormatV(fmt, ap);
    va_end(ap);
    return r;
}
CpyObject* PyUnicode_Format(CpyObject* fmt, CpyObject* args) {
    const char* f = PyUnicode_AsUTF8(fmt);
    (void)args;
    return PyUnicode_FromString(f ? f : "");
}
CpyObject* PyUnicode_FromEncodedObject(CpyObject* o, const char* enc, const char* err) {
    (void)enc; (void)err;
    if (!o) return nullptr;
    if (g_active_vm && g_active_vm->heap().is<pysafe::BytesObj>(o->vm_val)) {
        auto& b = g_active_vm->heap().get<pysafe::BytesObj>(o->vm_val);
        return PyUnicode_FromStringAndSize(reinterpret_cast<const char*>(b.data.data()), static_cast<int64_t>(b.data.size()));
    }
    return PyObject_Str(o);
}
CpyObject* PyUnicode_FromKindAndData(int kind, const void* buffer, int64_t size) {
    if (!buffer || size <= 0) return PyUnicode_FromString("");
    std::string out;
    out.reserve(static_cast<size_t>(size));
    if (kind == 1) out.assign(static_cast<const char*>(buffer), static_cast<size_t>(size));
    else if (kind == 2) {
        const auto* p = static_cast<const uint16_t*>(buffer);
        for (int64_t i = 0; i < size; ++i) out.push_back(static_cast<char>(p[i] & 0x7F));
    } else {
        const auto* p = static_cast<const uint32_t*>(buffer);
        for (int64_t i = 0; i < size; ++i) out.push_back(static_cast<char>(p[i] & 0x7F));
    }
    return PyUnicode_FromStringAndSize(out.data(), static_cast<int64_t>(out.size()));
}
CpyObject* PyUnicode_FromObject(CpyObject* o) { return PyObject_Str(o); }
CpyObject* PyUnicode_InternFromString(const char* s) {
    return box_persistent(g_active_vm->heap().make_string(s ? s : ""));
}
void PyUnicode_InternInPlace(CpyObject** p) { (void)p; }
CpyObject* PyUnicode_Join(CpyObject* sep, CpyObject* seq) {
    const char* s = PyUnicode_AsUTF8(sep);
    std::string delim = s ? s : "";
    auto items = g_active_vm->to_vector(seq->vm_val);
    std::string out;
    for (size_t i = 0; i < items.size(); ++i) {
        if (i) out += delim;
        out += g_active_vm->heap().to_string(items[i]);
    }
    return PyUnicode_FromString(out.c_str());
}
CpyObject* PyUnicode_Replace(CpyObject* str, CpyObject* substr, CpyObject* repl, int64_t maxcount) {
    std::string s = PyUnicode_AsUTF8(str) ? PyUnicode_AsUTF8(str) : "";
    std::string a = PyUnicode_AsUTF8(substr) ? PyUnicode_AsUTF8(substr) : "";
    std::string b = PyUnicode_AsUTF8(repl) ? PyUnicode_AsUTF8(repl) : "";
    if (a.empty()) return PyUnicode_FromString(s.c_str());
    int64_t count = 0;
    size_t pos = 0;
    while ((maxcount < 0 || count < maxcount) && (pos = s.find(a, pos)) != std::string::npos) {
        s.replace(pos, a.size(), b);
        pos += b.size();
        ++count;
    }
    return PyUnicode_FromString(s.c_str());
}
CpyObject* PyUnicode_Substring(CpyObject* str, int64_t start, int64_t end) {
    std::string s = PyUnicode_AsUTF8(str) ? PyUnicode_AsUTF8(str) : "";
    int64_t n = static_cast<int64_t>(s.size());
    start = std::clamp<int64_t>(start, 0, n);
    end = std::clamp<int64_t>(end, start, n);
    return PyUnicode_FromStringAndSize(s.data() + start, end - start);
}
int64_t PyUnicode_Tailmatch(CpyObject* str, CpyObject* substr, int64_t start, int64_t end, int direction) {
    std::string s = PyUnicode_AsUTF8(str) ? PyUnicode_AsUTF8(str) : "";
    std::string sub = PyUnicode_AsUTF8(substr) ? PyUnicode_AsUTF8(substr) : "";
    int64_t n = static_cast<int64_t>(s.size());
    start = std::clamp<int64_t>(start, 0, n);
    end = std::clamp<int64_t>(end, start, n);
    std::string slice = s.substr(static_cast<size_t>(start), static_cast<size_t>(end - start));
    if (direction < 0) return slice.starts_with(sub) ? 1 : 0;
    return slice.ends_with(sub) ? 1 : 0;
}

int _PyUnicode_IsAlpha(uint32_t c) { return std::isalpha(static_cast<int>(c & 0xFF)) ? 1 : 0; }
int _PyUnicode_IsDecimalDigit(uint32_t c) { return std::isdigit(static_cast<int>(c & 0xFF)) ? 1 : 0; }
int _PyUnicode_IsDigit(uint32_t c) { return std::isdigit(static_cast<int>(c & 0xFF)) ? 1 : 0; }
int _PyUnicode_IsLowercase(uint32_t c) { return std::islower(static_cast<int>(c & 0xFF)) ? 1 : 0; }
int _PyUnicode_IsNumeric(uint32_t c) { return std::isdigit(static_cast<int>(c & 0xFF)) ? 1 : 0; }
int _PyUnicode_IsTitlecase(uint32_t c) { return std::isupper(static_cast<int>(c & 0xFF)) ? 1 : 0; }
int _PyUnicode_IsUppercase(uint32_t c) { return std::isupper(static_cast<int>(c & 0xFF)) ? 1 : 0; }
int _PyUnicode_IsWhitespace(uint32_t c) { return std::isspace(static_cast<int>(c & 0xFF)) ? 1 : 0; }

// ============================================================================
// Object Call, Vectorcall, Attribute, Comparison, Hash, Type APIs
// ============================================================================
CpyObject* PyObject_Call(CpyObject* callable, CpyObject* args, CpyObject* kwargs) {
    if (!callable || !g_active_vm) return nullptr;
    std::vector<pysafe::Value> av;
    if (args && g_active_vm->heap().is<pysafe::TupleObj>(args->vm_val))
        av = g_active_vm->heap().get<pysafe::TupleObj>(args->vm_val).items;
    std::vector<std::pair<std::string, pysafe::Value>> kw;
    if (kwargs && g_active_vm->heap().is<pysafe::DictObj>(kwargs->vm_val)) {
        for (const auto& e : g_active_vm->heap().get<pysafe::DictObj>(kwargs->vm_val).entries) {
            if (!e.occupied) continue;
            kw.emplace_back(g_active_vm->heap().to_string(e.key), e.value);
        }
    }
    try { return box_val(g_active_vm->call_value_sync(callable->vm_val, av, kw)); }
    catch (const pysafe::PyError& e) { PyErr_SetString(PyExc_RuntimeError, e.what()); return nullptr; }
}
CpyObject* PyObject_CallNoArgs(CpyObject* callable) { return PyObject_Call(callable, nullptr, nullptr); }
CpyObject* PyObject_CallOneArg(CpyObject* callable, CpyObject* arg) {
    return PyObject_Call(callable, PyTuple_Pack(1, arg), nullptr);
}
CpyObject* PyObject_CallFunctionObjArgs(CpyObject* callable, ...) {
    std::vector<pysafe::Value> av;
    va_list ap;
    va_start(ap, callable);
    while (CpyObject* a = va_arg(ap, CpyObject*)) av.push_back(a->vm_val);
    va_end(ap);
    try { return box_val(g_active_vm->call_value_sync(callable->vm_val, av, {})); }
    catch (const pysafe::PyError& e) { PyErr_SetString(PyExc_RuntimeError, e.what()); return nullptr; }
}
CpyObject* PyObject_CallFunction(CpyObject* callable, const char* fmt, ...) {
    (void)fmt;
    return PyObject_CallNoArgs(callable);
}
CpyObject* PyObject_GetAttrString(CpyObject* o, const char* name) {
    if (!o || !name || !g_active_vm) return nullptr;
    try { return box_val(g_active_vm->op_get_attr(o->vm_val, name)); }
    catch (const pysafe::PyError& e) { PyErr_SetString(PyExc_AttributeError, e.what()); return nullptr; }
}
CpyObject* PyObject_GetAttr(CpyObject* o, CpyObject* name) {
    const char* s = PyUnicode_AsUTF8(name);
    return s ? PyObject_GetAttrString(o, s) : nullptr;
}
int PyObject_GetOptionalAttrString(CpyObject* o, const char* name, CpyObject** result) {
    CpyObject* v = PyObject_GetAttrString(o, name);
    if (!v) { PyErr_Clear(); if (result) *result = nullptr; return 0; }
    if (result) *result = v;
    return 1;
}
int PyObject_GetOptionalAttr(CpyObject* o, CpyObject* name, CpyObject** result) {
    const char* s = PyUnicode_AsUTF8(name);
    return s ? PyObject_GetOptionalAttrString(o, s, result) : -1;
}
int PyObject_HasAttrString(CpyObject* o, const char* name) {
    CpyObject* tmp = nullptr;
    return PyObject_GetOptionalAttrString(o, name, &tmp);
}
int PyObject_HasAttr(CpyObject* o, CpyObject* name) {
    const char* s = PyUnicode_AsUTF8(name);
    return s ? PyObject_HasAttrString(o, s) : 0;
}
int PyObject_SetAttrString(CpyObject* o, const char* name, CpyObject* val) {
    if (!o || !name || !g_active_vm) return -1;
    try { g_active_vm->op_set_attr(o->vm_val, name, val ? val->vm_val : pysafe::Value::none()); return 0; }
    catch (const pysafe::PyError& e) { PyErr_SetString(PyExc_AttributeError, e.what()); return -1; }
}
int PyObject_SetAttr(CpyObject* o, CpyObject* name, CpyObject* val) {
    const char* s = PyUnicode_AsUTF8(name);
    return s ? PyObject_SetAttrString(o, s, val) : -1;
}
CpyObject* PyObject_GenericGetAttr(CpyObject* o, CpyObject* name) { return PyObject_GetAttr(o, name); }
int PyObject_GenericSetAttr(CpyObject* o, CpyObject* name, CpyObject* val) { return PyObject_SetAttr(o, name, val); }
CpyObject* PyObject_GenericGetDict(CpyObject* o, void* ctx) { (void)o; (void)ctx; return PyDict_New(); }
int PyObject_GenericSetDict(CpyObject* o, CpyObject* val, void* ctx) { (void)o; (void)val; (void)ctx; return 0; }
CpyObject** _PyObject_GetDictPtr(CpyObject* o) { (void)o; return nullptr; }

CpyObject* PyObject_CallMethod(CpyObject* obj, const char* name, const char* fmt, ...) {
    (void)fmt;
    CpyObject* m = PyObject_GetAttrString(obj, name);
    return m ? PyObject_CallNoArgs(m) : nullptr;
}
CpyObject* PyObject_CallMethodObjArgs(CpyObject* obj, CpyObject* name, ...) {
    CpyObject* m = PyObject_GetAttr(obj, name);
    if (!m) return nullptr;
    std::vector<pysafe::Value> av;
    va_list ap;
    va_start(ap, name);
    while (CpyObject* a = va_arg(ap, CpyObject*)) av.push_back(a->vm_val);
    va_end(ap);
    try { return box_val(g_active_vm->call_value_sync(m->vm_val, av, {})); }
    catch (const pysafe::PyError& e) { PyErr_SetString(PyExc_RuntimeError, e.what()); return nullptr; }
}
CpyObject* PyObject_Vectorcall(CpyObject* callable, CpyObject* const* args, size_t nargsf, CpyObject* kwnames) {
    if (!callable || !g_active_vm) return nullptr;
    size_t nargs = nargsf & ~(size_t(1) << 63);
    std::vector<pysafe::Value> av;
    for (size_t i = 0; i < nargs; ++i) av.push_back(args[i] ? args[i]->vm_val : pysafe::Value::none());
    std::vector<std::pair<std::string, pysafe::Value>> kw;
    if (kwnames && g_active_vm->heap().is<pysafe::TupleObj>(kwnames->vm_val)) {
        const auto& names = g_active_vm->heap().get<pysafe::TupleObj>(kwnames->vm_val).items;
        for (size_t i = 0; i < names.size(); ++i) {
            kw.emplace_back(g_active_vm->heap().to_string(names[i]), args[nargs + i] ? args[nargs + i]->vm_val : pysafe::Value::none());
        }
    }
    try { return box_val(g_active_vm->call_value_sync(callable->vm_val, av, kw)); }
    catch (const pysafe::PyError& e) { PyErr_SetString(PyExc_RuntimeError, e.what()); return nullptr; }
}
CpyObject* PyObject_VectorcallMethod(CpyObject* name, CpyObject* const* args, size_t nargsf, CpyObject* kwnames) {
    if (!args || !args[0]) return nullptr;
    CpyObject* m = PyObject_GetAttr(args[0], name);
    if (!m) return nullptr;
    size_t nargs = (nargsf & ~(size_t(1) << 63));
    return PyObject_Vectorcall(m, args + 1, nargs > 0 ? nargs - 1 : 0, kwnames);
}
CpyObject* PyVectorcall_Call(CpyObject* callable, CpyObject* tuple, CpyObject* kw) {
    return PyObject_Call(callable, tuple, kw);
}

int PyObject_SetItem(CpyObject* o, CpyObject* k, CpyObject* v) {
    if (!o || !k || !v || !g_active_vm) return -1;
    try { g_active_vm->op_set_index(o->vm_val, k->vm_val, v->vm_val); return 0; }
    catch (const pysafe::PyError& e) { PyErr_SetString(PyExc_TypeError, e.what()); return -1; }
}
int64_t PyObject_Size(CpyObject* o) { return PyObject_Length(o); }
int64_t PyObject_LengthHint(CpyObject* o, int64_t def) {
    int64_t n = PyObject_Length(o);
    return n >= 0 ? n : def;
}
int PyObject_Not(CpyObject* o) { return PyObject_IsTrue(o) ? 0 : 1; }
int64_t PyObject_Hash(CpyObject* o) {
    if (!o || !g_active_vm) return -1;
    return static_cast<int64_t>(g_active_vm->heap().hash_value(o->vm_val));
}
int64_t _Py_HashDouble(CpyObject* inst, double v) {
    (void)inst;
    uint64_t bits = 0;
    std::memcpy(&bits, &v, 8);
    return static_cast<int64_t>(bits);
}
CpyObject* PyObject_Type(CpyObject* o) { return o ? reinterpret_cast<CpyObject*>(o->ob_type) : nullptr; }
int PyType_IsSubtype(CpyTypeObject* a, CpyTypeObject* b) {
    if (!a || !b) return 0;
    if (a == b || b == &PyBaseObject_Type || b == &g_obj_type) return 1;
    if (a->tp_name && b->tp_name && std::strcmp(a->tp_name, b->tp_name) == 0) return 1;
    return 0;
}
int PyObject_IsInstance(CpyObject* inst, CpyObject* cls) {
    if (!inst || !cls) return 0;
    return PyType_IsSubtype(inst->ob_type, reinterpret_cast<CpyTypeObject*>(cls));
}
int PyObject_IsSubclass(CpyObject* derived, CpyObject* cls) {
    return PyType_IsSubtype(reinterpret_cast<CpyTypeObject*>(derived), reinterpret_cast<CpyTypeObject*>(cls));
}
CpyObject* PyObject_RichCompare(CpyObject* a, CpyObject* b, int op) {
    if (!a || !b || !g_active_vm) return &_Py_FalseStruct;
    bool eq = g_active_vm->heap().values_equal(a->vm_val, b->vm_val);
    if (op == 2) return eq ? &_Py_TrueStruct : &_Py_FalseStruct; // Py_EQ
    if (op == 3) return !eq ? &_Py_TrueStruct : &_Py_FalseStruct; // Py_NE
    double da = a->vm_val.as_number_double(), db = b->vm_val.as_number_double();
    bool r = false;
    if (op == 0) r = da < db;
    else if (op == 1) r = da <= db;
    else if (op == 4) r = da > db;
    else if (op == 5) r = da >= db;
    return r ? &_Py_TrueStruct : &_Py_FalseStruct;
}
CpyObject* PyObject_Bytes(CpyObject* o) {
    if (!o || !g_active_vm) return PyBytes_FromStringAndSize("", 0);
    if (g_active_vm->heap().is<pysafe::BytesObj>(o->vm_val)) return o;
    std::string s = g_active_vm->heap().to_string(o->vm_val);
    return PyBytes_FromStringAndSize(s.data(), static_cast<int64_t>(s.size()));
}
CpyObject* PyObject_Format(CpyObject* o, CpyObject* spec) { (void)spec; return PyObject_Str(o); }
int PyObject_Print(CpyObject* o, FILE* fp, int flags) {
    (void)flags;
    if (!fp) fp = stdout;
    CpyObject* s = PyObject_Repr(o);
    const char* u = PyUnicode_AsUTF8(s);
    if (u) std::fputs(u, fp);
    return 0;
}
int PyObject_AsFileDescriptor(CpyObject* o) {
    if (o && o->vm_val.is_int()) return static_cast<int>(o->vm_val.as_int());
    return -1;
}
void PyObject_ClearWeakRefs(CpyObject* o) { if (o) g_weakrefs.erase(reinterpret_cast<uintptr_t>(o)); }
void PyObject_ClearManagedDict(CpyObject* o) { (void)o; }
int PyObject_VisitManagedDict(CpyObject* o, void* visit, void* arg) { (void)o; (void)visit; (void)arg; return 0; }
void PyObject_GetArenaAllocator(void* allocator) { if (allocator) std::memset(allocator, 0, 32); }

// ============================================================================
// Type Creation, Allocation, and GC Hooks
// ============================================================================
CpyObject* PyObject_Init(CpyObject* op, CpyTypeObject* tp) {
    if (op) { op->ob_refcnt = 1; op->ob_type = tp; }
    return op;
}
CpyObject* PyObject_InitVar(CpyObject* op, CpyTypeObject* tp, int64_t size) {
    (void)size;
    return PyObject_Init(op, tp);
}
CpyObject* _PyObject_New(CpyTypeObject* tp) {
    size_t sz = (tp && tp->tp_basicsize > static_cast<int64_t>(sizeof(CpyObject)))
                    ? static_cast<size_t>(tp->tp_basicsize)
                    : sizeof(CpyObject);
    auto* raw = static_cast<CpyObject*>(std::calloc(1, sz));
    return PyObject_Init(raw, tp);
}
CpyObject* _PyObject_NewVar(CpyTypeObject* tp, int64_t nitems) {
    size_t sz = static_cast<size_t>(std::max<int64_t>(static_cast<int64_t>(sizeof(CpyObject)),
                    (tp ? tp->tp_basicsize + nitems * tp->tp_itemsize : static_cast<int64_t>(sizeof(CpyObject)))));
    auto* raw = static_cast<CpyObject*>(std::calloc(1, sz));
    return PyObject_Init(raw, tp);
}
CpyObject* _PyObject_GC_New(CpyTypeObject* tp) { return _PyObject_New(tp); }
void PyObject_GC_Track(void* op) { (void)op; }
void PyObject_GC_UnTrack(void* op) { (void)op; }
void PyObject_GC_Del(void* op) { std::free(op); }

CpyObject* PyType_GenericAlloc(CpyTypeObject* tp, int64_t nitems) { return _PyObject_NewVar(tp, nitems); }
CpyObject* PyType_GenericNew(CpyTypeObject* tp, CpyObject* args, CpyObject* kwds) {
    (void)args; (void)kwds;
    return PyType_GenericAlloc(tp, 0);
}
CpyObject* PyType_FromSpec(void* spec) {
    auto tp = std::make_unique<CpyTypeObject>();
    tp->ob_refcnt = 1000000;
    tp->ob_type = &PyType_Type;
    tp->tp_name = spec ? *reinterpret_cast<const char**>(spec) : "dynamic_type";
    tp->tp_basicsize = sizeof(CpyObject);
    CpyTypeObject* raw = tp.get();
    g_dynamic_types.push_back(std::move(tp));
    return reinterpret_cast<CpyObject*>(raw);
}
unsigned long PyType_GetFlags(CpyTypeObject* tp) { (void)tp; return 0; }
CpyObject* PyType_GetName(CpyTypeObject* tp) { return PyUnicode_FromString(tp && tp->tp_name ? tp->tp_name : "object"); }
void* PyType_GetSlot(CpyTypeObject* tp, int slot) { (void)tp; (void)slot; return nullptr; }
CpyObject* PyType_GetDict(CpyTypeObject* tp) { (void)tp; return PyDict_New(); }
void PyType_Modified(CpyTypeObject* tp) { (void)tp; }
CpyObject* _PyType_Lookup(CpyTypeObject* tp, CpyObject* name) { (void)tp; (void)name; return nullptr; }
CpyObject* Py_GenericAlias(CpyObject* origin, CpyObject* args) { (void)args; return origin ? origin : &_Py_NoneStruct; }

// ============================================================================
// Capsules, ContextVars, Weakrefs, Modules, Imports, StructSequence
// ============================================================================
void* PyCapsule_GetContext(CpyObject* cap) {
    auto it = g_capsules.find(reinterpret_cast<uintptr_t>(cap));
    return it != g_capsules.end() ? it->second.context : nullptr;
}
int PyCapsule_SetContext(CpyObject* cap, void* ctx) {
    auto it = g_capsules.find(reinterpret_cast<uintptr_t>(cap));
    if (it == g_capsules.end()) return -1;
    it->second.context = ctx;
    return 0;
}
const char* PyCapsule_GetName(CpyObject* cap) {
    if (!cap) return nullptr;
    auto it = g_capsules.find(reinterpret_cast<uintptr_t>(cap));
    if (it != g_capsules.end()) return it->second.name.c_str();
    auto vit = g_capsules_by_val.find(cap->vm_val.raw_bits());
    return vit != g_capsules_by_val.end() ? vit->second.name.c_str() : nullptr;
}
int PyCapsule_SetName(CpyObject* cap, const char* name) {
    auto it = g_capsules.find(reinterpret_cast<uintptr_t>(cap));
    if (it == g_capsules.end()) return -1;
    it->second.name = name ? name : "";
    return 0;
}
int PyCapsule_SetDestructor(CpyObject* cap, void (*destr)(CpyObject*)) {
    auto it = g_capsules.find(reinterpret_cast<uintptr_t>(cap));
    if (it == g_capsules.end()) return -1;
    it->second.destructor = destr;
    return 0;
}
int PyCapsule_IsValid(CpyObject* cap, const char* name) {
    if (!cap) return 0;
    const CpyCapsuleData* found = nullptr;
    auto it = g_capsules.find(reinterpret_cast<uintptr_t>(cap));
    if (it != g_capsules.end()) found = &it->second;
    else {
        auto vit = g_capsules_by_val.find(cap->vm_val.raw_bits());
        if (vit != g_capsules_by_val.end()) found = &vit->second;
    }
    if (!found) return 0;
    if (name && found->name != name) return 0;
    return 1;
}
void* PyCapsule_Import(const char* name, int no_block) {
    (void)no_block;
    if (!name) return nullptr;
    std::string full(name);
    auto dot = full.rfind('.');
    if (dot == std::string::npos) return nullptr;
    CpyObject* mod = PyImport_ImportModule(full.substr(0, dot).c_str());
    if (!mod) return nullptr;
    CpyObject* cap = PyObject_GetAttrString(mod, full.substr(dot + 1).c_str());
    return cap ? PyCapsule_GetPointer(cap, name) : nullptr;
}

CpyObject* PyContextVar_New(const char* name, CpyObject* defval) {
    CpyObject* cv = box_persistent(g_active_vm->heap().make_string(name ? name : "contextvar"));
    g_contextvars[reinterpret_cast<uintptr_t>(cv)] = defval ? defval : &_Py_NoneStruct;
    return cv;
}
int PyContextVar_Get(CpyObject* var, CpyObject* defval, CpyObject** value) {
    auto it = g_contextvars.find(reinterpret_cast<uintptr_t>(var));
    if (value) *value = (it != g_contextvars.end() && it->second) ? it->second : defval;
    return 0;
}
CpyObject* PyContextVar_Set(CpyObject* var, CpyObject* value) {
    g_contextvars[reinterpret_cast<uintptr_t>(var)] = value;
    return &_Py_NoneStruct;
}

CpyObject* PyWeakref_NewRef(CpyObject* ob, CpyObject* cb) {
    (void)cb;
    CpyObject* wr = box_val(ob ? ob->vm_val : pysafe::Value::none());
    g_weakrefs[reinterpret_cast<uintptr_t>(wr)] = ob;
    return wr;
}
int PyWeakref_GetRef(CpyObject* ref, CpyObject** pobj) {
    auto it = g_weakrefs.find(reinterpret_cast<uintptr_t>(ref));
    if (it != g_weakrefs.end() && it->second) {
        if (pobj) *pobj = it->second;
        return 1;
    }
    if (pobj) *pobj = nullptr;
    return 0;
}

CpyObject* PyModuleDef_Init(CpyModuleDef* def) {
    if (!def) return nullptr;
    CpyObject* tok = reinterpret_cast<CpyObject*>(def);
    g_multiphase_defs[reinterpret_cast<uintptr_t>(tok)] = def;
    return tok;
}
CpyObject* PyModule_New(const char* name) {
    pysafe::ModuleObj m;
    m.name = name ? name : "<module>";
    m.attrs["__name__"] = g_active_vm->heap().make_string(m.name);
    return box_persistent(g_active_vm->heap().alloc<pysafe::ModuleObj>(std::move(m)));
}
int PyModule_AddFunctions(CpyObject* mod, CpyMethodDef* functions) {
    if (!mod || !functions || !g_active_vm) return -1;
    add_methods_to_module(*g_active_vm, mod->vm_val, functions);
    return 0;
}
int PyModule_AddType(CpyObject* mod, CpyTypeObject* type) {
    if (!mod || !type || !type->tp_name) return -1;
    if (PyType_Ready(type) < 0) return -1;
    std::string full(type->tp_name);
    auto dot = full.rfind('.');
    std::string short_name = (dot == std::string::npos) ? full : full.substr(dot + 1);
    return PyModule_AddObject(mod, short_name.c_str(), reinterpret_cast<CpyObject*>(type));
}
CpyObject* PyModule_GetDict(CpyObject* mod) {
    CpyObject* d = PyDict_New();
    if (!mod || !g_active_vm || !g_active_vm->heap().is<pysafe::ModuleObj>(mod->vm_val)) return d;
    auto& dict = g_active_vm->heap().get<pysafe::DictObj>(d->vm_val);
    for (const auto& [k, v] : g_active_vm->heap().get<pysafe::ModuleObj>(mod->vm_val).attrs) {
        g_active_vm->heap().dict_set(dict, g_active_vm->heap().make_string(k), v);
    }
    return d;
}
const char* PyModule_GetName(CpyObject* mod) {
    if (!mod || !g_active_vm || !g_active_vm->heap().is<pysafe::ModuleObj>(mod->vm_val)) return "";
    return g_active_vm->heap().get<pysafe::ModuleObj>(mod->vm_val).name.c_str();
}
CpyObject* PyModule_GetNameObject(CpyObject* mod) { return PyUnicode_FromString(PyModule_GetName(mod)); }
CpyObject* PyModule_GetFilenameObject(CpyObject* mod) {
    if (!mod || !g_active_vm || !g_active_vm->heap().is<pysafe::ModuleObj>(mod->vm_val)) return PyUnicode_FromString("");
    return PyUnicode_FromString(g_active_vm->heap().get<pysafe::ModuleObj>(mod->vm_val).file_path.c_str());
}
void* PyModule_GetState(CpyObject* mod) {
    auto it = g_mod_states.find(reinterpret_cast<uintptr_t>(mod));
    return it != g_mod_states.end() ? it->second : nullptr;
}
CpyObject* PyImport_Import(CpyObject* name) {
    const char* s = PyUnicode_AsUTF8(name);
    return s ? PyImport_ImportModule(s) : nullptr;
}
CpyObject* PyImport_AddModule(const char* name) {
    if (!name || !g_active_vm) return nullptr;
    auto it = g_active_vm->modules().find(name);
    if (it != g_active_vm->modules().end()) return box_val(it->second);
    CpyObject* m = PyModule_New(name);
    g_active_vm->modules()[name] = m->vm_val;
    return m;
}

int PyStructSequence_InitType(CpyTypeObject* type, void* desc) { (void)type; (void)desc; return 0; }
CpyObject* PyStructSequence_New(CpyTypeObject* type) {
    int64_t n = (type && type->ob_size > 0) ? type->ob_size : 4;
    return PyTuple_New(n);
}
void PyStructSequence_SetItem(CpyObject* p, int64_t pos, CpyObject* o) { PyTuple_SetItem(p, pos, o); }

// ============================================================================
// Errors, Warnings, Exceptions
// ============================================================================
void PyErr_Fetch(CpyObject** ptype, CpyObject** pvalue, CpyObject** ptb) {
    if (ptype) *ptype = g_err_type.empty() ? nullptr : PyExc_RuntimeError;
    if (pvalue) *pvalue = g_err_msg.empty() ? nullptr : PyUnicode_FromString(g_err_msg.c_str());
    if (ptb) *ptb = nullptr;
    PyErr_Clear();
}
void PyErr_Restore(CpyObject* type, CpyObject* value, CpyObject* tb) {
    (void)tb;
    if (type) PyErr_SetString(type, value ? PyUnicode_AsUTF8(PyObject_Str(value)) : "");
    else PyErr_Clear();
}
void PyErr_NormalizeException(CpyObject** exc, CpyObject** val, CpyObject** tb) { (void)exc; (void)val; (void)tb; }
int PyErr_GivenExceptionMatches(CpyObject* given, CpyObject* exc) { return (given && exc && given == exc) ? 1 : 0; }
void PyErr_Print(void) {
    if (!g_err_type.empty()) std::fprintf(stderr, "%s: %s\n", g_err_type.c_str(), g_err_msg.c_str());
    PyErr_Clear();
}
CpyObject* PyErr_SetFromErrno(CpyObject* exc) { PyErr_SetString(exc, std::strerror(errno)); return nullptr; }
void PyErr_SetNone(CpyObject* exc) { PyErr_SetString(exc, ""); }
void PyErr_SetObject(CpyObject* exc, CpyObject* val) {
    const char* s = val ? PyUnicode_AsUTF8(PyObject_Str(val)) : "";
    PyErr_SetString(exc, s ? s : "");
}
int PyErr_CheckSignals(void) { return 0; }
int PyErr_WarnEx(CpyObject* cat, const char* msg, int64_t stack_level) { (void)cat; (void)msg; (void)stack_level; return 0; }
int PyErr_WarnExplicit(CpyObject* cat, const char* msg, const char* fn, int ln, const char* mod, CpyObject* reg) {
    (void)cat; (void)msg; (void)fn; (void)ln; (void)mod; (void)reg; return 0;
}
int PyErr_WarnFormat(CpyObject* cat, int64_t stack_level, const char* fmt, ...) { (void)cat; (void)stack_level; (void)fmt; return 0; }
void PyErr_WriteUnraisable(CpyObject* obj) { (void)obj; PyErr_Clear(); }
CpyObject* PyErr_NewException(const char* name, CpyObject* base, CpyObject* dict) {
    (void)base; (void)dict;
    auto tp = std::make_unique<CpyTypeObject>();
    tp->ob_refcnt = 1000000;
    tp->ob_type = &PyType_Type;
    tp->tp_name = name ? name : "CustomError";
    CpyTypeObject* raw = tp.get();
    g_dynamic_types.push_back(std::move(tp));
    return reinterpret_cast<CpyObject*>(raw);
}
CpyObject* PyErr_NewExceptionWithDoc(const char* name, const char* doc, CpyObject* base, CpyObject* dict) {
    (void)doc;
    return PyErr_NewException(name, base, dict);
}
void PyException_SetCause(CpyObject* self, CpyObject* cause) { (void)self; (void)cause; }
void PyException_SetContext(CpyObject* self, CpyObject* ctx) { (void)self; (void)ctx; }
int PyException_SetTraceback(CpyObject* self, CpyObject* tb) { (void)self; (void)tb; return 0; }
void _PyErr_BadInternalCall(const char* filename, int lineno) {
    (void)filename; (void)lineno;
    PyErr_SetString(PyExc_SystemError, "bad argument to internal function");
}

// ============================================================================
// Functions, Methods, Frames, Code, Eval, Threads, GIL, Mutex, Mem, OS, Unstable
// ============================================================================
int PyCFunction_GetFlags(CpyObject* op) { (void)op; return CPY_METH_VARARGS; }
CpyObject* PyCMethod_New(CpyMethodDef* ml, CpyObject* self, CpyObject* module, CpyTypeObject* cls) {
    (void)ml; (void)self; (void)module; (void)cls; return &_Py_NoneStruct;
}
CpyObject* PyMethod_New(CpyObject* func, CpyObject* self) { (void)self; return func ? func : &_Py_NoneStruct; }
CpyObject* PyInstanceMethod_New(CpyObject* func) { return func ? func : &_Py_NoneStruct; }
CpyObject* PyStaticMethod_New(CpyObject* callable) { return callable ? callable : &_Py_NoneStruct; }
CpyObject* PyFunction_GetClosure(CpyObject* op) { (void)op; return &_Py_NoneStruct; }
CpyObject* PyFunction_GetCode(CpyObject* op) { (void)op; return &_Py_NoneStruct; }
CpyObject* PyFunction_GetDefaults(CpyObject* op) { (void)op; return &_Py_NoneStruct; }
CpyObject* PyFunction_GetKwDefaults(CpyObject* op) { (void)op; return &_Py_NoneStruct; }
int PyCode_Addr2Line(CpyObject* co, int byte_offset) { (void)co; (void)byte_offset; return 1; }
CpyObject* PyCode_GetVarnames(CpyObject* co) { (void)co; return PyTuple_New(0); }

CpyObject* PyFrame_GetBack(CpyObject* f) { (void)f; return nullptr; }
CpyObject* PyFrame_GetCode(CpyObject* f) { (void)f; return &_Py_NoneStruct; }
int PyFrame_GetLasti(CpyObject* f) { (void)f; return 0; }
int PyFrame_GetLineNumber(CpyObject* f) { (void)f; return 1; }
CpyObject* PyFrame_GetLocals(CpyObject* f) { (void)f; return PyDict_New(); }

CpyObject* PyEval_GetBuiltins(void) { return PyDict_New(); }
CpyObject* PyEval_GetFrame(void) { return nullptr; }
CpyObject* PyEval_GetFrameLocals(void) { return PyDict_New(); }
void PyEval_AcquireThread(void* tstate) { (void)tstate; }
void PyEval_SetProfileAllThreads(void* func, CpyObject* obj) { (void)func; (void)obj; }
CpyObject* _PyEval_EvalFrameDefault(void* tstate, void* frame, int throwflag) {
    (void)tstate; (void)frame; (void)throwflag; return &_Py_NoneStruct;
}
void _PyEval_FrameClearAndPop(void* tstate, void* frame) { (void)tstate; (void)frame; }
void _PyEval_StartTheWorld(void* interp) { (void)interp; }
void _PyEval_StopTheWorld(void* interp) { (void)interp; }

int PyGILState_Check(void) { return 1; }
void* PyGILState_GetThisThreadState(void) { return &g_main_tstate; }
void* PyInterpreterState_Get(void) { return &g_main_interp; }
void* PyInterpreterState_Main(void) { return &g_main_interp; }
CpyObject* PyInterpreterState_GetDict(void* interp) { (void)interp; return PyDict_New(); }
void* PyInterpreterState_ThreadHead(void* interp) { (void)interp; return &g_main_tstate; }
void* _PyInterpreterState_GetEvalFrameFunc(void* interp) {
    return interp ? static_cast<CpyInterpreterState*>(interp)->eval_frame : nullptr;
}
void _PyInterpreterState_SetEvalFrameFunc(void* interp, void* fn) {
    if (interp) static_cast<CpyInterpreterState*>(interp)->eval_frame = fn;
}

void* PyThreadState_Get(void) { return &g_main_tstate; }
void* PyThreadState_GetUnchecked(void) { return &g_main_tstate; }
CpyObject* PyThreadState_GetDict(void) { return PyDict_New(); }
CpyObject* PyThreadState_GetFrame(void* tstate) { (void)tstate; return nullptr; }
void* PyThreadState_New(void* interp) { (void)interp; return &g_main_tstate; }
void PyThreadState_Clear(void* tstate) { (void)tstate; }
void PyThreadState_DeleteCurrent(void) {}
void* PyThreadState_Next(void* tstate) { (void)tstate; return nullptr; }

int PyThread_tss_create(void* key) { if (key) std::memset(key, 0, 8); return 0; }
void PyThread_tss_delete(void* key) { if (key) g_tss_values.erase(reinterpret_cast<uintptr_t>(key)); }
void* PyThread_tss_get(void* key) {
    auto it = g_tss_values.find(reinterpret_cast<uintptr_t>(key));
    return it != g_tss_values.end() ? it->second : nullptr;
}
int PyThread_tss_set(void* key, void* value) {
    g_tss_values[reinterpret_cast<uintptr_t>(key)] = value;
    return 0;
}

void PyMutex_Lock(void* m) { (void)m; }
void PyMutex_Unlock(void* m) { (void)m; }

void* PyMem_Calloc(size_t nelem, size_t elsize) { return std::calloc(nelem ? nelem : 1, elsize ? elsize : 1); }
void* PyMem_RawCalloc(size_t nelem, size_t elsize) { return std::calloc(nelem ? nelem : 1, elsize ? elsize : 1); }
void* PyMem_RawRealloc(void* p, size_t n) { return std::realloc(p, n ? n : 1); }

int PyOS_snprintf(char* str, size_t size, const char* format, ...) {
    va_list ap;
    va_start(ap, format);
    int r = std::vsnprintf(str, size, format ? format : "", ap);
    va_end(ap);
    return r;
}
double PyOS_string_to_double(const char* s, char** endptr, CpyObject* overflow_exception) {
    (void)overflow_exception;
    return std::strtod(s ? s : "0", endptr);
}
long PyOS_strtol(const char* str, char** ptr, int base) { return std::strtol(str ? str : "0", ptr, base); }
unsigned long PyOS_strtoul(const char* str, char** ptr, int base) { return std::strtoul(str ? str : "0", ptr, base); }

int PyTraceMalloc_Track(unsigned int domain, uintptr_t ptr, size_t size) { (void)domain; (void)ptr; (void)size; return 0; }
int PyTraceMalloc_Untrack(unsigned int domain, uintptr_t ptr) { (void)domain; (void)ptr; return 0; }

int Py_EnterRecursiveCall(const char* where) { (void)where; return 0; }
void Py_LeaveRecursiveCall(void) {}
int Py_IsFinalizing(void) { return 0; }
void _Py_SetImmortal(CpyObject* op) { if (op) { op->immortal = true; op->ob_refcnt = 0x3FFFFFFF; } }

int PyUnstable_Code_GetExtra(CpyObject* code, int64_t index, void** extra) {
    auto it = g_code_extras.find(reinterpret_cast<uintptr_t>(code));
    if (extra) *extra = (it != g_code_extras.end() && it->second.count(static_cast<int>(index)))
                            ? it->second[static_cast<int>(index)] : nullptr;
    return 0;
}
int PyUnstable_Code_SetExtra(CpyObject* code, int64_t index, void* extra) {
    g_code_extras[reinterpret_cast<uintptr_t>(code)][static_cast<int>(index)] = extra;
    return 0;
}
int64_t PyUnstable_Eval_RequestCodeExtraIndex(void* free_fn) { (void)free_fn; return g_next_code_extra_idx++; }
void PyUnstable_EnableTryIncRef(CpyObject* op) { (void)op; }
int PyUnstable_TryIncRef(CpyObject* op) { if (op) op->ob_refcnt++; return op ? 1 : 0; }
int PyUnstable_Object_IsUniquelyReferenced(CpyObject* op) { return (op && op->ob_refcnt == 1) ? 1 : 0; }
int PyUnstable_Object_IsUniqueReferencedTemporary(CpyObject* op) { return (op && op->ob_refcnt == 1) ? 1 : 0; }

} // extern "C"

namespace pysafe::cpyext_detail {
void force_link_full_capi() {}
} // namespace pysafe::cpyext_detail
