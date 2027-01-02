#include "cpyext.hpp"
#include "cpyext_internal.hpp"
#include "vm.hpp"

#include <cstdarg>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

// ============================================================================
// Pure C++23 CPython 3.14 C-API Emulation Layer (cpyext — ZERO libpython!)
// Exports ABI-compatible extern "C" symbols via -rdynamic so .cpython-*.so
// extensions run directly on PySafeVM without <Python.h> or libpython.
// ============================================================================

namespace pysafe::cpyext_detail {

// Thread-local active VM + error state for C-API calls
thread_local pysafe::VM* g_active_vm = nullptr;
thread_local std::string g_err_type;
thread_local std::string g_err_msg;

// Helper to initialize immortal built-in CpyTypeObject with exact CPython 3.14 layout
constexpr CpyTypeObject make_builtin_type(const char* name, int64_t basicsize, CpyTypeObject* meta) {
    CpyTypeObject t{};
    t.ob_refcnt = 1000000;
    t.ob_type = meta;
    t.ob_size = 0;
    t.tp_name = name;
    t.tp_basicsize = basicsize;
    t.tp_itemsize = 0;
    t.tp_flags = CPY_TPFLAGS_READY | CPY_TPFLAGS_BASETYPE;
    return t;
}

// Immortal built-in type objects
CpyTypeObject g_type_type   = make_builtin_type("type", sizeof(CpyTypeObject), &g_type_type);
CpyTypeObject g_none_type   = make_builtin_type("NoneType", sizeof(CpyObject), &g_type_type);
CpyTypeObject g_bool_type   = make_builtin_type("bool", sizeof(CpyObject), &g_type_type);
CpyTypeObject g_long_type   = make_builtin_type("int", sizeof(CpyObject), &g_type_type);
CpyTypeObject g_float_type  = make_builtin_type("float", sizeof(CpyObject), &g_type_type);
CpyTypeObject g_str_type    = make_builtin_type("str", sizeof(CpyObject), &g_type_type);
CpyTypeObject g_bytes_type  = make_builtin_type("bytes", sizeof(CpyObject), &g_type_type);
CpyTypeObject g_list_type   = make_builtin_type("list", sizeof(CpyObject), &g_type_type);
CpyTypeObject g_tuple_type  = make_builtin_type("tuple", sizeof(CpyObject), &g_type_type);
CpyTypeObject g_dict_type   = make_builtin_type("dict", sizeof(CpyObject), &g_type_type);
CpyTypeObject g_mod_type    = make_builtin_type("module", sizeof(CpyObject), &g_type_type);
CpyTypeObject g_obj_type    = make_builtin_type("object", sizeof(CpyObject), &g_type_type);

// Immortal datetime C-API type objects
CpyTypeObject g_date_type     = make_builtin_type("datetime.date", sizeof(CpyObject), &g_type_type);
CpyTypeObject g_datetime_type = make_builtin_type("datetime.datetime", sizeof(CpyObject), &g_type_type);
CpyTypeObject g_time_type     = make_builtin_type("datetime.time", sizeof(CpyObject), &g_type_type);
CpyTypeObject g_delta_type    = make_builtin_type("datetime.timedelta", sizeof(CpyObject), &g_type_type);
CpyTypeObject g_tzinfo_type   = make_builtin_type("datetime.tzinfo", sizeof(CpyObject), &g_type_type);

// Exception singleton objects
CpyTypeObject g_exc_Exception        = make_builtin_type("Exception", 0, &g_type_type);
CpyTypeObject g_exc_ValueError       = make_builtin_type("ValueError", 0, &g_type_type);
CpyTypeObject g_exc_TypeError        = make_builtin_type("TypeError", 0, &g_type_type);
CpyTypeObject g_exc_RuntimeError     = make_builtin_type("RuntimeError", 0, &g_type_type);
CpyTypeObject g_exc_ZeroDivisionError= make_builtin_type("ZeroDivisionError", 0, &g_type_type);
CpyTypeObject g_exc_KeyError         = make_builtin_type("KeyError", 0, &g_type_type);
CpyTypeObject g_exc_IndexError       = make_builtin_type("IndexError", 0, &g_type_type);
CpyTypeObject g_exc_AttributeError   = make_builtin_type("AttributeError", 0, &g_type_type);
CpyTypeObject g_exc_OverflowError    = make_builtin_type("OverflowError", 0, &g_type_type);
CpyTypeObject g_exc_MemoryError      = make_builtin_type("MemoryError", 0, &g_type_type);
CpyTypeObject g_exc_OSError          = make_builtin_type("OSError", 0, &g_type_type);
CpyTypeObject g_exc_StopIteration    = make_builtin_type("StopIteration", 0, &g_type_type);
CpyTypeObject g_exc_SystemError      = make_builtin_type("SystemError", 0, &g_type_type);
CpyTypeObject g_exc_NotImplementedError = make_builtin_type("NotImplementedError", 0, &g_type_type);
CpyTypeObject g_exc_ImportError      = make_builtin_type("ImportError", 0, &g_type_type);
CpyTypeObject g_exc_AssertionError   = make_builtin_type("AssertionError", 0, &g_type_type);
CpyTypeObject g_exc_LookupError      = make_builtin_type("LookupError", 0, &g_type_type);
CpyTypeObject g_exc_ArithmeticError  = make_builtin_type("ArithmeticError", 0, &g_type_type);
CpyTypeObject g_exc_BufferError      = make_builtin_type("BufferError", 0, &g_type_type);
CpyTypeObject g_exc_Warning          = make_builtin_type("Warning", 0, &g_type_type);
CpyTypeObject g_exc_DeprecationWarning = make_builtin_type("DeprecationWarning", 0, &g_type_type);
CpyTypeObject g_exc_UserWarning      = make_builtin_type("UserWarning", 0, &g_type_type);

thread_local std::unordered_map<uintptr_t, CpyCapsuleData> g_capsules;
thread_local std::unordered_map<uint64_t, CpyCapsuleData> g_capsules_by_val;
thread_local std::unordered_map<uintptr_t, pysafe::Value> g_registered_types;
thread_local std::unordered_map<uint64_t, CpyObject*> g_custom_instances;
thread_local std::unordered_map<uintptr_t, CpyModuleDef*> g_multiphase_defs;
thread_local CpyCallArena* g_arena = nullptr;

CpyTypeObject* type_for_value(const pysafe::Heap& heap, pysafe::Value v) {
    if (v.is_none()) return &g_none_type;
    if (v.is_bool()) return &g_bool_type;
    if (v.is_int()) return &g_long_type;
    if (v.is_float()) return &g_float_type;
    if (heap.is<pysafe::StringObj>(v)) return &g_str_type;
    if (heap.is<pysafe::BytesObj>(v)) return &g_bytes_type;
    if (heap.is<pysafe::ListObj>(v)) return &g_list_type;
    if (heap.is<pysafe::TupleObj>(v)) return &g_tuple_type;
    if (heap.is<pysafe::DictObj>(v)) return &g_dict_type;
    if (heap.is<pysafe::ModuleObj>(v)) return &g_mod_type;
    return &g_obj_type;
}

} // namespace pysafe::cpyext_detail

using namespace pysafe::cpyext_detail;

// ============================================================================
// Exported CPython 3.14 C-API Symbols (extern "C", visible via -rdynamic)
// ============================================================================
extern "C" {

// Immortal singletons expected by Python.h macros (Py_None, Py_True, Py_False)
CpyObject _Py_NoneStruct  = {0x3FFFFFFF, &g_none_type, pysafe::Value::none(), true, ""};
CpyObject _Py_TrueStruct  = {0x3FFFFFFF, &g_bool_type, pysafe::Value::from_bool(true), true, ""};
CpyObject _Py_FalseStruct = {0x3FFFFFFF, &g_bool_type, pysafe::Value::from_bool(false), true, ""};

// Exception pointers expected by Python.h (`PyExc_ValueError`, etc.)
CpyObject* PyExc_Exception         = reinterpret_cast<CpyObject*>(&g_exc_Exception);
CpyObject* PyExc_ValueError        = reinterpret_cast<CpyObject*>(&g_exc_ValueError);
CpyObject* PyExc_TypeError         = reinterpret_cast<CpyObject*>(&g_exc_TypeError);
CpyObject* PyExc_RuntimeError      = reinterpret_cast<CpyObject*>(&g_exc_RuntimeError);
CpyObject* PyExc_ZeroDivisionError = reinterpret_cast<CpyObject*>(&g_exc_ZeroDivisionError);
CpyObject* PyExc_KeyError          = reinterpret_cast<CpyObject*>(&g_exc_KeyError);
CpyObject* PyExc_IndexError        = reinterpret_cast<CpyObject*>(&g_exc_IndexError);
CpyObject* PyExc_AttributeError    = reinterpret_cast<CpyObject*>(&g_exc_AttributeError);
CpyObject* PyExc_OverflowError     = reinterpret_cast<CpyObject*>(&g_exc_OverflowError);
CpyObject* PyExc_MemoryError       = reinterpret_cast<CpyObject*>(&g_exc_MemoryError);
CpyObject* PyExc_OSError           = reinterpret_cast<CpyObject*>(&g_exc_OSError);
CpyObject* PyExc_StopIteration     = reinterpret_cast<CpyObject*>(&g_exc_StopIteration);
CpyObject* PyExc_SystemError       = reinterpret_cast<CpyObject*>(&g_exc_SystemError);
CpyObject* PyExc_NotImplementedError = reinterpret_cast<CpyObject*>(&g_exc_NotImplementedError);
CpyObject* PyExc_ImportError       = reinterpret_cast<CpyObject*>(&g_exc_ImportError);
CpyObject* PyExc_AssertionError    = reinterpret_cast<CpyObject*>(&g_exc_AssertionError);
CpyObject* PyExc_LookupError       = reinterpret_cast<CpyObject*>(&g_exc_LookupError);
CpyObject* PyExc_ArithmeticError   = reinterpret_cast<CpyObject*>(&g_exc_ArithmeticError);
CpyObject* PyExc_BufferError       = reinterpret_cast<CpyObject*>(&g_exc_BufferError);
CpyObject* PyExc_Warning           = reinterpret_cast<CpyObject*>(&g_exc_Warning);
CpyObject* PyExc_DeprecationWarning = reinterpret_cast<CpyObject*>(&g_exc_DeprecationWarning);
CpyObject* PyExc_UserWarning       = reinterpret_cast<CpyObject*>(&g_exc_UserWarning);

// Built-in type symbols expected by Python.h (PyLong_Type, PyFloat_Type, etc.)
CpyTypeObject PyType_Type     = g_type_type;
CpyTypeObject PyBaseObject_Type = g_obj_type;
CpyTypeObject PyBool_Type     = g_bool_type;
CpyTypeObject PyLong_Type     = g_long_type;
CpyTypeObject PyFloat_Type    = g_float_type;
CpyTypeObject PyUnicode_Type  = g_str_type;
CpyTypeObject PyBytes_Type    = g_bytes_type;
CpyTypeObject PyList_Type     = g_list_type;
CpyTypeObject PyTuple_Type    = g_tuple_type;
CpyTypeObject PyDict_Type     = g_dict_type;
CpyTypeObject PyModule_Type   = g_mod_type;

// Forward declarations for C-API functions defined below
void PyErr_SetString(CpyObject* exc, const char* msg);
long long PyLong_AsLongLong(CpyObject* o);
const char* PyUnicode_AsUTF8(CpyObject* o);
int64_t PyObject_Length(CpyObject* o);

// GIL / Interpreter / Error helpers
int Py_IsInitialized(void) { return g_active_vm ? 1 : 0; }
int PyGILState_Ensure(void) { return 0; }
void PyGILState_Release(int state) { (void)state; }
void* PyEval_SaveThread(void) { return nullptr; }
void PyEval_RestoreThread(void* st) { (void)st; }

CpyObject* PyErr_NoMemory(void) { PyErr_SetString(PyExc_MemoryError, "out of memory"); return nullptr; }
int PyErr_BadArgument(void) { PyErr_SetString(PyExc_TypeError, "bad argument type for built-in operation"); return 0; }
CpyObject* PyErr_Format(CpyObject* exc, const char* fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt ? fmt : "", ap);
    va_end(ap);
    PyErr_SetString(exc, buf);
    return nullptr;
}
int PyErr_ExceptionMatches(CpyObject* exc) {
    if (g_err_type.empty() || !exc) return 0;
    auto* tp = reinterpret_cast<CpyTypeObject*>(exc);
    return (tp->tp_name && (g_err_type == tp->tp_name || std::strcmp(tp->tp_name, "Exception") == 0)) ? 1 : 0;
}

// Extended numeric, sequence, mapping, set, attribute, call, capsule, and import C-APIs
CpyObject* PyLong_FromDouble(double v) { return box_val(pysafe::Value::from_int(static_cast<int64_t>(v))); }
double PyLong_AsDouble(CpyObject* o) { return o ? o->vm_val.as_number_double() : -1.0; }
int64_t PyLong_AsSsize_t(CpyObject* o) { return PyLong_AsLongLong(o); }
unsigned long PyLong_AsUnsignedLong(CpyObject* o) { return static_cast<unsigned long>(PyLong_AsLongLong(o)); }
unsigned long long PyLong_AsUnsignedLongLong(CpyObject* o) { return static_cast<unsigned long long>(PyLong_AsLongLong(o)); }

int64_t PyUnicode_GetLength(CpyObject* o) {
    if (!o || !g_active_vm->heap().is<pysafe::StringObj>(o->vm_val)) return -1;
    return static_cast<int64_t>(g_active_vm->heap().get<pysafe::StringObj>(o->vm_val).data.size());
}
int PyUnicode_CompareWithASCIIString(CpyObject* o, const char* s) {
    const char* u = PyUnicode_AsUTF8(o);
    if (!u || !s) return -1;
    return std::strcmp(u, s);
}
CpyObject* PyUnicode_Concat(CpyObject* a, CpyObject* b) {
    const char* sa = PyUnicode_AsUTF8(a);
    const char* sb = PyUnicode_AsUTF8(b);
    if (!sa || !sb) return nullptr;
    return box_val(g_active_vm->heap().make_string(std::string(sa) + std::string(sb)));
}

// Number protocol
CpyObject* PyNumber_Add(CpyObject* a, CpyObject* b) {
    if (!a || !b) return nullptr;
    if (a->vm_val.is_int() && b->vm_val.is_int()) return box_val(pysafe::Value::from_int(a->vm_val.as_int() + b->vm_val.as_int()));
    if (a->vm_val.is_number() && b->vm_val.is_number()) return box_val(pysafe::Value::from_float(a->vm_val.as_number_double() + b->vm_val.as_number_double()));
    return nullptr;
}
CpyObject* PyNumber_Subtract(CpyObject* a, CpyObject* b) {
    if (!a || !b) return nullptr;
    if (a->vm_val.is_int() && b->vm_val.is_int()) return box_val(pysafe::Value::from_int(a->vm_val.as_int() - b->vm_val.as_int()));
    if (a->vm_val.is_number() && b->vm_val.is_number()) return box_val(pysafe::Value::from_float(a->vm_val.as_number_double() - b->vm_val.as_number_double()));
    return nullptr;
}
CpyObject* PyNumber_Multiply(CpyObject* a, CpyObject* b) {
    if (!a || !b) return nullptr;
    if (a->vm_val.is_int() && b->vm_val.is_int()) return box_val(pysafe::Value::from_int(a->vm_val.as_int() * b->vm_val.as_int()));
    if (a->vm_val.is_number() && b->vm_val.is_number()) return box_val(pysafe::Value::from_float(a->vm_val.as_number_double() * b->vm_val.as_number_double()));
    return nullptr;
}
CpyObject* PyNumber_TrueDivide(CpyObject* a, CpyObject* b) {
    if (!a || !b) return nullptr;
    double bd = b->vm_val.as_number_double();
    if (bd == 0.0) { PyErr_SetString(PyExc_ZeroDivisionError, "division by zero"); return nullptr; }
    return box_val(pysafe::Value::from_float(a->vm_val.as_number_double() / bd));
}
CpyObject* PyNumber_FloorDivide(CpyObject* a, CpyObject* b) {
    if (!a || !b) return nullptr;
    if (b->vm_val.as_int() == 0) { PyErr_SetString(PyExc_ZeroDivisionError, "integer division by zero"); return nullptr; }
    return box_val(pysafe::Value::from_int(pysafe::py_floordiv(a->vm_val.as_int(), b->vm_val.as_int())));
}
CpyObject* PyNumber_Remainder(CpyObject* a, CpyObject* b) {
    if (!a || !b) return nullptr;
    if (b->vm_val.as_int() == 0) { PyErr_SetString(PyExc_ZeroDivisionError, "integer modulo by zero"); return nullptr; }
    return box_val(pysafe::Value::from_int(pysafe::py_mod(a->vm_val.as_int(), b->vm_val.as_int())));
}
CpyObject* PyNumber_Negative(CpyObject* a) {
    if (!a) return nullptr;
    if (a->vm_val.is_int()) return box_val(pysafe::Value::from_int(-a->vm_val.as_int()));
    return box_val(pysafe::Value::from_float(-a->vm_val.as_number_double()));
}
CpyObject* PyNumber_Absolute(CpyObject* a) {
    if (!a) return nullptr;
    if (a->vm_val.is_int()) return box_val(pysafe::Value::from_int(std::abs(a->vm_val.as_int())));
    return box_val(pysafe::Value::from_float(std::fabs(a->vm_val.as_number_double())));
}
CpyObject* PyNumber_Long(CpyObject* a) {
    if (!a) return nullptr;
    return box_val(pysafe::Value::from_int(static_cast<int64_t>(a->vm_val.as_number_double())));
}
CpyObject* PyNumber_Float(CpyObject* a) {
    if (!a) return nullptr;
    return box_val(pysafe::Value::from_float(a->vm_val.as_number_double()));
}

// Sequence & Set & Object protocol
int PySequence_Check(CpyObject* o) {
    if (!o) return 0;
    auto& h = g_active_vm->heap();
    return (h.is<pysafe::ListObj>(o->vm_val) || h.is<pysafe::TupleObj>(o->vm_val) ||
            h.is<pysafe::StringObj>(o->vm_val) || h.is<pysafe::BytesObj>(o->vm_val)) ? 1 : 0;
}
int64_t PySequence_Size(CpyObject* o) { return PyObject_Length(o); }
CpyObject* PySequence_GetItem(CpyObject* o, int64_t i) {
    try { return box_val(g_active_vm->op_get_index(o->vm_val, pysafe::Value::from_int(i))); }
    catch (const pysafe::PyError& e) { PyErr_SetString(PyExc_IndexError, e.what()); return nullptr; }
}
CpyObject* PySequence_List(CpyObject* o) {
    try { return box_val(g_active_vm->heap().alloc<pysafe::ListObj>(pysafe::ListObj{g_active_vm->to_vector(o->vm_val)})); }
    catch (const pysafe::PyError& e) { PyErr_SetString(PyExc_TypeError, e.what()); return nullptr; }
}
CpyObject* PySequence_Tuple(CpyObject* o) {
    try { return box_val(g_active_vm->heap().alloc<pysafe::TupleObj>(pysafe::TupleObj{g_active_vm->to_vector(o->vm_val)})); }
    catch (const pysafe::PyError& e) { PyErr_SetString(PyExc_TypeError, e.what()); return nullptr; }
}

CpyObject* PySet_New(CpyObject* iterable) {
    pysafe::Value s = g_active_vm->heap().alloc<pysafe::SetObj>();
    if (iterable) {
        for (pysafe::Value it : g_active_vm->to_vector(iterable->vm_val)) {
            g_active_vm->heap().set_add(g_active_vm->heap().get<pysafe::SetObj>(s), it);
        }
    }
    return box_val(s);
}
int PySet_Add(CpyObject* s, CpyObject* key) {
    g_active_vm->heap().set_add(g_active_vm->heap().get<pysafe::SetObj>(s->vm_val), key->vm_val);
    return 0;
}
int PySet_Contains(CpyObject* s, CpyObject* key) {
    return g_active_vm->heap().set_has(g_active_vm->heap().get<pysafe::SetObj>(s->vm_val), key->vm_val) ? 1 : 0;
}
int64_t PySet_Size(CpyObject* s) {
    return static_cast<int64_t>(g_active_vm->heap().get<pysafe::SetObj>(s->vm_val).live_count);
}

int PyCallable_Check(CpyObject* o) {
    if (!o) return 0;
    auto& h = g_active_vm->heap();
    return (h.is<pysafe::FunctionObj>(o->vm_val) || h.is<pysafe::BuiltinObj>(o->vm_val) ||
            h.is<pysafe::ClassObj>(o->vm_val) || h.is<pysafe::BoundMethodObj>(o->vm_val)) ? 1 : 0;
}
CpyObject* PyObject_CallObject(CpyObject* callable, CpyObject* args_tuple) {
    try {
        std::vector<pysafe::Value> args;
        if (args_tuple) args = g_active_vm->to_vector(args_tuple->vm_val);
        return box_val(g_active_vm->call_value_sync(callable->vm_val, args));
    } catch (const pysafe::PyError& e) {
        PyErr_SetString(PyExc_RuntimeError, e.what());
        return nullptr;
    }
}
CpyObject* PyObject_GetItem(CpyObject* o, CpyObject* k) {
    try { return box_val(g_active_vm->op_get_index(o->vm_val, k->vm_val)); }
    catch (const pysafe::PyError& e) { PyErr_SetString(PyExc_KeyError, e.what()); return nullptr; }
}
int PyObject_RichCompareBool(CpyObject* a, CpyObject* b, int opid) {
    if (!a || !b) return -1;
    // Py_LT=0, Py_LE=1, Py_EQ=2, Py_NE=3, Py_GT=4, Py_GE=5
    if (opid == 2) return g_active_vm->heap().values_equal(a->vm_val, b->vm_val) ? 1 : 0;
    if (opid == 3) return !g_active_vm->heap().values_equal(a->vm_val, b->vm_val) ? 1 : 0;
    int c = g_active_vm->compare_order(a->vm_val, b->vm_val);
    if (opid == 0) return c < 0 ? 1 : 0;
    if (opid == 1) return c <= 0 ? 1 : 0;
    if (opid == 4) return c > 0 ? 1 : 0;
    if (opid == 5) return c >= 0 ? 1 : 0;
    return -1;
}

// Capsule API (keyed by both CpyObject* and heap Value::raw_bits() so capsules survive Value round-trips)
CpyObject* PyCapsule_New(void* pointer, const char* name, void* destructor) {
    CpyCapsuleData data{pointer, name ? name : "", nullptr, reinterpret_cast<void (*)(CpyObject*)>(destructor)};
    pysafe::Value cap_val;
    if (g_active_vm) {
        pysafe::ModuleObj cap_obj;
        cap_obj.name = name ? std::string("<capsule object \"") + name + "\">" : "<capsule object>";
        cap_val = g_active_vm->heap().alloc<pysafe::ModuleObj>(std::move(cap_obj));
    } else {
        cap_val = pysafe::Value::from_int(static_cast<int64_t>(reinterpret_cast<uintptr_t>(pointer) & 0x0000'7FFF'FFFF'FFFFULL));
    }
    CpyObject* obj = box_persistent(cap_val);
    g_capsules[reinterpret_cast<uintptr_t>(obj)] = data;
    g_capsules_by_val[cap_val.raw_bits()] = data;
    return obj;
}
void* PyCapsule_GetPointer(CpyObject* cap, const char* name) {
    if (!cap) { PyErr_SetString(PyExc_ValueError, "invalid capsule"); return nullptr; }
    const CpyCapsuleData* found = nullptr;
    auto it = g_capsules.find(reinterpret_cast<uintptr_t>(cap));
    if (it != g_capsules.end()) {
        found = &it->second;
    } else {
        auto vit = g_capsules_by_val.find(cap->vm_val.raw_bits());
        if (vit != g_capsules_by_val.end()) found = &vit->second;
    }
    if (!found) { PyErr_SetString(PyExc_ValueError, "invalid capsule"); return nullptr; }
    if (name && !found->name.empty() && found->name != name) {
        PyErr_SetString(PyExc_ValueError, "capsule name mismatch");
        return nullptr;
    }
    return found->pointer;
}

// Import & Sys API
CpyObject* PyImport_ImportModule(const char* name) {
    try { return box_val(g_active_vm->import_module(name ? name : "", 0, "")); }
    catch (const pysafe::PyError& e) { PyErr_SetString(PyExc_ImportError, e.what()); return nullptr; }
}
CpyObject* PySys_GetObject(const char* name) {
    auto it = g_active_vm->modules().find("sys");
    if (it == g_active_vm->modules().end()) return nullptr;
    const auto& attrs = g_active_vm->heap().get<pysafe::ModuleObj>(it->second).attrs;
    auto ait = attrs.find(name ? name : "");
    return ait != attrs.end() ? box_val(ait->second) : nullptr;
}
int PyArg_UnpackTuple(CpyObject* args, const char* name, int64_t min_a, int64_t max_a, ...) {
    (void)name;
    const auto& items = g_active_vm->heap().get<pysafe::TupleObj>(args->vm_val).items;
    int64_t n = static_cast<int64_t>(items.size());
    if (n < min_a || n > max_a) { PyErr_SetString(PyExc_TypeError, "wrong number of arguments"); return 0; }
    va_list ap;
    va_start(ap, max_a);
    for (int64_t i = 0; i < n; ++i) {
        CpyObject** out = va_arg(ap, CpyObject**);
        *out = box_val(items[static_cast<size_t>(i)]);
    }
    va_end(ap);
    return 1;
}

// Refcounting & memory
void Py_IncRef(CpyObject* o) { if (o && !o->immortal) ++o->ob_refcnt; }
void Py_DecRef(CpyObject* o) { if (o && !o->immortal && o->ob_refcnt > 0) --o->ob_refcnt; }
void _Py_IncRef(CpyObject* o) { Py_IncRef(o); }
void _Py_DecRef(CpyObject* o) { Py_DecRef(o); }
void _Py_Dealloc(CpyObject* o) { (void)o; /* Arena cleans up memory safely at call exit */ }

void* PyMem_Malloc(size_t n) { return std::malloc(n ? n : 1); }
void* PyMem_RawMalloc(size_t n) { return std::malloc(n ? n : 1); }
void* PyMem_Realloc(void* p, size_t n) { return std::realloc(p, n ? n : 1); }
void PyMem_Free(void* p) { std::free(p); }
void PyMem_RawFree(void* p) { std::free(p); }
void* PyObject_Malloc(size_t n) { return std::malloc(n ? n : 1); }
void PyObject_Free(void* p) { std::free(p); }

// Error API
void PyErr_SetString(CpyObject* exc, const char* msg) {
    if (exc) {
        auto* tp = reinterpret_cast<CpyTypeObject*>(exc);
        g_err_type = tp->tp_name ? tp->tp_name : "RuntimeError";
    } else {
        g_err_type = "RuntimeError";
    }
    g_err_msg = msg ? msg : "";
}
CpyObject* PyErr_Occurred(void) {
    return g_err_type.empty() ? nullptr : PyExc_RuntimeError;
}
void PyErr_Clear(void) {
    g_err_type.clear();
    g_err_msg.clear();
}

// Primitives
CpyObject* PyBool_FromLong(long v) { return v ? &_Py_TrueStruct : &_Py_FalseStruct; }
CpyObject* PyLong_FromLong(long v) { return box_val(pysafe::Value::from_int(v)); }
CpyObject* PyLong_FromLongLong(long long v) { return box_val(pysafe::Value::from_int(static_cast<int64_t>(v))); }
CpyObject* PyLong_FromUnsignedLong(unsigned long v) { return box_val(pysafe::Value::from_int(static_cast<int64_t>(v))); }
CpyObject* PyLong_FromSsize_t(int64_t v) { return box_val(pysafe::Value::from_int(v)); }
long PyLong_AsLong(CpyObject* o) {
    if (!o) return -1;
    if (o->vm_val.is_int()) return static_cast<long>(o->vm_val.as_int());
    if (o->vm_val.is_bool()) return o->vm_val.as_bool() ? 1L : 0L;
    PyErr_SetString(PyExc_TypeError, "an integer is required");
    return -1;
}
long long PyLong_AsLongLong(CpyObject* o) {
    if (!o) return -1;
    if (o->vm_val.is_int()) return static_cast<long long>(o->vm_val.as_int());
    if (o->vm_val.is_bool()) return o->vm_val.as_bool() ? 1LL : 0LL;
    PyErr_SetString(PyExc_TypeError, "an integer is required");
    return -1;
}

CpyObject* PyFloat_FromDouble(double v) { return box_val(pysafe::Value::from_float(v)); }
double PyFloat_AsDouble(CpyObject* o) {
    if (!o) return -1.0;
    if (o->vm_val.is_number()) return o->vm_val.as_number_double();
    PyErr_SetString(PyExc_TypeError, "must be real number");
    return -1.0;
}

CpyObject* PyUnicode_FromString(const char* s) {
    return box_val(g_active_vm->heap().make_string(s ? s : ""));
}
CpyObject* PyUnicode_FromStringAndSize(const char* s, int64_t len) {
    return box_val(g_active_vm->heap().make_string(s ? std::string(s, static_cast<size_t>(len)) : ""));
}
const char* PyUnicode_AsUTF8AndSize(CpyObject* o, int64_t* size) {
    if (!o || !g_active_vm->heap().is<pysafe::StringObj>(o->vm_val)) {
        PyErr_SetString(PyExc_TypeError, "expected str");
        return nullptr;
    }
    o->cached_utf8 = g_active_vm->heap().get<pysafe::StringObj>(o->vm_val).data;
    if (size) *size = static_cast<int64_t>(o->cached_utf8.size());
    return o->cached_utf8.c_str();
}
const char* PyUnicode_AsUTF8(CpyObject* o) {
    return PyUnicode_AsUTF8AndSize(o, nullptr);
}

CpyObject* PyBytes_FromStringAndSize(const char* s, int64_t len) {
    return box_val(g_active_vm->heap().make_bytes(s ? std::string(s, static_cast<size_t>(len)) : std::string(static_cast<size_t>(len), '\0')));
}
CpyObject* PyBytes_FromString(const char* s) {
    return box_val(g_active_vm->heap().make_bytes(s ? s : ""));
}
char* PyBytes_AsString(CpyObject* o) {
    if (!o || !g_active_vm->heap().is<pysafe::BytesObj>(o->vm_val)) {
        PyErr_SetString(PyExc_TypeError, "expected bytes");
        return nullptr;
    }
    o->cached_utf8 = g_active_vm->heap().get<pysafe::BytesObj>(o->vm_val).data;
    return o->cached_utf8.data();
}
int64_t PyBytes_Size(CpyObject* o) {
    if (!o || !g_active_vm->heap().is<pysafe::BytesObj>(o->vm_val)) return -1;
    return static_cast<int64_t>(g_active_vm->heap().get<pysafe::BytesObj>(o->vm_val).data.size());
}

// Lists, Tuples, Dicts
CpyObject* PyList_New(int64_t len) {
    std::vector<pysafe::Value> items(static_cast<size_t>(std::max<int64_t>(0, len)), pysafe::Value::none());
    return box_val(g_active_vm->heap().alloc<pysafe::ListObj>(pysafe::ListObj{std::move(items)}));
}
int64_t PyList_Size(CpyObject* o) {
    return static_cast<int64_t>(g_active_vm->heap().get<pysafe::ListObj>(o->vm_val).items.size());
}
CpyObject* PyList_GetItem(CpyObject* o, int64_t i) {
    return box_val(g_active_vm->heap().get<pysafe::ListObj>(o->vm_val).items.at(static_cast<size_t>(i)));
}
int PyList_SetItem(CpyObject* o, int64_t i, CpyObject* item) {
    g_active_vm->heap().get<pysafe::ListObj>(o->vm_val).items.at(static_cast<size_t>(i)) = item ? item->vm_val : pysafe::Value::none();
    return 0;
}
int PyList_Append(CpyObject* o, CpyObject* item) {
    g_active_vm->heap().get<pysafe::ListObj>(o->vm_val).items.push_back(item ? item->vm_val : pysafe::Value::none());
    return 0;
}

CpyObject* PyTuple_New(int64_t len) {
    std::vector<pysafe::Value> items(static_cast<size_t>(std::max<int64_t>(0, len)), pysafe::Value::none());
    return box_val(g_active_vm->heap().alloc<pysafe::TupleObj>(pysafe::TupleObj{std::move(items)}));
}
int64_t PyTuple_Size(CpyObject* o) {
    return static_cast<int64_t>(g_active_vm->heap().get<pysafe::TupleObj>(o->vm_val).items.size());
}
CpyObject* PyTuple_GetItem(CpyObject* o, int64_t i) {
    return box_val(g_active_vm->heap().get<pysafe::TupleObj>(o->vm_val).items.at(static_cast<size_t>(i)));
}
int PyTuple_SetItem(CpyObject* o, int64_t i, CpyObject* item) {
    g_active_vm->heap().get<pysafe::TupleObj>(o->vm_val).items.at(static_cast<size_t>(i)) = item ? item->vm_val : pysafe::Value::none();
    return 0;
}

CpyObject* PyDict_New(void) {
    return box_val(g_active_vm->heap().alloc<pysafe::DictObj>());
}
int64_t PyDict_Size(CpyObject* o) {
    return static_cast<int64_t>(g_active_vm->heap().get<pysafe::DictObj>(o->vm_val).live_count);
}
int PyDict_SetItem(CpyObject* d, CpyObject* k, CpyObject* v) {
    g_active_vm->heap().dict_set(g_active_vm->heap().get<pysafe::DictObj>(d->vm_val), k->vm_val, v->vm_val);
    return 0;
}
int PyDict_SetItemString(CpyObject* d, const char* k, CpyObject* v) {
    auto key = g_active_vm->heap().make_string(k ? k : "");
    g_active_vm->heap().dict_set(g_active_vm->heap().get<pysafe::DictObj>(d->vm_val), key, v->vm_val);
    return 0;
}
CpyObject* PyDict_GetItem(CpyObject* d, CpyObject* k) {
    pysafe::Value out;
    if (g_active_vm->heap().dict_get(g_active_vm->heap().get<pysafe::DictObj>(d->vm_val), k->vm_val, out)) return box_val(out);
    return nullptr;
}
CpyObject* PyDict_GetItemString(CpyObject* d, const char* k) {
    auto key = g_active_vm->heap().make_string(k ? k : "");
    pysafe::Value out;
    if (g_active_vm->heap().dict_get(g_active_vm->heap().get<pysafe::DictObj>(d->vm_val), key, out)) return box_val(out);
    return nullptr;
}

// Generic object ops
int PyObject_IsTrue(CpyObject* o) { return (o && g_active_vm->heap().is_truthy(o->vm_val)) ? 1 : 0; }
int64_t PyObject_Length(CpyObject* o) {
    if (!o) return -1;
    auto& h = g_active_vm->heap();
    if (h.is<pysafe::ListObj>(o->vm_val)) return static_cast<int64_t>(h.get<pysafe::ListObj>(o->vm_val).items.size());
    if (h.is<pysafe::TupleObj>(o->vm_val)) return static_cast<int64_t>(h.get<pysafe::TupleObj>(o->vm_val).items.size());
    if (h.is<pysafe::StringObj>(o->vm_val)) return static_cast<int64_t>(h.get<pysafe::StringObj>(o->vm_val).data.size());
    if (h.is<pysafe::BytesObj>(o->vm_val)) return static_cast<int64_t>(h.get<pysafe::BytesObj>(o->vm_val).data.size());
    if (h.is<pysafe::DictObj>(o->vm_val)) return static_cast<int64_t>(h.get<pysafe::DictObj>(o->vm_val).live_count);
    return -1;
}
CpyObject* PyObject_Str(CpyObject* o) {
    return box_val(g_active_vm->heap().make_string(g_active_vm->to_string_dunder(o->vm_val, false)));
}
CpyObject* PyObject_Repr(CpyObject* o) {
    return box_val(g_active_vm->heap().make_string(g_active_vm->to_string_dunder(o->vm_val, true)));
}
CpyObject* PyType_GenericAlloc(CpyTypeObject* tp, int64_t nitems);
CpyObject* PyType_GenericNew(CpyTypeObject* tp, CpyObject* args, CpyObject* kwds);

int PyType_Ready(CpyTypeObject* t) {
    if (!t) return -1;
    if (t->tp_flags & CPY_TPFLAGS_READY) return 0;
    if (t->tp_flags & CPY_TPFLAGS_READYING) return 0;
    t->tp_flags |= CPY_TPFLAGS_READYING;

    if (!t->ob_type) t->ob_type = &g_type_type;
    if (!t->tp_base && t != &g_obj_type) t->tp_base = &g_obj_type;
    if (t->tp_base && !(t->tp_base->tp_flags & CPY_TPFLAGS_READY)) {
        PyType_Ready(t->tp_base);
    }
    if (t->tp_basicsize == 0 && t->tp_base) t->tp_basicsize = t->tp_base->tp_basicsize;
    if (!t->tp_alloc) t->tp_alloc = (t->tp_base && t->tp_base->tp_alloc) ? t->tp_base->tp_alloc : PyType_GenericAlloc;
    if (!t->tp_free) t->tp_free = (t->tp_base && t->tp_base->tp_free) ? t->tp_base->tp_free : PyObject_Free;
    if (!t->tp_new) t->tp_new = (t->tp_base && t->tp_base->tp_new) ? t->tp_base->tp_new : PyType_GenericNew;
    if (!t->tp_dealloc && t->tp_base) t->tp_dealloc = t->tp_base->tp_dealloc;

    if (g_active_vm) {
        auto& vm = *g_active_vm;
        if (!t->tp_dict) {
            t->tp_dict = box_persistent(vm.heap().alloc<pysafe::DictObj>());
        }
        if (!t->tp_bases) {
            std::vector<pysafe::Value> bs;
            if (t->tp_base) {
                auto bit = g_registered_types.find(reinterpret_cast<uintptr_t>(t->tp_base));
                if (bit != g_registered_types.end()) bs.push_back(bit->second);
            }
            t->tp_bases = box_persistent(vm.heap().alloc<pysafe::TupleObj>(pysafe::TupleObj{std::move(bs)}));
        }

        // Build corresponding PySafeVM ClassObj wired to the C type's slots
        std::string full_name = t->tp_name ? t->tp_name : "CExtType";
        auto dot = full_name.rfind('.');
        std::string short_name = (dot == std::string::npos) ? full_name : full_name.substr(dot + 1);
        pysafe::ClassObj cls;
        cls.name = short_name;
        if (t->tp_doc) cls.class_attrs["__doc__"] = vm.heap().make_string(t->tp_doc);

        // Wire __init__ to allocate C instance via tp_new and initialize via tp_init
        cls.methods["__init__"] = vm.heap().alloc<pysafe::BuiltinObj>(pysafe::BuiltinObj{
            short_name + ".__init__",
            [t](pysafe::VM& vm2, const std::vector<pysafe::Value>& args) -> pysafe::Value {
                if (args.empty()) return pysafe::Value::none();
                pysafe::Value self_val = args[0];
                pysafe::VM* prev_vm = g_active_vm;
                CpyCallArena* prev_arena = g_arena;
                CpyCallArena arena;
                g_active_vm = &vm2;
                g_arena = &arena;
                g_err_type.clear(); g_err_msg.clear();

                std::vector<pysafe::Value> rest(args.begin() + 1, args.end());
                CpyObject* args_tup = box_val(vm2.heap().alloc<pysafe::TupleObj>(pysafe::TupleObj{rest}));
                CpyObject* raw = t->tp_new ? t->tp_new(t, args_tup, nullptr) : PyType_GenericAlloc(t, 0);
                if (raw && t->tp_init) {
                    if (t->tp_init(raw, args_tup, nullptr) < 0 && g_err_type.empty()) {
                        g_err_type = "RuntimeError";
                        g_err_msg = std::string(t->tp_name ? t->tp_name : "CExtType") + ".__init__ failed";
                    }
                }
                std::string et = g_err_type, em = g_err_msg;
                g_err_type.clear(); g_err_msg.clear();
                g_active_vm = prev_vm;
                g_arena = prev_arena;
                if (!raw || !et.empty()) {
                    if (raw && t->tp_free) t->tp_free(raw);
                    throw pysafe::PyError(et.empty() ? "RuntimeError" : et, em.empty() ? "C type construction failed" : em);
                }
                g_custom_instances[self_val.raw_bits()] = raw;
                static std::vector<std::pair<void*, void(*)(void*)>> s_custom_owned;
                struct CustomCleanup {
                    ~CustomCleanup() {
                        for (auto& [ptr, fn] : s_custom_owned) {
                            if (ptr && fn) fn(ptr);
                        }
                        s_custom_owned.clear();
                    }
                };
                static CustomCleanup s_cleanup;
                (void)s_cleanup;
                s_custom_owned.emplace_back(raw, t->tp_free ? t->tp_free : PyObject_Free);
                return pysafe::Value::none();
            }, nullptr
        });

        if (t->tp_repr) {
            cls.methods["__repr__"] = vm.heap().alloc<pysafe::BuiltinObj>(pysafe::BuiltinObj{
                short_name + ".__repr__",
                [t](pysafe::VM& vm2, const std::vector<pysafe::Value>& args) -> pysafe::Value {
                    auto it = g_custom_instances.find(args.at(0).raw_bits());
                    if (it == g_custom_instances.end()) return vm2.heap().make_string("<" + std::string(t->tp_name ? t->tp_name : "CExtType") + ">");
                    pysafe::VM* prev_vm = g_active_vm;
                    CpyCallArena* prev_arena = g_arena;
                    CpyCallArena arena;
                    g_active_vm = &vm2; g_arena = &arena;
                    CpyObject* r = t->tp_repr(it->second);
                    pysafe::Value rv = r ? r->vm_val : vm2.heap().make_string("");
                    g_active_vm = prev_vm; g_arena = prev_arena;
                    return rv;
                }, nullptr
            });
        }
        if (t->tp_str) {
            cls.methods["__str__"] = vm.heap().alloc<pysafe::BuiltinObj>(pysafe::BuiltinObj{
                short_name + ".__str__",
                [t](pysafe::VM& vm2, const std::vector<pysafe::Value>& args) -> pysafe::Value {
                    auto it = g_custom_instances.find(args.at(0).raw_bits());
                    if (it == g_custom_instances.end()) return vm2.heap().make_string("<" + std::string(t->tp_name ? t->tp_name : "CExtType") + ">");
                    pysafe::VM* prev_vm = g_active_vm;
                    CpyCallArena* prev_arena = g_arena;
                    CpyCallArena arena;
                    g_active_vm = &vm2; g_arena = &arena;
                    CpyObject* r = t->tp_str(it->second);
                    pysafe::Value rv = r ? r->vm_val : vm2.heap().make_string("");
                    g_active_vm = prev_vm; g_arena = prev_arena;
                    return rv;
                }, nullptr
            });
        }
        if (t->tp_methods) {
            for (CpyMethodDef* md = t->tp_methods; md->ml_name != nullptr; ++md) {
                std::string mname = md->ml_name;
                CpyCFunction fn_ptr = md->ml_meth;
                int flags = md->ml_flags;
                cls.methods[mname] = vm.heap().alloc<pysafe::BuiltinObj>(pysafe::BuiltinObj{
                    short_name + "." + mname,
                    [fn_ptr, flags, mname](pysafe::VM& vm2, const std::vector<pysafe::Value>& args) -> pysafe::Value {
                        if (args.empty()) throw pysafe::PyError("TypeError", mname + "() missing self");
                        auto it = g_custom_instances.find(args[0].raw_bits());
                        CpyObject* self_cpy = (it != g_custom_instances.end()) ? it->second : box_val(args[0]);
                        pysafe::VM* prev_vm = g_active_vm;
                        CpyCallArena* prev_arena = g_arena;
                        CpyCallArena arena;
                        g_active_vm = &vm2; g_arena = &arena;
                        g_err_type.clear(); g_err_msg.clear();
                        CpyObject* res = nullptr;
                        if (flags & CPY_METH_NOARGS) {
                            res = fn_ptr(self_cpy, nullptr);
                        } else if (flags & CPY_METH_O) {
                            if (args.size() < 2) { g_active_vm = prev_vm; g_arena = prev_arena; throw pysafe::PyError("TypeError", mname + "() takes exactly one argument"); }
                            res = fn_ptr(self_cpy, box_val(args[1]));
                        } else {
                            std::vector<pysafe::Value> rest(args.begin() + 1, args.end());
                            CpyObject* tup = box_val(vm2.heap().alloc<pysafe::TupleObj>(pysafe::TupleObj{rest}));
                            res = fn_ptr(self_cpy, tup);
                        }
                        std::string et = g_err_type, em = g_err_msg;
                        g_err_type.clear(); g_err_msg.clear();
                        pysafe::Value out = res ? res->vm_val : pysafe::Value::none();
                        g_active_vm = prev_vm; g_arena = prev_arena;
                        if (!res || !et.empty()) throw pysafe::PyError(et.empty() ? "RuntimeError" : et, em);
                        return out;
                    }, nullptr
                });
            }
        }

        pysafe::Value cls_val = vm.heap().alloc<pysafe::ClassObj>(std::move(cls));
        g_registered_types[reinterpret_cast<uintptr_t>(t)] = cls_val;
        if (!t->tp_mro) {
            std::vector<pysafe::Value> mro{cls_val};
            for (CpyTypeObject* b = t->tp_base; b != nullptr; b = b->tp_base) {
                auto bit = g_registered_types.find(reinterpret_cast<uintptr_t>(b));
                if (bit != g_registered_types.end()) mro.push_back(bit->second);
            }
            t->tp_mro = box_persistent(vm.heap().alloc<pysafe::TupleObj>(pysafe::TupleObj{std::move(mro)}));
        }
    }

    t->tp_flags &= ~CPY_TPFLAGS_READYING;
    t->tp_flags |= CPY_TPFLAGS_READY;
    return 0;
}

// PyArg_ParseTuple — supports i, l, L, d, f, s, y, O, p, |, :
int PyArg_ParseTuple(CpyObject* args_obj, const char* fmt, ...) {
    if (!args_obj || !g_active_vm->heap().is<pysafe::TupleObj>(args_obj->vm_val)) {
        PyErr_SetString(PyExc_TypeError, "expected tuple for PyArg_ParseTuple");
        return 0;
    }
    const auto& items = g_active_vm->heap().get<pysafe::TupleObj>(args_obj->vm_val).items;
    va_list ap;
    va_start(ap, fmt);
    size_t idx = 0;
    bool optional = false;
    for (const char* p = fmt; p && *p; ++p) {
        if (*p == ':') break;
        if (*p == '|') { optional = true; continue; }
        if (idx >= items.size()) {
            if (optional) break;
            va_end(ap);
            PyErr_SetString(PyExc_TypeError, "not enough arguments");
            return 0;
        }
        pysafe::Value v = items[idx++];
        switch (*p) {
            case 'i': { int* out = va_arg(ap, int*); *out = static_cast<int>(v.as_int()); break; }
            case 'l': { long* out = va_arg(ap, long*); *out = static_cast<long>(v.as_int()); break; }
            case 'L': { long long* out = va_arg(ap, long long*); *out = static_cast<long long>(v.as_int()); break; }
            case 'd': { double* out = va_arg(ap, double*); *out = v.as_number_double(); break; }
            case 'f': { float* out = va_arg(ap, float*); *out = static_cast<float>(v.as_number_double()); break; }
            case 'p': { int* out = va_arg(ap, int*); *out = g_active_vm->heap().is_truthy(v) ? 1 : 0; break; }
            case 's': {
                const char** out = va_arg(ap, const char**);
                CpyObject* boxed = box_val(v);
                *out = PyUnicode_AsUTF8(boxed);
                if (!*out) { va_end(ap); return 0; }
                break;
            }
            case 'y': {
                const char** out = va_arg(ap, const char**);
                CpyObject* boxed = box_val(v);
                *out = PyBytes_AsString(boxed);
                if (!*out) { va_end(ap); return 0; }
                break;
            }
            case 'O': {
                CpyObject** out = va_arg(ap, CpyObject**);
                *out = box_val(v);
                break;
            }
            default:
                va_end(ap);
                PyErr_SetString(PyExc_SystemError, "unsupported PyArg_ParseTuple format");
                return 0;
        }
    }
    va_end(ap);
    return 1;
}

// Py_BuildValue — supports i, l, L, d, f, s, O, (), []
CpyObject* Py_BuildValue(const char* fmt, ...) {
    if (!fmt || !*fmt) return &_Py_NoneStruct;
    va_list ap;
    va_start(ap, fmt);
    std::vector<pysafe::Value> vals;
    bool make_tuple = false, make_list = false;
    for (const char* p = fmt; *p; ++p) {
        if (*p == '(') { make_tuple = true; continue; }
        if (*p == '[') { make_list = true; continue; }
        if (*p == ')' || *p == ']' || *p == ',' || *p == ' ') continue;
        switch (*p) {
            case 'i': vals.push_back(pysafe::Value::from_int(va_arg(ap, int))); break;
            case 'l': vals.push_back(pysafe::Value::from_int(va_arg(ap, long))); break;
            case 'L': vals.push_back(pysafe::Value::from_int(static_cast<int64_t>(va_arg(ap, long long)))); break;
            case 'd':
            case 'f': vals.push_back(pysafe::Value::from_float(va_arg(ap, double))); break;
            case 's': {
                const char* s = va_arg(ap, const char*);
                vals.push_back(s ? g_active_vm->heap().make_string(s) : pysafe::Value::none());
                break;
            }
            case 'O': {
                CpyObject* o = va_arg(ap, CpyObject*);
                vals.push_back(o ? o->vm_val : pysafe::Value::none());
                break;
            }
            default: break;
        }
    }
    va_end(ap);
    if (make_list) return box_val(g_active_vm->heap().alloc<pysafe::ListObj>(pysafe::ListObj{std::move(vals)}));
    if (make_tuple || vals.size() > 1) return box_val(g_active_vm->heap().alloc<pysafe::TupleObj>(pysafe::TupleObj{std::move(vals)}));
    if (vals.size() == 1) return box_val(vals[0]);
    return &_Py_NoneStruct;
}

// Module creation & population
CpyObject* PyModule_Create2(CpyModuleDef* def, int module_api_version) {
    (void)module_api_version;
    if (!def || !g_active_vm) return nullptr;
    pysafe::ModuleObj mod;
    mod.name = def->m_name ? def->m_name : "<cext>";
    mod.attrs["__name__"] = g_active_vm->heap().make_string(mod.name);
    if (def->m_doc) mod.attrs["__doc__"] = g_active_vm->heap().make_string(def->m_doc);

    pysafe::Value mod_val = g_active_vm->heap().alloc<pysafe::ModuleObj>(std::move(mod));
    CpyObject* mod_cpy = box_val(mod_val);

    if (def->m_methods) {
        for (CpyMethodDef* m = def->m_methods; m->ml_name != nullptr; ++m) {
            std::string mname = m->ml_name;
            CpyCFunction meth = m->ml_meth;
            int flags = m->ml_flags;

            auto call_impl = [mname, meth, flags, mod_val](
                                 pysafe::VM& vm,
                                 const std::vector<pysafe::Value>& args,
                                 const std::vector<std::pair<std::string, pysafe::Value>>& kwargs) -> pysafe::Value {
                pysafe::VM* prev_vm = g_active_vm;
                CpyCallArena* prev_arena = g_arena;
                CpyCallArena arena;
                g_active_vm = &vm;
                g_arena = &arena;
                g_err_type.clear();
                g_err_msg.clear();

                CpyObject* self_obj = box_val(mod_val);
                CpyObject* res = nullptr;

                if (flags & CPY_METH_NOARGS) {
                    res = meth(self_obj, nullptr);
                } else if (flags & CPY_METH_O) {
                    if (args.size() != 1) {
                        g_active_vm = prev_vm; g_arena = prev_arena;
                        throw pysafe::PyError("TypeError", mname + "() takes exactly one argument");
                    }
                    res = meth(self_obj, box_val(args[0]));
                } else if (flags & CPY_METH_FASTCALL) {
                    std::vector<CpyObject*> cargs;
                    cargs.reserve(args.size());
                    for (pysafe::Value a : args) cargs.push_back(box_val(a));
                    auto fmeth = reinterpret_cast<CpyCFunctionFast>(reinterpret_cast<void*>(meth));
                    res = fmeth(self_obj, cargs.empty() ? nullptr : cargs.data(), static_cast<int64_t>(cargs.size()));
                } else if (flags & CPY_METH_KEYWORDS) {
                    pysafe::Value tup = vm.heap().alloc<pysafe::TupleObj>(pysafe::TupleObj{args});
                    pysafe::Value kwd = vm.heap().alloc<pysafe::DictObj>();
                    for (const auto& [k, v] : kwargs) {
                        vm.heap().dict_set(vm.heap().get<pysafe::DictObj>(kwd), vm.heap().make_string(k), v);
                    }
                    auto kmeth = reinterpret_cast<CpyCFunctionKw>(reinterpret_cast<void*>(meth));
                    res = kmeth(self_obj, box_val(tup), box_val(kwd));
                } else {
                    pysafe::Value tup = vm.heap().alloc<pysafe::TupleObj>(pysafe::TupleObj{args});
                    res = meth(self_obj, box_val(tup));
                }

                std::string et = g_err_type, em = g_err_msg;
                g_err_type.clear(); g_err_msg.clear();
                pysafe::Value out = res ? res->vm_val : pysafe::Value::none();
                g_active_vm = prev_vm;
                g_arena = prev_arena;

                if (!res || !et.empty()) {
                    throw pysafe::PyError(et.empty() ? "RuntimeError" : et, em.empty() ? "C extension error" : em);
                }
                return out;
            };

            g_active_vm->heap().get<pysafe::ModuleObj>(mod_val).attrs[mname] =
                g_active_vm->heap().alloc<pysafe::BuiltinObj>(pysafe::BuiltinObj{
                    mname,
                    [call_impl](pysafe::VM& vm, const std::vector<pysafe::Value>& a) { return call_impl(vm, a, {}); },
                    call_impl
                });
        }
    }
    return mod_cpy;
}

int PyModule_AddObject(CpyObject* mod, const char* name, CpyObject* val) {
    if (!mod || !name || !val || !g_active_vm) return -1;
    // Check if `val` is a CpyTypeObject* (static or heap type) rather than a boxed CpyObject
    auto tit = g_registered_types.find(reinterpret_cast<uintptr_t>(val));
    if (tit != g_registered_types.end()) {
        g_active_vm->heap().get<pysafe::ModuleObj>(mod->vm_val).attrs[name] = tit->second;
        return 0;
    }
    if (val->ob_type == &g_type_type) {
        auto* tp = reinterpret_cast<CpyTypeObject*>(val);
        PyType_Ready(tp);
        auto tit2 = g_registered_types.find(reinterpret_cast<uintptr_t>(tp));
        if (tit2 != g_registered_types.end()) {
            g_active_vm->heap().get<pysafe::ModuleObj>(mod->vm_val).attrs[name] = tit2->second;
            return 0;
        }
    }
    g_active_vm->heap().get<pysafe::ModuleObj>(mod->vm_val).attrs[name] = val->vm_val;
    return 0;
}
int PyModule_AddObjectRef(CpyObject* mod, const char* name, CpyObject* val) {
    return PyModule_AddObject(mod, name, val);
}
int PyModule_AddIntConstant(CpyObject* mod, const char* name, long val) {
    if (!mod || !name) return -1;
    g_active_vm->heap().get<pysafe::ModuleObj>(mod->vm_val).attrs[name] = pysafe::Value::from_int(val);
    return 0;
}
int PyModule_AddStringConstant(CpyObject* mod, const char* name, const char* val) {
    if (!mod || !name) return -1;
    g_active_vm->heap().get<pysafe::ModuleObj>(mod->vm_val).attrs[name] = g_active_vm->heap().make_string(val ? val : "");
    return 0;
}

} // extern "C"

namespace pysafe::cpyext_detail {

CpyCallArena& persistent_arena() {
    static CpyCallArena arena;
    return arena;
}

CpyObject* box_val(pysafe::Value v) {
    if (v.is_none()) return &_Py_NoneStruct;
    if (v.is_bool()) return v.as_bool() ? &_Py_TrueStruct : &_Py_FalseStruct;
    CpyTypeObject* tp = g_active_vm ? type_for_value(g_active_vm->heap(), v) : &g_obj_type;
    return (g_arena ? g_arena : &persistent_arena())->alloc(tp, v);
}

CpyObject* box_persistent(pysafe::Value v) {
    if (v.is_none()) return &_Py_NoneStruct;
    if (v.is_bool()) return v.as_bool() ? &_Py_TrueStruct : &_Py_FalseStruct;
    CpyTypeObject* tp = g_active_vm ? type_for_value(g_active_vm->heap(), v) : &g_obj_type;
    return persistent_arena().alloc(tp, v);
}

void add_methods_to_module(pysafe::VM& vm, pysafe::Value mod_val, CpyMethodDef* methods) {
    if (!methods) return;
    for (CpyMethodDef* m = methods; m->ml_name != nullptr; ++m) {
        std::string mname = m->ml_name;
        CpyCFunction meth = m->ml_meth;
        int flags = m->ml_flags;

        auto call_impl = [mname, meth, flags, mod_val](
                             pysafe::VM& cvm,
                             const std::vector<pysafe::Value>& args,
                             const std::vector<std::pair<std::string, pysafe::Value>>& kwargs) -> pysafe::Value {
            pysafe::VM* prev_vm = g_active_vm;
            CpyCallArena* prev_arena = g_arena;
            CpyCallArena arena;
            g_active_vm = &cvm;
            g_arena = &arena;
            g_err_type.clear();
            g_err_msg.clear();

            CpyObject* self_obj = box_val(mod_val);
            CpyObject* res = nullptr;

            if (flags & CPY_METH_NOARGS) {
                res = meth(self_obj, nullptr);
            } else if (flags & CPY_METH_O) {
                if (args.size() != 1) {
                    g_active_vm = prev_vm; g_arena = prev_arena;
                    throw pysafe::PyError("TypeError", mname + "() takes exactly one argument");
                }
                res = meth(self_obj, box_val(args[0]));
            } else if (flags & CPY_METH_FASTCALL) {
                std::vector<CpyObject*> cargs;
                cargs.reserve(args.size());
                for (pysafe::Value a : args) cargs.push_back(box_val(a));
                auto fmeth = reinterpret_cast<CpyCFunctionFast>(reinterpret_cast<void*>(meth));
                res = fmeth(self_obj, cargs.empty() ? nullptr : cargs.data(), static_cast<int64_t>(cargs.size()));
            } else if (flags & CPY_METH_KEYWORDS) {
                pysafe::Value tup = cvm.heap().alloc<pysafe::TupleObj>(pysafe::TupleObj{args});
                pysafe::Value kwd = cvm.heap().alloc<pysafe::DictObj>();
                for (const auto& [k, v] : kwargs) {
                    cvm.heap().dict_set(cvm.heap().get<pysafe::DictObj>(kwd), cvm.heap().make_string(k), v);
                }
                auto kmeth = reinterpret_cast<CpyCFunctionKw>(reinterpret_cast<void*>(meth));
                res = kmeth(self_obj, box_val(tup), box_val(kwd));
            } else {
                pysafe::Value tup = cvm.heap().alloc<pysafe::TupleObj>(pysafe::TupleObj{args});
                res = meth(self_obj, box_val(tup));
            }

            std::string et = g_err_type, em = g_err_msg;
            g_err_type.clear(); g_err_msg.clear();
            pysafe::Value out = res ? res->vm_val : pysafe::Value::none();
            g_active_vm = prev_vm;
            g_arena = prev_arena;

            if (!res || !et.empty()) {
                throw pysafe::PyError(et.empty() ? "RuntimeError" : et, em.empty() ? "C extension error" : em);
            }
            return out;
        };

        vm.heap().get<pysafe::ModuleObj>(mod_val).attrs[mname] =
            vm.heap().alloc<pysafe::BuiltinObj>(pysafe::BuiltinObj{
                mname,
                [call_impl](pysafe::VM& cvm, const std::vector<pysafe::Value>& a) { return call_impl(cvm, a, {}); },
                call_impl
            });
    }
}

// Keep loaded C-extension dlopen handles alive for the lifetime of the process
std::vector<std::shared_ptr<void>>& kept_ext_handles() {
    static std::vector<std::shared_ptr<void>> handles;
    return handles;
}

} // namespace pysafe::cpyext_detail

namespace pysafe {

bool cpyext_try_load_module(VM& vm, const std::string& so_path,
                            const std::string& module_name, Value& out_module,
                            const std::string& full_name) {
    pysafe::cpyext_detail::force_link_full_capi();
    pysafe::cpyext_detail::force_link_complete_capi();
    void* raw = dlopen(so_path.c_str(), RTLD_LAZY | RTLD_LOCAL);
    if (!raw) return false;

    std::string init_sym = "PyInit_" + module_name;
    dlerror();
    void* sym = dlsym(raw, init_sym.c_str());
    if (!sym) {
        dlclose(raw);
        return false;
    }

    std::shared_ptr<void> handle(raw, [](void* h) { if (h) dlclose(h); });
    kept_ext_handles().push_back(handle);

    using InitFn = CpyObject* (*)();
    auto init_fn = reinterpret_cast<InitFn>(sym);

    VM* prev_vm = g_active_vm;
    CpyCallArena* prev_arena = g_arena;
    CpyCallArena arena;
    g_active_vm = &vm;
    g_arena = &arena;
    g_err_type.clear();
    g_err_msg.clear();

    CpyObject* mod_obj = init_fn();

    // PEP 489 multi-phase initialization: PyInit_* returned PyModuleDef_Init(&def)
    if (mod_obj) {
        auto mp_it = g_multiphase_defs.find(reinterpret_cast<uintptr_t>(mod_obj));
        if (mp_it != g_multiphase_defs.end() && mp_it->second) {
            CpyModuleDef* def = mp_it->second;
            g_multiphase_defs.erase(mp_it);
            CpyObject* created = nullptr;
            if (def->m_slots) {
                for (CpyModuleDefSlot* s = def->m_slots; s->slot != 0; ++s) {
                    if (s->slot == CPY_MOD_CREATE && s->value) {
                        using CreateFn = CpyObject* (*)(CpyObject*, CpyModuleDef*);
                        auto cfn = reinterpret_cast<CreateFn>(s->value);
                        created = cfn(box_val(Value::none()), def);
                    }
                }
            }
            if (!created) {
                ModuleObj m;
                m.name = def->m_name ? def->m_name : module_name;
                m.attrs["__name__"] = vm.heap().make_string(m.name);
                if (def->m_doc) m.attrs["__doc__"] = vm.heap().make_string(def->m_doc);
                Value mv = vm.heap().alloc<ModuleObj>(std::move(m));
                add_methods_to_module(vm, mv, def->m_methods);
                created = box_persistent(mv);
            }
            if (def->m_slots && created) {
                std::string reg_name = full_name.empty() ? module_name : full_name;
                vm.modules()[reg_name] = created->vm_val;
                if (reg_name != module_name) vm.modules()[module_name] = created->vm_val;
                for (CpyModuleDefSlot* s = def->m_slots; s->slot != 0; ++s) {
                    if (s->slot == CPY_MOD_EXEC && s->value) {
                        using ExecFn = int (*)(CpyObject*);
                        auto efn = reinterpret_cast<ExecFn>(s->value);
                        if (efn(created) != 0 && g_err_type.empty()) {
                            g_err_type = "ImportError";
                            g_err_msg = "Py_mod_exec failed for " + module_name;
                        }
                    }
                }
            }
            mod_obj = created;
        }
    }

    std::string et = g_err_type, em = g_err_msg;
    g_err_type.clear(); g_err_msg.clear();
    Value res = mod_obj ? mod_obj->vm_val : Value::none();
    g_active_vm = prev_vm;
    g_arena = prev_arena;

    if (!mod_obj || !et.empty()) {
        throw PyError(et.empty() ? "ImportError" : et, em.empty() ? ("PyInit_" + module_name + " failed") : em);
    }
    if (vm.heap().is<ModuleObj>(res)) {
        vm.heap().get<ModuleObj>(res).file_path = so_path;
        vm.heap().get<ModuleObj>(res).attrs["__file__"] = vm.heap().make_string(so_path);
    }
    out_module = res;
    return true;
}

namespace {

CpyObject* dt_call_cls(const char* cls_name, const std::vector<Value>& args) {
    if (!g_active_vm) return nullptr;
    try {
        Value dt_mod = g_active_vm->import_module("datetime", 0, "");
        Value cls = g_active_vm->op_get_attr(dt_mod, cls_name);
        Value obj = g_active_vm->call_value_sync(cls, args);
        return box_val(obj);
    } catch (const PyError& e) {
        PyErr_SetString(PyExc_ValueError, e.what());
        return nullptr;
    }
}

CpyObject* dt_date_from_date(int y, int m, int d, CpyTypeObject*) {
    return dt_call_cls("date", {Value::from_int(y), Value::from_int(m), Value::from_int(d)});
}
CpyObject* dt_datetime_from_date_and_time(int y, int m, int d, int h, int mi, int s, int us, CpyObject* tz, CpyTypeObject*) {
    Value tzv = tz ? tz->vm_val : Value::none();
    return dt_call_cls("datetime", {Value::from_int(y), Value::from_int(m), Value::from_int(d),
                                    Value::from_int(h), Value::from_int(mi), Value::from_int(s), Value::from_int(us), tzv});
}
CpyObject* dt_time_from_time(int h, int mi, int s, int us, CpyObject* tz, CpyTypeObject*) {
    Value tzv = tz ? tz->vm_val : Value::none();
    return dt_call_cls("time", {Value::from_int(h), Value::from_int(mi), Value::from_int(s), Value::from_int(us), tzv});
}
CpyObject* dt_delta_from_delta(int days, int secs, int usecs, int, CpyTypeObject*) {
    return dt_call_cls("timedelta", {Value::from_int(days), Value::from_int(secs), Value::from_int(usecs)});
}
CpyObject* dt_timezone_from_timezone(CpyObject* offset, CpyObject* name) {
    std::vector<Value> args{offset ? offset->vm_val : Value::none()};
    if (name) args.push_back(name->vm_val);
    return dt_call_cls("timezone", args);
}
CpyObject* dt_datetime_from_timestamp(CpyObject*, CpyObject* args, CpyObject*) {
    if (!g_active_vm || !args) return nullptr;
    try {
        Value dt_mod = g_active_vm->import_module("datetime", 0, "");
        Value cls = g_active_vm->op_get_attr(dt_mod, "datetime");
        Value fn = g_active_vm->op_get_attr(cls, "fromtimestamp");
        std::vector<Value> a = g_active_vm->heap().is<TupleObj>(args->vm_val)
                                   ? g_active_vm->heap().get<TupleObj>(args->vm_val).items
                                   : std::vector<Value>{args->vm_val};
        return box_val(g_active_vm->call_value_sync(fn, a));
    } catch (const PyError& e) {
        PyErr_SetString(PyExc_ValueError, e.what());
        return nullptr;
    }
}
CpyObject* dt_date_from_timestamp(CpyObject*, CpyObject* args) {
    if (!g_active_vm || !args) return nullptr;
    try {
        Value dt_mod = g_active_vm->import_module("datetime", 0, "");
        Value cls = g_active_vm->op_get_attr(dt_mod, "date");
        Value fn = g_active_vm->op_get_attr(cls, "fromtimestamp");
        std::vector<Value> a = g_active_vm->heap().is<TupleObj>(args->vm_val)
                                   ? g_active_vm->heap().get<TupleObj>(args->vm_val).items
                                   : std::vector<Value>{args->vm_val};
        return box_val(g_active_vm->call_value_sync(fn, a));
    } catch (const PyError& e) {
        PyErr_SetString(PyExc_ValueError, e.what());
        return nullptr;
    }
}
CpyObject* dt_datetime_from_date_and_time_and_fold(int y, int m, int d, int h, int mi, int s, int us, CpyObject* tz, int, CpyTypeObject* cls) {
    return dt_datetime_from_date_and_time(y, m, d, h, mi, s, us, tz, cls);
}
CpyObject* dt_time_from_time_and_fold(int h, int mi, int s, int us, CpyObject* tz, int, CpyTypeObject* cls) {
    return dt_time_from_time(h, mi, s, us, tz, cls);
}

CpyDateTime_CAPI g_datetime_capi = {
    &g_date_type,
    &g_datetime_type,
    &g_time_type,
    &g_delta_type,
    &g_tzinfo_type,
    &_Py_NoneStruct, // TimeZone_UTC populated lazily when datetime module loads
    dt_date_from_date,
    dt_datetime_from_date_and_time,
    dt_time_from_time,
    dt_delta_from_delta,
    dt_timezone_from_timezone,
    dt_datetime_from_timestamp,
    dt_date_from_timestamp,
    dt_datetime_from_date_and_time_and_fold,
    dt_time_from_time_and_fold,
};

} // namespace

Value cpyext_make_datetime_capi_capsule(VM& vm) {
    VM* prev_vm = g_active_vm;
    g_active_vm = &vm;
    // Wire TimeZone_UTC from datetime.timezone.utc if available
    auto it = vm.modules().find("datetime");
    if (it != vm.modules().end() && vm.heap().is<ModuleObj>(it->second)) {
        const auto& attrs = vm.heap().get<ModuleObj>(it->second).attrs;
        auto utc_it = attrs.find("UTC");
        if (utc_it != attrs.end()) {
            g_datetime_capi.TimeZone_UTC = box_persistent(utc_it->second);
        }
    }
    CpyObject* cap = PyCapsule_New(&g_datetime_capi, "datetime.datetime_CAPI", nullptr);
    Value v = cap ? cap->vm_val : Value::none();
    g_active_vm = prev_vm;
    return v;
}

} // namespace pysafe
