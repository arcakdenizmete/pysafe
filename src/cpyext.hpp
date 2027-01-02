#pragma once

#include "value.hpp"

#include <memory>
#include <string>

namespace pysafe {

class VM;

// Attempts to load a CPython C-API extension (.cpython-*.so or .so exporting PyInit_<name>)
// using PySafeVM's pure C++23 CPython C-API emulation layer (zero libpython!).
// Returns true and sets `out_module` if PyInit_<name> was found and succeeded;
// returns false if the .so does not export PyInit_<name> (caller can fall back to libffi).
bool cpyext_try_load_module(VM& vm, const std::string& so_path,
                            const std::string& module_name, Value& out_module,
                            const std::string& full_name = "");

// Creates a CPython 3.14 ABI-compatible `datetime.datetime_CAPI` PyCapsule Value.
Value cpyext_make_datetime_capi_capsule(VM& vm);

} // namespace pysafe
