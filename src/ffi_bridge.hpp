#pragma once

#include "value.hpp"

#include <string>
#include <vector>

namespace pysafe {

class VM;

// Load a shared library (.so) using dlopen with RAII dlclose handle
Value ffi_load_library(VM& vm, const std::string& path);

// Resolve a C symbol inside an FFILibObj via dlsym (cached)
Value ffi_get_symbol(VM& vm, Value lib_val, const std::string& sym_name);

// Invoke an FFIFuncObj via libffi (ffi_prep_cif + ffi_call)
Value ffi_invoke(VM& vm, const FFIFuncObj& fn, const std::vector<Value>& args);

// Get/set attributes on FFILibObj, FFIFuncObj, CDataObj
Value ffi_get_attr(VM& vm, Value obj, const std::string& name);
void ffi_set_attr(VM& vm, Value obj, const std::string& name, Value val);

// Register the Python `ctypes` stdlib module
void register_ctypes_module(VM& vm);

} // namespace pysafe
