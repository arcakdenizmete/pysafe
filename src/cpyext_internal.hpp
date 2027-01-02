#pragma once

#include "vm.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace pysafe::cpyext_detail {

// Exact CPython 3.14 ABI-compatible PyObject header (16 bytes)
struct CpyTypeObject;

struct CpyObject {
    int64_t ob_refcnt;
    CpyTypeObject* ob_type;
    // PySafeVM extension fields (after standard 16-byte PyObject header)
    pysafe::Value vm_val;
    bool immortal = false;
    std::string cached_utf8; // keeps PyUnicode_AsUTF8 pointer valid while object lives
};

constexpr unsigned long CPY_TPFLAGS_HEAPTYPE = (1UL << 9);
constexpr unsigned long CPY_TPFLAGS_BASETYPE = (1UL << 10);
constexpr unsigned long CPY_TPFLAGS_READY    = (1UL << 12);
constexpr unsigned long CPY_TPFLAGS_READYING = (1UL << 13);
constexpr unsigned long CPY_TPFLAGS_DEFAULT  = 0UL;

// Exact CPython 3.14 x86-64 PyTypeObject layout (416 bytes, zero Python.h)
struct CpyMethodDef;

struct CpyTypeObject {
    int64_t ob_refcnt = 0;
    CpyTypeObject* ob_type = nullptr;
    int64_t ob_size = 0;
    const char* tp_name = nullptr;
    int64_t tp_basicsize = 0;
    int64_t tp_itemsize = 0;
    void (*tp_dealloc)(CpyObject*) = nullptr;
    int64_t tp_vectorcall_offset = 0;
    void* tp_getattr = nullptr;
    void* tp_setattr = nullptr;
    void* tp_as_async = nullptr;
    CpyObject* (*tp_repr)(CpyObject*) = nullptr;
    void* tp_as_number = nullptr;
    void* tp_as_sequence = nullptr;
    void* tp_as_mapping = nullptr;
    int64_t (*tp_hash)(CpyObject*) = nullptr;
    CpyObject* (*tp_call)(CpyObject*, CpyObject*, CpyObject*) = nullptr;
    CpyObject* (*tp_str)(CpyObject*) = nullptr;
    CpyObject* (*tp_getattro)(CpyObject*, CpyObject*) = nullptr;
    int (*tp_setattro)(CpyObject*, CpyObject*, CpyObject*) = nullptr;
    void* tp_as_buffer = nullptr;
    unsigned long tp_flags = 0;
    const char* tp_doc = nullptr;
    void* tp_traverse = nullptr;
    void* tp_clear = nullptr;
    CpyObject* (*tp_richcompare)(CpyObject*, CpyObject*, int) = nullptr;
    int64_t tp_weaklistoffset = 0;
    CpyObject* (*tp_iter)(CpyObject*) = nullptr;
    CpyObject* (*tp_iternext)(CpyObject*) = nullptr;
    CpyMethodDef* tp_methods = nullptr;
    void* tp_members = nullptr;
    void* tp_getset = nullptr;
    CpyTypeObject* tp_base = nullptr;
    CpyObject* tp_dict = nullptr;
    void* tp_descr_get = nullptr;
    void* tp_descr_set = nullptr;
    int64_t tp_dictoffset = 0;
    int (*tp_init)(CpyObject*, CpyObject*, CpyObject*) = nullptr;
    CpyObject* (*tp_alloc)(CpyTypeObject*, int64_t) = nullptr;
    CpyObject* (*tp_new)(CpyTypeObject*, CpyObject*, CpyObject*) = nullptr;
    void (*tp_free)(void*) = nullptr;
    void* tp_is_gc = nullptr;
    CpyObject* tp_bases = nullptr;
    CpyObject* tp_mro = nullptr;
    CpyObject* tp_cache = nullptr;
    void* tp_subclasses = nullptr;
    CpyObject* tp_weaklist = nullptr;
    void (*tp_del)(CpyObject*) = nullptr;
    unsigned int tp_version_tag = 0;
    void (*tp_finalize)(CpyObject*) = nullptr;
    void* tp_vectorcall = nullptr;
    unsigned char tp_watched = 0;
    uint16_t tp_versions_used = 0;
};

static_assert(offsetof(CpyTypeObject, tp_name) == 24);
static_assert(offsetof(CpyTypeObject, tp_flags) == 168);
static_assert(offsetof(CpyTypeObject, tp_methods) == 232);
static_assert(offsetof(CpyTypeObject, tp_base) == 256);
static_assert(offsetof(CpyTypeObject, tp_dict) == 264);
static_assert(offsetof(CpyTypeObject, tp_init) == 296);
static_assert(offsetof(CpyTypeObject, tp_alloc) == 304);
static_assert(offsetof(CpyTypeObject, tp_new) == 312);
static_assert(offsetof(CpyTypeObject, tp_free) == 320);
static_assert(offsetof(CpyTypeObject, tp_bases) == 336);
static_assert(offsetof(CpyTypeObject, tp_mro) == 344);
static_assert(sizeof(CpyTypeObject) == 416);

// Exact CPython 3.14 PyDateTime_CAPI layout (15 pointers, zero Python.h)
struct CpyDateTime_CAPI {
    CpyTypeObject* DateType;
    CpyTypeObject* DateTimeType;
    CpyTypeObject* TimeType;
    CpyTypeObject* DeltaType;
    CpyTypeObject* TZInfoType;
    CpyObject* TimeZone_UTC;
    CpyObject* (*Date_FromDate)(int, int, int, CpyTypeObject*);
    CpyObject* (*DateTime_FromDateAndTime)(int, int, int, int, int, int, int, CpyObject*, CpyTypeObject*);
    CpyObject* (*Time_FromTime)(int, int, int, int, CpyObject*, CpyTypeObject*);
    CpyObject* (*Delta_FromDelta)(int, int, int, int, CpyTypeObject*);
    CpyObject* (*TimeZone_FromTimeZone)(CpyObject*, CpyObject*);
    CpyObject* (*DateTime_FromTimestamp)(CpyObject*, CpyObject*, CpyObject*);
    CpyObject* (*Date_FromTimestamp)(CpyObject*, CpyObject*);
    CpyObject* (*DateTime_FromDateAndTimeAndFold)(int, int, int, int, int, int, int, CpyObject*, int, CpyTypeObject*);
    CpyObject* (*Time_FromTimeAndFold)(int, int, int, int, CpyObject*, int, CpyTypeObject*);
};
static_assert(sizeof(CpyDateTime_CAPI) == 15 * sizeof(void*));

// Exact CPython 3.14 Py_buffer layout (80 bytes on x86-64)
struct CpyBuffer {
    void* buf;
    CpyObject* obj;
    int64_t len;
    int64_t itemsize;
    int readonly;
    int ndim;
    char* format;
    int64_t* shape;
    int64_t* strides;
    int64_t* suboffsets;
    void* internal;
};

struct CpyComplex {
    double real;
    double imag;
};

// Exact CPython 3.14 PyMethodDef (32 bytes)
using CpyCFunction = CpyObject* (*)(CpyObject*, CpyObject*);
using CpyCFunctionKw = CpyObject* (*)(CpyObject*, CpyObject*, CpyObject*);
using CpyCFunctionFast = CpyObject* (*)(CpyObject*, CpyObject* const*, int64_t);

struct CpyMethodDef {
    const char* ml_name;
    CpyCFunction ml_meth;
    int ml_flags;
    const char* ml_doc;
};

[[maybe_unused]] constexpr int CPY_METH_VARARGS  = 0x0001;
constexpr int CPY_METH_KEYWORDS = 0x0002;
constexpr int CPY_METH_NOARGS   = 0x0004;
constexpr int CPY_METH_O        = 0x0008;
constexpr int CPY_METH_FASTCALL = 0x0080;

// Exact CPython 3.14 PyModuleDef_Slot (16 bytes)
struct CpyModuleDefSlot {
    int slot;
    void* value;
};

constexpr int CPY_MOD_CREATE = 1;
constexpr int CPY_MOD_EXEC   = 2;

// Exact CPython 3.14 PyModuleDef (104 bytes: 40-byte PyModuleDef_Base + fields)
struct CpyModuleDef {
    uint8_t m_base[40];
    const char* m_name;
    const char* m_doc;
    int64_t m_size;
    CpyMethodDef* m_methods;
    CpyModuleDefSlot* m_slots;
    void* m_traverse;
    void* m_clear;
    void* m_free;
};

extern thread_local std::unordered_map<uintptr_t, CpyModuleDef*> g_multiphase_defs;

struct CpyCapsuleData {
    void* pointer = nullptr;
    std::string name;
    void* context = nullptr;
    void (*destructor)(CpyObject*) = nullptr;
};

struct CpyCallArena {
    std::vector<std::unique_ptr<CpyObject>> objects;
    CpyObject* alloc(CpyTypeObject* tp, pysafe::Value v) {
        auto obj = std::make_unique<CpyObject>();
        obj->ob_refcnt = 1;
        obj->ob_type = tp;
        obj->vm_val = v;
        obj->immortal = false;
        CpyObject* raw = obj.get();
        objects.push_back(std::move(obj));
        return raw;
    }
};

// Shared state defined in src/cpyext.cpp
extern thread_local pysafe::VM* g_active_vm;
extern thread_local std::string g_err_type;
extern thread_local std::string g_err_msg;
extern thread_local CpyCallArena* g_arena;
extern thread_local std::unordered_map<uintptr_t, CpyCapsuleData> g_capsules;
extern thread_local std::unordered_map<uint64_t, CpyCapsuleData> g_capsules_by_val;
extern thread_local std::unordered_map<uintptr_t, pysafe::Value> g_registered_types;
extern thread_local std::unordered_map<uint64_t, CpyObject*> g_custom_instances;

extern CpyTypeObject g_type_type;
extern CpyTypeObject g_none_type;
extern CpyTypeObject g_bool_type;
extern CpyTypeObject g_long_type;
extern CpyTypeObject g_float_type;
extern CpyTypeObject g_str_type;
extern CpyTypeObject g_bytes_type;
extern CpyTypeObject g_list_type;
extern CpyTypeObject g_tuple_type;
extern CpyTypeObject g_dict_type;
extern CpyTypeObject g_mod_type;
extern CpyTypeObject g_obj_type;

CpyTypeObject* type_for_value(const pysafe::Heap& heap, pysafe::Value v);
CpyObject* box_val(pysafe::Value v);
CpyObject* box_persistent(pysafe::Value v);
void add_methods_to_module(pysafe::VM& vm, pysafe::Value mod_val, CpyMethodDef* methods);
void force_link_full_capi();
void force_link_complete_capi();

} // namespace pysafe::cpyext_detail
