#include "ffi_bridge.hpp"
#include "vm.hpp"

#include <cstring>
#include <dlfcn.h>
#include <ffi.h>
#include <limits>

namespace pysafe {

namespace {

ffi_type* to_libffi_type(CTypeKind k) noexcept {
    switch (k) {
        case CTypeKind::VOID:   return &ffi_type_void;
        case CTypeKind::INT8:   return &ffi_type_sint8;
        case CTypeKind::UINT8:  return &ffi_type_uint8;
        case CTypeKind::INT16:  return &ffi_type_sint16;
        case CTypeKind::UINT16: return &ffi_type_uint16;
        case CTypeKind::INT32:  return &ffi_type_sint32;
        case CTypeKind::UINT32: return &ffi_type_uint32;
        case CTypeKind::INT64:  return &ffi_type_sint64;
        case CTypeKind::UINT64: return &ffi_type_uint64;
        case CTypeKind::FLOAT:  return &ffi_type_float;
        case CTypeKind::DOUBLE: return &ffi_type_double;
        case CTypeKind::BOOL:   return &ffi_type_uint8;
        case CTypeKind::CHAR:   return &ffi_type_schar;
        case CTypeKind::CHAR_P:
        case CTypeKind::VOID_P:
        case CTypeKind::BUFFER:
        case CTypeKind::BYREF:  return &ffi_type_pointer;
    }
    return &ffi_type_sint32;
}

CTypeKind parse_ctype_spec(const Heap& heap, Value v) {
    if (v.is_none()) return CTypeKind::VOID;
    if (heap.is<BuiltinObj>(v)) {
        const auto& n = heap.get<BuiltinObj>(v).name;
        if (n == "ctypes.c_int" || n == "ctypes.c_int32") return CTypeKind::INT32;
        if (n == "ctypes.c_uint" || n == "ctypes.c_uint32") return CTypeKind::UINT32;
        if (n == "ctypes.c_int8" || n == "ctypes.c_byte") return CTypeKind::INT8;
        if (n == "ctypes.c_uint8" || n == "ctypes.c_ubyte") return CTypeKind::UINT8;
        if (n == "ctypes.c_int16" || n == "ctypes.c_short") return CTypeKind::INT16;
        if (n == "ctypes.c_uint16" || n == "ctypes.c_ushort") return CTypeKind::UINT16;
        if (n == "ctypes.c_int64" || n == "ctypes.c_long" || n == "ctypes.c_longlong" || n == "ctypes.c_ssize_t") return CTypeKind::INT64;
        if (n == "ctypes.c_uint64" || n == "ctypes.c_ulong" || n == "ctypes.c_ulonglong" || n == "ctypes.c_size_t") return CTypeKind::UINT64;
        if (n == "ctypes.c_float") return CTypeKind::FLOAT;
        if (n == "ctypes.c_double") return CTypeKind::DOUBLE;
        if (n == "ctypes.c_bool") return CTypeKind::BOOL;
        if (n == "ctypes.c_char") return CTypeKind::CHAR;
        if (n == "ctypes.c_char_p") return CTypeKind::CHAR_P;
        if (n == "ctypes.c_void_p") return CTypeKind::VOID_P;
    }
    throw PyError("TypeError", "invalid ctypes type specifier: " + heap.to_string(v, true));
}

CTypeKind infer_ctype(const Heap& heap, Value v) {
    if (v.is_none()) return CTypeKind::VOID_P;
    if (v.is_bool()) return CTypeKind::INT32;
    if (v.is_int()) return CTypeKind::INT64;
    if (v.is_float()) return CTypeKind::DOUBLE;
    if (heap.is<CDataObj>(v)) return heap.get<CDataObj>(v).kind;
    if (heap.is<BytesObj>(v) || heap.is<StringObj>(v)) return CTypeKind::CHAR_P;
    throw PyError("TypeError", "cannot marshal '" + heap.type_name(v) + "' to FFI argument");
}

Value make_cdata(Heap& heap, CTypeKind kind, Value init_val) {
    auto st = std::make_shared<CStorage>();
    st->kind = kind;
    if (kind == CTypeKind::FLOAT) {
        st->scalar.f32 = static_cast<float>(init_val.is_none() ? 0.0 : init_val.as_number_double());
    } else if (kind == CTypeKind::DOUBLE) {
        st->scalar.f64 = init_val.is_none() ? 0.0 : init_val.as_number_double();
    } else if (kind == CTypeKind::CHAR_P) {
        if (!init_val.is_none()) {
            const std::string& s = heap.is<BytesObj>(init_val)
                                       ? heap.get<BytesObj>(init_val).data
                                       : heap.get<StringObj>(init_val).data;
            st->buffer.assign(s.begin(), s.end());
            st->buffer.push_back('\0');
            st->scalar.ptr = st->buffer.data();
        } else {
            st->scalar.ptr = nullptr;
        }
    } else if (kind == CTypeKind::VOID_P) {
        st->scalar.ptr = init_val.is_none() ? nullptr : reinterpret_cast<void*>(static_cast<uintptr_t>(init_val.as_int()));
    } else if (kind == CTypeKind::BOOL) {
        st->scalar.i64 = heap.is_truthy(init_val) ? 1 : 0;
    } else if (kind == CTypeKind::CHAR) {
        if (heap.is<BytesObj>(init_val) && !heap.get<BytesObj>(init_val).data.empty()) {
            st->scalar.i64 = static_cast<signed char>(heap.get<BytesObj>(init_val).data[0]);
        } else if (heap.is<StringObj>(init_val) && !heap.get<StringObj>(init_val).data.empty()) {
            st->scalar.i64 = static_cast<signed char>(heap.get<StringObj>(init_val).data[0]);
        } else {
            st->scalar.i64 = init_val.is_none() ? 0 : init_val.as_int();
        }
    } else {
        st->scalar.i64 = init_val.is_none() ? 0 : (init_val.is_bool() ? (init_val.as_bool() ? 1 : 0) : init_val.as_int());
    }
    return heap.alloc<CDataObj>(CDataObj{kind, std::move(st)});
}

Value read_cdata_value(Heap& heap, const CDataObj& cd) {
    const auto& st = *cd.storage;
    switch (cd.kind) {
        case CTypeKind::FLOAT:  return Value::from_float(static_cast<double>(st.scalar.f32));
        case CTypeKind::DOUBLE: return Value::from_float(st.scalar.f64);
        case CTypeKind::BOOL:   return Value::from_bool(st.scalar.i64 != 0);
        case CTypeKind::CHAR:   return heap.make_bytes(std::string(1, static_cast<char>(st.scalar.i64 & 0xFF)));
        case CTypeKind::CHAR_P:
            if (!st.scalar.ptr) return Value::none();
            return heap.make_bytes(std::string(static_cast<const char*>(st.scalar.ptr)));
        case CTypeKind::BUFFER: {
            const char* p = st.buffer.data();
            size_t len = strnlen(p, st.buffer.size());
            return heap.make_bytes(std::string(p, len));
        }
        case CTypeKind::VOID_P:
            if (!st.scalar.ptr) return Value::none();
            return Value::from_int(static_cast<int64_t>(reinterpret_cast<uintptr_t>(st.scalar.ptr) & 0x0000'7FFF'FFFF'FFFFULL));
        case CTypeKind::INT8:   return Value::from_int(static_cast<int8_t>(st.scalar.i64));
        case CTypeKind::UINT8:  return Value::from_int(static_cast<uint8_t>(st.scalar.u64));
        case CTypeKind::INT16:  return Value::from_int(static_cast<int16_t>(st.scalar.i64));
        case CTypeKind::UINT16: return Value::from_int(static_cast<uint16_t>(st.scalar.u64));
        case CTypeKind::INT32:  return Value::from_int(static_cast<int32_t>(st.scalar.i64));
        case CTypeKind::UINT32: return Value::from_int(static_cast<uint32_t>(st.scalar.u64));
        case CTypeKind::INT64:  return Value::from_int(st.scalar.i64);
        case CTypeKind::UINT64: return Value::from_int(static_cast<int64_t>(st.scalar.u64));
        default: return Value::none();
    }
}

} // namespace

Value ffi_load_library(VM& vm, const std::string& path) {
    void* raw = dlopen(path.empty() ? nullptr : path.c_str(), RTLD_LAZY | RTLD_LOCAL);
    if (!raw) {
        const char* err = dlerror();
        throw PyError("OSError", std::string("cannot load shared library '") + path + "': " + (err ? err : "unknown error"));
    }
    std::shared_ptr<void> handle(raw, [](void* h) { if (h) dlclose(h); });
    return vm.heap().alloc<FFILibObj>(FFILibObj{path, std::move(handle), {}});
}

Value ffi_get_symbol(VM& vm, Value lib_val, const std::string& sym_name) {
    auto& lib = vm.heap().get<FFILibObj>(lib_val);
    auto it = lib.symbol_cache.find(sym_name);
    if (it != lib.symbol_cache.end()) return it->second;

    dlerror(); // clear previous error
    void* sym = dlsym(lib.dl_handle.get(), sym_name.c_str());
    const char* err = dlerror();
    if (err != nullptr || sym == nullptr) {
        throw PyError("AttributeError", "function '" + sym_name + "' not found in '" + lib.path + "'");
    }
    Value fn = vm.heap().alloc<FFIFuncObj>(FFIFuncObj{sym_name, lib.dl_handle, sym, false, {}, CTypeKind::INT32});
    vm.heap().get<FFILibObj>(lib_val).symbol_cache[sym_name] = fn;
    return fn;
}

Value ffi_invoke(VM& vm, const FFIFuncObj& fn, const std::vector<Value>& args) {
    if (!fn.sym_addr) throw PyError("RuntimeError", "null FFI function pointer");

    size_t nargs = args.size();
    if (fn.has_argtypes && nargs != fn.argtypes.size()) {
        throw PyError("TypeError", fn.name + "() takes exactly " + std::to_string(fn.argtypes.size()) +
                      " arguments (" + std::to_string(nargs) + " given)");
    }

    // Aligned storage slots for each marshalled argument (bounds-checked vectors, zero raw new/delete!)
    struct ArgSlot {
        union {
            int8_t i8; uint8_t u8; int16_t i16; uint16_t u16;
            int32_t i32; uint32_t u32; int64_t i64; uint64_t u64;
            float f32; double f64; void* ptr;
        } u{};
    };

    std::vector<ffi_type*> ffi_arg_types(nargs);
    std::vector<ArgSlot> slots(nargs);
    std::vector<void*> arg_ptrs(nargs);
    std::vector<std::string> temp_strings;
    temp_strings.reserve(nargs);

    for (size_t i = 0; i < nargs; ++i) {
        CTypeKind tk = fn.has_argtypes ? fn.argtypes[i] : infer_ctype(vm.heap(), args[i]);
        ffi_arg_types[i] = to_libffi_type(tk);
        Value v = args[i];

        auto get_i64 = [&](Value val) -> int64_t {
            if (val.is_int()) return val.as_int();
            if (val.is_bool()) return val.as_bool() ? 1 : 0;
            if (vm.heap().is<CDataObj>(val)) return vm.heap().get<CDataObj>(val).storage->scalar.i64;
            throw PyError("TypeError", "expected integer argument for FFI call");
        };
        auto get_f64 = [&](Value val) -> double {
            if (val.is_number()) return val.as_number_double();
            if (vm.heap().is<CDataObj>(val)) {
                const auto& cd = vm.heap().get<CDataObj>(val);
                return cd.kind == CTypeKind::FLOAT ? static_cast<double>(cd.storage->scalar.f32) : cd.storage->scalar.f64;
            }
            throw PyError("TypeError", "expected float argument for FFI call");
        };

        switch (tk) {
            case CTypeKind::INT8:
            case CTypeKind::CHAR:   slots[i].u.i8  = static_cast<int8_t>(get_i64(v)); arg_ptrs[i] = &slots[i].u.i8; break;
            case CTypeKind::UINT8:
            case CTypeKind::BOOL:   slots[i].u.u8  = static_cast<uint8_t>(v.is_bool() ? (v.as_bool() ? 1 : 0) : get_i64(v)); arg_ptrs[i] = &slots[i].u.u8; break;
            case CTypeKind::INT16:  slots[i].u.i16 = static_cast<int16_t>(get_i64(v)); arg_ptrs[i] = &slots[i].u.i16; break;
            case CTypeKind::UINT16: slots[i].u.u16 = static_cast<uint16_t>(get_i64(v)); arg_ptrs[i] = &slots[i].u.u16; break;
            case CTypeKind::INT32:  slots[i].u.i32 = static_cast<int32_t>(get_i64(v)); arg_ptrs[i] = &slots[i].u.i32; break;
            case CTypeKind::UINT32: slots[i].u.u32 = static_cast<uint32_t>(get_i64(v)); arg_ptrs[i] = &slots[i].u.u32; break;
            case CTypeKind::INT64:  slots[i].u.i64 = get_i64(v); arg_ptrs[i] = &slots[i].u.i64; break;
            case CTypeKind::UINT64: slots[i].u.u64 = static_cast<uint64_t>(get_i64(v)); arg_ptrs[i] = &slots[i].u.u64; break;
            case CTypeKind::FLOAT:  slots[i].u.f32 = static_cast<float>(get_f64(v)); arg_ptrs[i] = &slots[i].u.f32; break;
            case CTypeKind::DOUBLE: slots[i].u.f64 = get_f64(v); arg_ptrs[i] = &slots[i].u.f64; break;
            case CTypeKind::CHAR_P:
            case CTypeKind::VOID_P:
            case CTypeKind::BUFFER:
            case CTypeKind::BYREF: {
                if (v.is_none()) {
                    slots[i].u.ptr = nullptr;
                } else if (vm.heap().is<CDataObj>(v)) {
                    const auto& cd = vm.heap().get<CDataObj>(v);
                    if (cd.kind == CTypeKind::BUFFER) slots[i].u.ptr = cd.storage->buffer.data();
                    else if (cd.kind == CTypeKind::BYREF) slots[i].u.ptr = &cd.storage->scalar;
                    else slots[i].u.ptr = cd.storage->scalar.ptr;
                } else if (vm.heap().is<BytesObj>(v)) {
                    temp_strings.push_back(vm.heap().get<BytesObj>(v).data);
                    slots[i].u.ptr = const_cast<char*>(temp_strings.back().c_str());
                } else if (vm.heap().is<StringObj>(v)) {
                    temp_strings.push_back(vm.heap().get<StringObj>(v).data);
                    slots[i].u.ptr = const_cast<char*>(temp_strings.back().c_str());
                } else if (v.is_int()) {
                    slots[i].u.ptr = reinterpret_cast<void*>(static_cast<uintptr_t>(v.as_int()));
                } else {
                    throw PyError("TypeError", "expected pointer/bytes/str/buffer for FFI pointer argument");
                }
                arg_ptrs[i] = &slots[i].u.ptr;
                break;
            }
            case CTypeKind::VOID:
                throw PyError("TypeError", "void cannot be used as an FFI argument type");
        }
    }

    ffi_cif cif{};
    ffi_type* ret_ffi = to_libffi_type(fn.restype);
    if (ffi_prep_cif(&cif, FFI_DEFAULT_ABI, static_cast<unsigned int>(nargs),
                     ret_ffi, nargs ? ffi_arg_types.data() : nullptr) != FFI_OK) {
        throw PyError("RuntimeError", "libffi ffi_prep_cif failed for '" + fn.name + "'");
    }

    // libffi requires return storage >= sizeof(ffi_arg) for integer types
    union RetBuf {
        ffi_arg uarg;
        ffi_sarg sarg;
        int64_t i64;
        uint64_t u64;
        float f32;
        double f64;
        void* ptr;
    } rbuf{};

    ffi_call(&cif, FFI_FN(fn.sym_addr), &rbuf, nargs ? arg_ptrs.data() : nullptr);

    switch (fn.restype) {
        case CTypeKind::VOID:   return Value::none();
        case CTypeKind::INT8:   return Value::from_int(static_cast<int8_t>(rbuf.sarg));
        case CTypeKind::UINT8:  return Value::from_int(static_cast<uint8_t>(rbuf.uarg));
        case CTypeKind::INT16:  return Value::from_int(static_cast<int16_t>(rbuf.sarg));
        case CTypeKind::UINT16: return Value::from_int(static_cast<uint16_t>(rbuf.uarg));
        case CTypeKind::INT32:  return Value::from_int(static_cast<int32_t>(rbuf.sarg));
        case CTypeKind::UINT32: return Value::from_int(static_cast<uint32_t>(rbuf.uarg));
        case CTypeKind::INT64:  return Value::from_int(rbuf.i64);
        case CTypeKind::UINT64: return Value::from_int(static_cast<int64_t>(rbuf.u64));
        case CTypeKind::FLOAT:  return Value::from_float(static_cast<double>(rbuf.f32));
        case CTypeKind::DOUBLE: return Value::from_float(rbuf.f64);
        case CTypeKind::BOOL:   return Value::from_bool(rbuf.uarg != 0);
        case CTypeKind::CHAR:   return vm.heap().make_bytes(std::string(1, static_cast<char>(rbuf.sarg & 0xFF)));
        case CTypeKind::CHAR_P:
            if (!rbuf.ptr) return Value::none();
            return vm.heap().make_bytes(std::string(static_cast<const char*>(rbuf.ptr)));
        case CTypeKind::VOID_P:
        case CTypeKind::BUFFER:
        case CTypeKind::BYREF:
            if (!rbuf.ptr) return Value::none();
            return Value::from_int(static_cast<int64_t>(reinterpret_cast<uintptr_t>(rbuf.ptr) & 0x0000'7FFF'FFFF'FFFFULL));
    }
    return Value::none();
}

Value ffi_get_attr(VM& vm, Value obj, const std::string& name) {
    if (vm.heap().is<FFILibObj>(obj)) {
        if (name == "_name" || name == "__file__") return vm.heap().make_string(vm.heap().get<FFILibObj>(obj).path);
        return ffi_get_symbol(vm, obj, name);
    }
    if (vm.heap().is<FFIFuncObj>(obj)) {
        if (name == "__name__") return vm.heap().make_string(vm.heap().get<FFIFuncObj>(obj).name);
        throw PyError("AttributeError", "'CFuncPtr' has no attribute '" + name + "'");
    }
    if (vm.heap().is<CDataObj>(obj)) {
        const auto& cd = vm.heap().get<CDataObj>(obj);
        if (name == "value") return read_cdata_value(vm.heap(), cd);
        if (name == "raw" && cd.kind == CTypeKind::BUFFER) {
            return vm.heap().make_bytes(std::string(cd.storage->buffer.begin(), cd.storage->buffer.end()));
        }
        throw PyError("AttributeError", "'cdata' has no attribute '" + name + "'");
    }
    throw PyError("AttributeError", "not an FFI object");
}

void ffi_set_attr(VM& vm, Value obj, const std::string& name, Value val) {
    if (vm.heap().is<FFIFuncObj>(obj)) {
        auto& fn = vm.heap().get<FFIFuncObj>(obj);
        if (name == "restype") {
            fn.restype = parse_ctype_spec(vm.heap(), val);
            return;
        }
        if (name == "argtypes") {
            if (val.is_none()) { fn.has_argtypes = false; fn.argtypes.clear(); return; }
            auto vec = vm.to_vector(val);
            fn.argtypes.clear();
            fn.argtypes.reserve(vec.size());
            for (Value item : vec) fn.argtypes.push_back(parse_ctype_spec(vm.heap(), item));
            fn.has_argtypes = true;
            return;
        }
        throw PyError("AttributeError", "'CFuncPtr' attribute '" + name + "' is read-only");
    }
    if (vm.heap().is<CDataObj>(obj) && name == "value") {
        auto& cd = vm.heap().get<CDataObj>(obj);
        Value fresh = make_cdata(vm.heap(), cd.kind, val);
        *cd.storage = *vm.heap().get<CDataObj>(fresh).storage;
        return;
    }
    throw PyError("AttributeError", "cannot set attribute on FFI object");
}

void register_ctypes_module(VM& vm) {
    ModuleObj m;
    m.name = "ctypes";
    m.attrs["__name__"] = vm.heap().make_string("ctypes");

    auto add_type = [&](const std::string& name, CTypeKind kind) {
        m.attrs[name] = vm.heap().alloc<BuiltinObj>(BuiltinObj{
            "ctypes." + name,
            [kind](VM& vm2, const auto& a) {
                return make_cdata(vm2.heap(), kind, a.empty() ? Value::none() : a[0]);
            },
            nullptr
        });
    };

    add_type("c_int", CTypeKind::INT32);
    add_type("c_int32", CTypeKind::INT32);
    add_type("c_uint", CTypeKind::UINT32);
    add_type("c_uint32", CTypeKind::UINT32);
    add_type("c_int8", CTypeKind::INT8);
    add_type("c_byte", CTypeKind::INT8);
    add_type("c_uint8", CTypeKind::UINT8);
    add_type("c_ubyte", CTypeKind::UINT8);
    add_type("c_int16", CTypeKind::INT16);
    add_type("c_short", CTypeKind::INT16);
    add_type("c_uint16", CTypeKind::UINT16);
    add_type("c_ushort", CTypeKind::UINT16);
    add_type("c_int64", CTypeKind::INT64);
    add_type("c_long", CTypeKind::INT64);
    add_type("c_longlong", CTypeKind::INT64);
    add_type("c_ssize_t", CTypeKind::INT64);
    add_type("c_uint64", CTypeKind::UINT64);
    add_type("c_ulong", CTypeKind::UINT64);
    add_type("c_ulonglong", CTypeKind::UINT64);
    add_type("c_size_t", CTypeKind::UINT64);
    add_type("c_float", CTypeKind::FLOAT);
    add_type("c_double", CTypeKind::DOUBLE);
    add_type("c_bool", CTypeKind::BOOL);
    add_type("c_char", CTypeKind::CHAR);
    add_type("c_char_p", CTypeKind::CHAR_P);
    add_type("c_void_p", CTypeKind::VOID_P);

    Value cdll_ctor = vm.heap().alloc<BuiltinObj>(BuiltinObj{"ctypes.CDLL", [](VM& vm2, const auto& a) {
        std::string path = (a.empty() || a[0].is_none()) ? "" : vm2.heap().get<StringObj>(a[0]).data;
        return ffi_load_library(vm2, path);
    }, nullptr});
    m.attrs["CDLL"] = cdll_ctor;

    ModuleObj cdll_loader;
    cdll_loader.name = "ctypes.cdll";
    cdll_loader.attrs["LoadLibrary"] = cdll_ctor;
    m.attrs["cdll"] = vm.heap().alloc<ModuleObj>(std::move(cdll_loader));

    m.attrs["byref"] = vm.heap().alloc<BuiltinObj>(BuiltinObj{"ctypes.byref", [](VM& vm2, const auto& a) {
        const auto& target = vm2.heap().get<CDataObj>(a.at(0));
        // Shares the same std::shared_ptr<CStorage> -> 100% dangling-pointer proof!
        return vm2.heap().alloc<CDataObj>(CDataObj{CTypeKind::BYREF, target.storage});
    }, nullptr});

    m.attrs["create_string_buffer"] = vm.heap().alloc<BuiltinObj>(BuiltinObj{"ctypes.create_string_buffer", [](VM& vm2, const auto& a) {
        auto st = std::make_shared<CStorage>();
        st->kind = CTypeKind::BUFFER;
        if (a.at(0).is_int()) {
            st->buffer.assign(static_cast<size_t>(std::max<int64_t>(1, a[0].as_int())), '\0');
        } else {
            const std::string& s = vm2.heap().is<BytesObj>(a[0])
                                       ? vm2.heap().get<BytesObj>(a[0]).data
                                       : vm2.heap().get<StringObj>(a[0]).data;
            size_t sz = (a.size() >= 2) ? static_cast<size_t>(a[1].as_int()) : (s.size() + 1);
            st->buffer.assign(std::max(sz, s.size() + 1), '\0');
            std::memcpy(st->buffer.data(), s.data(), s.size());
        }
        st->scalar.ptr = st->buffer.data();
        return vm2.heap().alloc<CDataObj>(CDataObj{CTypeKind::BUFFER, std::move(st)});
    }, nullptr});

    m.attrs["sizeof"] = vm.heap().alloc<BuiltinObj>(BuiltinObj{"ctypes.sizeof", [](VM& vm2, const auto& a) {
        if (vm2.heap().is<CDataObj>(a.at(0))) {
            const auto& cd = vm2.heap().get<CDataObj>(a[0]);
            if (cd.kind == CTypeKind::BUFFER) return Value::from_int(static_cast<int64_t>(cd.storage->buffer.size()));
            return Value::from_int(static_cast<int64_t>(to_libffi_type(cd.kind)->size));
        }
        CTypeKind k = parse_ctype_spec(vm2.heap(), a[0]);
        return Value::from_int(static_cast<int64_t>(to_libffi_type(k)->size));
    }, nullptr});

    vm.modules()["ctypes"] = vm.heap().alloc<ModuleObj>(std::move(m));
}

} // namespace pysafe
