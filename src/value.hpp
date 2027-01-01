#pragma once

#include "common.hpp"

#include <bit>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <variant>
#include <vector>

namespace pysafe {

struct Chunk;
class VM;
class Heap;

struct ObjRef {
    uint32_t index = 0;
    uint16_t generation = 0;

    bool operator==(const ObjRef&) const noexcept = default;
};

// 64-bit NaN-boxed Value:
// - Normal IEEE-754 double (including canonical positive quiet NaN)
// - Immediate None, bool, 48-bit signed int (zero heap allocation!)
// - Generational ObjRef (32-bit index + 16-bit generation) for GC-managed heap objects
class Value {
public:
    static constexpr uint64_t CANONICAL_NAN  = 0x7FF8'0000'0000'0000ULL;
    static constexpr uint64_t TAG_BASE       = 0xFFF8'0000'0000'0000ULL;
    static constexpr uint64_t TAG_MASK       = 0xFFFF'0000'0000'0000ULL;
    static constexpr uint64_t PAYLOAD_MASK   = 0x0000'FFFF'FFFF'FFFFULL;

    static constexpr uint64_t TAG_NONE_PREFIX = 0xFFF8'0000'0000'0000ULL;
    static constexpr uint64_t TAG_BOOL_PREFIX = 0xFFF9'0000'0000'0000ULL;
    static constexpr uint64_t TAG_INT_PREFIX  = 0xFFFA'0000'0000'0000ULL;
    static constexpr uint64_t TAG_OBJ_PREFIX  = 0xFFFB'0000'0000'0000ULL;

    constexpr Value() noexcept : bits_(TAG_NONE_PREFIX) {}

    static constexpr Value none() noexcept { return Value(TAG_NONE_PREFIX); }
    static constexpr Value from_bool(bool b) noexcept {
        return Value(TAG_BOOL_PREFIX | (b ? 1ULL : 0ULL));
    }
    static constexpr Value from_int(int64_t v) noexcept {
        return Value(TAG_INT_PREFIX | (static_cast<uint64_t>(v) & PAYLOAD_MASK));
    }
    static Value from_float(double d) noexcept {
        if (std::isnan(d)) return Value(CANONICAL_NAN);
        return Value(std::bit_cast<uint64_t>(d));
    }
    static constexpr Value from_obj(ObjRef ref) noexcept {
        uint64_t payload = (static_cast<uint64_t>(ref.generation) << 32) |
                           static_cast<uint64_t>(ref.index);
        return Value(TAG_OBJ_PREFIX | payload);
    }

    constexpr bool is_float() const noexcept { return (bits_ & TAG_BASE) != TAG_BASE; }
    constexpr bool is_none() const noexcept { return bits_ == TAG_NONE_PREFIX; }
    constexpr bool is_bool() const noexcept { return (bits_ & TAG_MASK) == TAG_BOOL_PREFIX; }
    constexpr bool is_int() const noexcept { return (bits_ & TAG_MASK) == TAG_INT_PREFIX; }
    constexpr bool is_obj() const noexcept { return (bits_ & TAG_MASK) == TAG_OBJ_PREFIX; }
    constexpr bool is_number() const noexcept { return is_int() || is_float() || is_bool(); }

    constexpr bool as_bool() const noexcept { return (bits_ & 1ULL) != 0; }
    constexpr int64_t as_int() const noexcept {
        return static_cast<int64_t>(bits_ << 16) >> 16;
    }
    double as_float() const noexcept {
        return std::bit_cast<double>(bits_);
    }
    double as_number_double() const noexcept {
        if (is_float()) return as_float();
        if (is_int()) return static_cast<double>(as_int());
        if (is_bool()) return as_bool() ? 1.0 : 0.0;
        return 0.0;
    }
    constexpr ObjRef as_obj() const noexcept {
        return ObjRef{
            static_cast<uint32_t>(bits_ & 0xFFFF'FFFFULL),
            static_cast<uint16_t>((bits_ >> 32) & 0xFFFFULL)
        };
    }

    constexpr uint64_t raw_bits() const noexcept { return bits_; }
    constexpr bool raw_equal(Value other) const noexcept { return bits_ == other.bits_; }

private:
    explicit constexpr Value(uint64_t b) noexcept : bits_(b) {}
    uint64_t bits_;
};

// ---------------- Heap Object Types ----------------

struct StringObj {
    std::string data;
    uint64_t hash = 0;
};

struct BytesObj {
    std::string data;
    uint64_t hash = 0;
};

struct ListObj {
    std::vector<Value> items;
};

struct TupleObj {
    std::vector<Value> items;
};

struct DictEntry {
    Value key;
    Value value;
    bool occupied = true;
};

struct DictObj {
    std::vector<DictEntry> entries;
    std::unordered_map<uint64_t, std::vector<size_t>> buckets;
    size_t live_count = 0;
};

struct SetEntry {
    Value key;
    bool occupied = true;
};

struct SetObj {
    std::vector<SetEntry> entries;
    std::unordered_map<uint64_t, std::vector<size_t>> buckets;
    size_t live_count = 0;
};

struct CellObj {
    Value value = Value::none();
};

struct FunctionObj {
    std::string name;
    std::vector<std::string> params;
    std::vector<Value> defaults;
    bool has_varargs = false;
    bool has_varkwargs = false;
    int varargs_slot = -1;
    int varkwargs_slot = -1;
    bool is_generator = false;
    bool is_async = false;
    uint16_t local_count = 0;
    std::shared_ptr<Chunk> chunk;
    std::vector<Value> cells;       // captured CellObj values for closures
    ObjRef module_ref{};            // ModuleObj whose attrs act as globals (gen==0 -> main VM globals)
};

struct GeneratorObj {
    std::shared_ptr<Chunk> chunk;
    size_t ip = 0;
    std::vector<Value> locals;
    std::vector<Value> eval_stack;
    std::vector<Value> cells;
    ObjRef module_ref{};
    bool finished = false;
    bool is_coroutine = false;
    Value return_value = Value::none();
};

using NativeFn = std::function<Value(VM&, const std::vector<Value>&)>;
using NativeKwFn = std::function<Value(VM&, const std::vector<Value>&,
                                       const std::vector<std::pair<std::string, Value>>&)>;

struct BuiltinObj {
    std::string name;
    NativeFn fn;
    NativeKwFn kw_fn = nullptr;
};

struct ClassObj {
    std::string name;
    std::vector<ObjRef> bases;
    std::unordered_map<std::string, Value> methods;
    std::unordered_map<std::string, Value> class_attrs;
};

struct InstanceObj {
    ObjRef klass;
    std::unordered_map<std::string, Value> fields;
};

struct BoundMethodObj {
    Value receiver;
    Value method;
};

struct SuperObj {
    ObjRef start_class;
    Value instance;
};

struct StaticMethodObj { Value fn; };
struct ClassMethodObj { Value fn; };
struct PropertyObj { Value fget; Value fset; };
struct EllipsisObj {};
struct ComplexObj { double real = 0.0; double imag = 0.0; };
struct SliceObj { Value start = Value::none(); Value stop = Value::none(); Value step = Value::none(); };

// Memory-safe FFI objects (libffi + dlopen/dlsym, zero raw owning pointers)
enum class CTypeKind : uint8_t {
    VOID = 0,
    INT8, UINT8, INT16, UINT16, INT32, UINT32, INT64, UINT64,
    FLOAT, DOUBLE, BOOL, CHAR, CHAR_P, VOID_P, BUFFER, BYREF
};

struct CStorage {
    CTypeKind kind = CTypeKind::INT32;
    union {
        int64_t i64;
        uint64_t u64;
        double f64;
        float f32;
        void* ptr;
    } scalar{};
    std::vector<char> buffer; // for CHAR_P / create_string_buffer
};

struct CDataObj {
    CTypeKind kind = CTypeKind::INT32;
    std::shared_ptr<CStorage> storage;
};

struct FFILibObj {
    std::string path;
    std::shared_ptr<void> dl_handle; // RAII dlclose deleter
    std::unordered_map<std::string, Value> symbol_cache;
};

struct FFIFuncObj {
    std::string name;
    std::shared_ptr<void> dl_handle; // keeps .so alive as long as func exists
    void* sym_addr = nullptr;
    bool has_argtypes = false;
    std::vector<CTypeKind> argtypes;
    CTypeKind restype = CTypeKind::INT32; // Python ctypes default restype is c_int!
};

struct RangeObj {
    int64_t start = 0;
    int64_t stop = 0;
    int64_t step = 1;
    int64_t length() const noexcept;
};

struct ModuleObj {
    std::string name;
    std::string file_path;
    std::unordered_map<std::string, Value> attrs;
};

struct IteratorObj {
    Value iterable;
    size_t index = 0;
};

using ObjVariant = std::variant<
    std::monostate,
    StringObj,
    BytesObj,
    ListObj,
    TupleObj,
    DictObj,
    SetObj,
    CellObj,
    FunctionObj,
    GeneratorObj,
    BuiltinObj,
    ClassObj,
    InstanceObj,
    BoundMethodObj,
    SuperObj,
    StaticMethodObj,
    ClassMethodObj,
    PropertyObj,
    EllipsisObj,
    ComplexObj,
    SliceObj,
    CDataObj,
    FFILibObj,
    FFIFuncObj,
    RangeObj,
    ModuleObj,
    IteratorObj
>;

// ---------------- Generational Arena + Mark-and-Sweep GC ----------------

class Heap {
public:
    struct Slot {
        ObjVariant data;
        uint16_t generation = 1;
        bool alive = false;
        bool marked = false;
    };

    Heap() { slots_.reserve(4096); }

    template <typename T, typename... Args>
    Value alloc(Args&&... args) {
        uint32_t idx = 0;
        if (!free_slots_.empty()) {
            idx = free_slots_.back();
            free_slots_.pop_back();
            Slot& s = slots_[idx];
            s.data.emplace<T>(std::forward<Args>(args)...);
            s.alive = true;
            s.marked = false;
            ++live_objects_;
            return Value::from_obj(ObjRef{idx, s.generation});
        }
        idx = static_cast<uint32_t>(slots_.size());
        Slot s;
        s.data.emplace<T>(std::forward<Args>(args)...);
        s.generation = 1;
        s.alive = true;
        s.marked = false;
        slots_.push_back(std::move(s));
        ++live_objects_;
        return Value::from_obj(ObjRef{idx, 1});
    }

    Value make_string(std::string s);
    Value make_bytes(std::string b);

    template <typename T>
    bool is(Value v) const noexcept {
        if (!v.is_obj()) return false;
        ObjRef ref = v.as_obj();
        if (ref.index >= slots_.size()) return false;
        const Slot& s = slots_[ref.index];
        return s.alive && s.generation == ref.generation && std::holds_alternative<T>(s.data);
    }

    template <typename T>
    T& get(Value v) {
        if (!v.is_obj()) throw PyError("TypeError", "expected heap object");
        return get<T>(v.as_obj());
    }

    template <typename T>
    const T& get(Value v) const {
        if (!v.is_obj()) throw PyError("TypeError", "expected heap object");
        return get<T>(v.as_obj());
    }

    template <typename T>
    T& get(ObjRef ref) {
        if (ref.index >= slots_.size()) {
            throw PyError("RuntimeError", "invalid object handle (out of bounds)");
        }
        Slot& s = slots_[ref.index];
        if (!s.alive || s.generation != ref.generation) {
            throw PyError("RuntimeError", "dangling object handle detected");
        }
        auto* ptr = std::get_if<T>(&s.data);
        if (!ptr) throw PyError("TypeError", "object type mismatch");
        return *ptr;
    }

    template <typename T>
    const T& get(ObjRef ref) const {
        if (ref.index >= slots_.size()) {
            throw PyError("RuntimeError", "invalid object handle (out of bounds)");
        }
        const Slot& s = slots_[ref.index];
        if (!s.alive || s.generation != ref.generation) {
            throw PyError("RuntimeError", "dangling object handle detected");
        }
        const auto* ptr = std::get_if<T>(&s.data);
        if (!ptr) throw PyError("TypeError", "object type mismatch");
        return *ptr;
    }

    const ObjVariant& get_variant(ObjRef ref) const {
        if (ref.index >= slots_.size()) throw PyError("RuntimeError", "invalid object handle");
        const Slot& s = slots_[ref.index];
        if (!s.alive || s.generation != ref.generation) {
            throw PyError("RuntimeError", "dangling object handle detected");
        }
        return s.data;
    }

    bool is_truthy(Value v) const;
    // Hook letting the VM evaluate __bool__/__len__ on user-defined instances.
    using TruthHook = bool (*)(void* ctx, Value v, bool& result);
    void set_truth_hook(TruthHook h, void* ctx) noexcept { truth_hook_ = h; truth_ctx_ = ctx; }
    TruthHook truth_hook_ = nullptr;
    void* truth_ctx_ = nullptr;
    bool values_equal(Value a, Value b) const;
    uint64_t hash_value(Value v) const;
    std::string to_string(Value v, bool repr_mode = false) const;
    std::string type_name(Value v) const;

    // Dict helpers
    bool dict_get(const DictObj& d, Value key, Value& out) const;
    void dict_set(DictObj& d, Value key, Value val);
    bool dict_del(DictObj& d, Value key);

    // Set helpers
    bool set_has(const SetObj& s, Value key) const;
    void set_add(SetObj& s, Value key);
    bool set_remove(SetObj& s, Value key);

    // Garbage collection
    bool should_gc() const noexcept { return live_objects_ >= gc_threshold_; }
    void mark_value(Value v);
    void mark_ref(ObjRef ref);
    void sweep();

    size_t live_objects() const noexcept { return live_objects_; }
    size_t gc_runs() const noexcept { return gc_runs_; }

private:
    std::vector<Slot> slots_;
    std::vector<uint32_t> free_slots_;
    std::vector<uint32_t> gray_stack_;
    size_t live_objects_ = 0;
    size_t gc_threshold_ = 16384;
    size_t gc_runs_ = 0;

    void trace_gray();
};

} // namespace pysafe
