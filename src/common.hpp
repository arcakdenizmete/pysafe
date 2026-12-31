#pragma once

#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>

namespace pysafe {

struct SourceLoc {
    uint32_t line = 1;
    uint32_t col = 1;
};

class PyError : public std::runtime_error {
public:
    std::string type_name;
    uint32_t line;

    PyError(std::string type, std::string msg, uint32_t ln = 0)
        : std::runtime_error(std::move(msg)), type_name(std::move(type)), line(ln) {}
};

// 48-bit signed integer limits for inline NaN-boxed representation.
constexpr int64_t INT48_MIN_VAL = -(int64_t(1) << 47);
constexpr int64_t INT48_MAX_VAL = (int64_t(1) << 47) - 1;

inline bool fits_int48(int64_t v) noexcept {
    return v >= INT48_MIN_VAL && v <= INT48_MAX_VAL;
}

// Overflow-safe arithmetic helpers (zero signed-overflow UB).
inline bool safe_add_i64(int64_t a, int64_t b, int64_t& out) noexcept {
    if (__builtin_add_overflow(a, b, &out)) return false;
    return fits_int48(out);
}

inline bool safe_sub_i64(int64_t a, int64_t b, int64_t& out) noexcept {
    if (__builtin_sub_overflow(a, b, &out)) return false;
    return fits_int48(out);
}

inline bool safe_mul_i64(int64_t a, int64_t b, int64_t& out) noexcept {
    if (__builtin_mul_overflow(a, b, &out)) return false;
    return fits_int48(out);
}

// Python-style floor division and modulo (sign follows divisor).
inline int64_t py_floordiv(int64_t a, int64_t b) {
    if (b == 0) throw PyError("ZeroDivisionError", "integer division or modulo by zero");
    int64_t q = a / b;
    int64_t r = a % b;
    if ((r != 0) && ((r < 0) != (b < 0))) {
        --q;
    }
    return q;
}

inline int64_t py_mod(int64_t a, int64_t b) {
    if (b == 0) throw PyError("ZeroDivisionError", "integer modulo by zero");
    int64_t r = a % b;
    if ((r != 0) && ((r < 0) != (b < 0))) {
        r += b;
    }
    return r;
}

} // namespace pysafe
