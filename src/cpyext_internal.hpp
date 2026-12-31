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

struct CpyTypeObject {
    int64_t ob_refcnt;
    CpyTypeObject* ob_type;
    int64_t ob_size;
    const char* tp_name;
    int64_t tp_basicsize;
    int64_t tp_itemsize;
    void* padding[48];
};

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
