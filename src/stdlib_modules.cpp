#include "ffi_bridge.hpp"
#include "pkg_manager.hpp"
#include "vm.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <numeric>
#include <random>
#include <regex>
#include <sstream>
#include <thread>
#include <zlib.h>

namespace fs = std::filesystem;

namespace pysafe {

namespace {

// Pure C++23 SHA-256 implementation (zero external dependencies)
std::string sha256_hex(const std::string& input) {
    static constexpr std::array<uint32_t, 64> K = {
        0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
        0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
        0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
        0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
        0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
        0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
        0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
        0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2
    };
    auto rotr = [](uint32_t x, uint32_t n) { return (x >> n) | (x << (32 - n)); };
    uint32_t h[8] = {
        0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
        0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19
    };

    std::vector<uint8_t> msg(input.begin(), input.end());
    uint64_t bit_len = static_cast<uint64_t>(msg.size()) * 8;
    msg.push_back(0x80);
    while ((msg.size() % 64) != 56) msg.push_back(0x00);
    for (int i = 7; i >= 0; --i) msg.push_back(static_cast<uint8_t>((bit_len >> (i * 8)) & 0xFF));

    for (size_t chunk = 0; chunk < msg.size(); chunk += 64) {
        uint32_t w[64];
        for (int i = 0; i < 16; ++i) {
            w[i] = (uint32_t(msg[chunk + i * 4]) << 24) |
                   (uint32_t(msg[chunk + i * 4 + 1]) << 16) |
                   (uint32_t(msg[chunk + i * 4 + 2]) << 8) |
                   uint32_t(msg[chunk + i * 4 + 3]);
        }
        for (int i = 16; i < 64; ++i) {
            uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 64; ++i) {
            uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
            uint32_t ch = (e & f) ^ ((~e) & g);
            uint32_t temp1 = hh + S1 + ch + K[i] + w[i];
            uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
            uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            uint32_t temp2 = S0 + maj;
            hh = g; g = f; f = e; e = d + temp1;
            d = c; c = b; b = a; a = temp1 + temp2;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d;
        h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    }

    std::ostringstream oss;
    for (int i = 0; i < 8; ++i) oss << std::hex << std::setw(8) << std::setfill('0') << h[i];
    return oss.str();
}

// Pure C++23 JSON serializer & parser
std::string json_escape(const std::string& s) {
    std::string out = "\"";
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default: out.push_back(static_cast<char>(c)); break;
        }
    }
    out.push_back('"');
    return out;
}

std::string json_dumps_impl(const Heap& heap, Value v) {
    if (v.is_none()) return "null";
    if (v.is_bool()) return v.as_bool() ? "true" : "false";
    if (v.is_int()) return std::to_string(v.as_int());
    if (v.is_float()) return heap.to_string(v, false);
    if (heap.is<StringObj>(v)) return json_escape(heap.get<StringObj>(v).data);
    if (heap.is<ListObj>(v) || heap.is<TupleObj>(v)) {
        const auto& items = heap.is<ListObj>(v) ? heap.get<ListObj>(v).items : heap.get<TupleObj>(v).items;
        std::string out = "[";
        for (size_t i = 0; i < items.size(); ++i) {
            if (i > 0) out += ", ";
            out += json_dumps_impl(heap, items[i]);
        }
        out += "]";
        return out;
    }
    if (heap.is<DictObj>(v)) {
        const auto& d = heap.get<DictObj>(v);
        std::string out = "{";
        bool first = true;
        for (const auto& e : d.entries) {
            if (!e.occupied) continue;
            if (!first) out += ", ";
            first = false;
            out += json_escape(heap.to_string(e.key, false)) + ": " + json_dumps_impl(heap, e.value);
        }
        out += "}";
        return out;
    }
    throw PyError("TypeError", "Object of type " + heap.type_name(v) + " is not JSON serializable");
}

struct JsonParser {
    const std::string& s;
    size_t p = 0;
    Heap& heap;

    void skip_ws() { while (p < s.size() && std::isspace(static_cast<unsigned char>(s[p]))) ++p; }

    std::string parse_str() {
        ++p; // '"'
        std::string out;
        while (p < s.size() && s[p] != '"') {
            if (s[p] == '\\' && p + 1 < s.size()) {
                ++p;
                switch (s[p++]) {
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/': out.push_back('/'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    default: out.push_back(s[p - 1]); break;
                }
            } else {
                out.push_back(s[p++]);
            }
        }
        if (p < s.size()) ++p;
        return out;
    }

    Value parse_val() {
        skip_ws();
        if (p >= s.size()) throw PyError("ValueError", "unexpected end of JSON");
        char c = s[p];
        if (c == '"') return heap.make_string(parse_str());
        if (c == '[') {
            ++p;
            std::vector<Value> items;
            skip_ws();
            if (p < s.size() && s[p] == ']') { ++p; return heap.alloc<ListObj>(ListObj{std::move(items)}); }
            while (p < s.size()) {
                items.push_back(parse_val());
                skip_ws();
                if (p < s.size() && s[p] == ',') { ++p; continue; }
                if (p < s.size() && s[p] == ']') { ++p; break; }
                throw PyError("ValueError", "invalid JSON array");
            }
            return heap.alloc<ListObj>(ListObj{std::move(items)});
        }
        if (c == '{') {
            ++p;
            Value d = heap.alloc<DictObj>();
            skip_ws();
            if (p < s.size() && s[p] == '}') { ++p; return d; }
            while (p < s.size()) {
                skip_ws();
                Value k = heap.make_string(parse_str());
                skip_ws();
                if (p >= s.size() || s[p] != ':') throw PyError("ValueError", "expected ':' in JSON object");
                ++p;
                Value v = parse_val();
                heap.dict_set(heap.get<DictObj>(d), k, v);
                skip_ws();
                if (p < s.size() && s[p] == ',') { ++p; continue; }
                if (p < s.size() && s[p] == '}') { ++p; break; }
                throw PyError("ValueError", "invalid JSON object");
            }
            return d;
        }
        if (s.compare(p, 4, "true") == 0) { p += 4; return Value::from_bool(true); }
        if (s.compare(p, 5, "false") == 0) { p += 5; return Value::from_bool(false); }
        if (s.compare(p, 4, "null") == 0) { p += 4; return Value::none(); }
        size_t start = p;
        bool is_float = false;
        if (s[p] == '-') ++p;
        while (p < s.size() && (std::isdigit(static_cast<unsigned char>(s[p])) || s[p] == '.' || s[p] == 'e' || s[p] == 'E' || s[p] == '+' || s[p] == '-')) {
            if (s[p] == '.' || s[p] == 'e' || s[p] == 'E') is_float = true;
            ++p;
        }
        std::string num = s.substr(start, p - start);
        if (is_float) return Value::from_float(std::stod(num));
        return Value::from_int(std::stoll(num));
    }
};

// Base64 helpers
std::string b64_encode(const std::string& in) {
    static constexpr char T[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    int val = 0, valb = -6;
    for (unsigned char c : in) {
        val = (val << 8) + c;
        valb += 8;
        while (valb >= 0) { out.push_back(T[(val >> valb) & 0x3F]); valb -= 6; }
    }
    if (valb > -6) out.push_back(T[((val << 8) >> (valb + 8)) & 0x3F]);
    while (out.size() % 4) out.push_back('=');
    return out;
}

std::string b64_decode(const std::string& in) {
    std::array<int, 256> T;
    T.fill(-1);
    const char* alpha = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    for (int i = 0; i < 64; ++i) T[static_cast<unsigned char>(alpha[i])] = i;
    std::string out;
    int val = 0, valb = -8;
    for (unsigned char c : in) {
        if (T[c] == -1) { if (c == '=') break; continue; }
        val = (val << 6) + T[c];
        valb += 6;
        if (valb >= 0) { out.push_back(static_cast<char>((val >> valb) & 0xFF)); valb -= 8; }
    }
    return out;
}

std::mt19937_64& global_rng() {
    static std::mt19937_64 rng(std::random_device{}());
    return rng;
}

} // namespace

void VM::register_stdlib_modules() {
    auto add_mod = [&](const std::string& name, auto builder) {
        ModuleObj m;
        m.name = name;
        m.attrs["__name__"] = heap_.make_string(name);
        builder(m);
        modules_[name] = heap_.alloc<ModuleObj>(std::move(m));
    };

    // 1. math
    add_mod("math", [&](ModuleObj& m) {
        m.attrs["pi"] = Value::from_float(3.14159265358979323846);
        m.attrs["e"] = Value::from_float(2.71828182845904523536);
        m.attrs["tau"] = Value::from_float(6.28318530717958647692);
        m.attrs["inf"] = Value::from_float(std::numeric_limits<double>::infinity());
        m.attrs["nan"] = Value::from_float(std::numeric_limits<double>::quiet_NaN());
        auto f = [&](const std::string& n, NativeFn fn) { m.attrs[n] = heap_.alloc<BuiltinObj>(BuiltinObj{"math." + n, std::move(fn)}); };
        f("sqrt", [](VM&, const auto& a) { return Value::from_float(std::sqrt(a.at(0).as_number_double())); });
        f("sin", [](VM&, const auto& a) { return Value::from_float(std::sin(a.at(0).as_number_double())); });
        f("cos", [](VM&, const auto& a) { return Value::from_float(std::cos(a.at(0).as_number_double())); });
        f("tan", [](VM&, const auto& a) { return Value::from_float(std::tan(a.at(0).as_number_double())); });
        f("asin", [](VM&, const auto& a) { return Value::from_float(std::asin(a.at(0).as_number_double())); });
        f("acos", [](VM&, const auto& a) { return Value::from_float(std::acos(a.at(0).as_number_double())); });
        f("atan", [](VM&, const auto& a) { return Value::from_float(std::atan(a.at(0).as_number_double())); });
        f("atan2", [](VM&, const auto& a) { return Value::from_float(std::atan2(a.at(0).as_number_double(), a.at(1).as_number_double())); });
        f("floor", [](VM&, const auto& a) { return Value::from_int(static_cast<int64_t>(std::floor(a.at(0).as_number_double()))); });
        f("ceil", [](VM&, const auto& a) { return Value::from_int(static_cast<int64_t>(std::ceil(a.at(0).as_number_double()))); });
        f("trunc", [](VM&, const auto& a) { return Value::from_int(static_cast<int64_t>(std::trunc(a.at(0).as_number_double()))); });
        f("fabs", [](VM&, const auto& a) { return Value::from_float(std::fabs(a.at(0).as_number_double())); });
        f("log", [](VM&, const auto& a) {
            double v = std::log(a.at(0).as_number_double());
            return Value::from_float(a.size() >= 2 ? v / std::log(a[1].as_number_double()) : v);
        });
        f("log2", [](VM&, const auto& a) { return Value::from_float(std::log2(a.at(0).as_number_double())); });
        f("log10", [](VM&, const auto& a) { return Value::from_float(std::log10(a.at(0).as_number_double())); });
        f("exp", [](VM&, const auto& a) { return Value::from_float(std::exp(a.at(0).as_number_double())); });
        f("pow", [](VM&, const auto& a) { return Value::from_float(std::pow(a.at(0).as_number_double(), a.at(1).as_number_double())); });
        f("gcd", [](VM&, const auto& a) { return Value::from_int(std::gcd(a.at(0).as_int(), a.at(1).as_int())); });
        f("lcm", [](VM&, const auto& a) { return Value::from_int(std::lcm(a.at(0).as_int(), a.at(1).as_int())); });
        f("isnan", [](VM&, const auto& a) { return Value::from_bool(std::isnan(a.at(0).as_number_double())); });
        f("isinf", [](VM&, const auto& a) { return Value::from_bool(std::isinf(a.at(0).as_number_double())); });
        f("isfinite", [](VM&, const auto& a) { return Value::from_bool(std::isfinite(a.at(0).as_number_double())); });
        f("factorial", [](VM&, const auto& a) {
            int64_t n = a.at(0).as_int();
            if (n < 0) throw PyError("ValueError", "factorial() not defined for negative values");
            int64_t r = 1;
            for (int64_t i = 2; i <= n; ++i) r *= i;
            return Value::from_int(r);
        });
    });

    // 2. time
    add_mod("time", [&](ModuleObj& m) {
        auto f = [&](const std::string& n, NativeFn fn) { m.attrs[n] = heap_.alloc<BuiltinObj>(BuiltinObj{"time." + n, std::move(fn)}); };
        f("time", [](VM&, const auto&) {
            return Value::from_float(std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count());
        });
        f("perf_counter", [](VM&, const auto&) {
            return Value::from_float(std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count());
        });
        f("monotonic", [](VM&, const auto&) {
            return Value::from_float(std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count());
        });
        f("sleep", [](VM&, const auto& a) {
            double s = a.at(0).as_number_double();
            if (s > 0) std::this_thread::sleep_for(std::chrono::duration<double>(s));
            return Value::none();
        });
    });

    // 3. sys
    add_mod("sys", [&](ModuleObj& m) {
        m.attrs["version"] = heap_.make_string("3.14.0 (PySafeVM C++23)");
        m.attrs["version_info"] = heap_.alloc<TupleObj>(TupleObj{{Value::from_int(3), Value::from_int(14), Value::from_int(0)}});
        m.attrs["platform"] = heap_.make_string("linux");
        m.attrs["maxsize"] = Value::from_int(INT48_MAX_VAL);
        m.attrs["argv"] = heap_.alloc<ListObj>();
        std::vector<Value> paths;
        for (const auto& p : search_paths_) paths.push_back(heap_.make_string(p));
        m.attrs["path"] = heap_.alloc<ListObj>(ListObj{std::move(paths)});
        m.attrs["exit"] = heap_.alloc<BuiltinObj>(BuiltinObj{"sys.exit", [](VM&, const auto& a) -> Value {
            int code = a.empty() ? 0 : static_cast<int>(a[0].as_int());
            std::exit(code);
        }});
        m.attrs["intern"] = heap_.alloc<BuiltinObj>(BuiltinObj{"sys.intern", [](VM&, const auto& a) -> Value {
            return a.at(0);
        }});
    });

    // zlib (native C++23 wrapper over libz — zero libpython!)
    add_mod("zlib", [&](ModuleObj& m) {
        m.attrs["MAX_WBITS"] = Value::from_int(MAX_WBITS);
        m.attrs["decompress"] = heap_.alloc<BuiltinObj>(BuiltinObj{"zlib.decompress", [](VM& vm, const auto& a) -> Value {
            const std::string& src = vm.heap().is<BytesObj>(a.at(0))
                                         ? vm.heap().get<BytesObj>(a[0]).data
                                         : vm.heap().get<StringObj>(a[0]).data;
            int wbits = (a.size() >= 2) ? static_cast<int>(a[1].as_int()) : MAX_WBITS;
            z_stream zs{};
            if (inflateInit2(&zs, wbits) != Z_OK) throw PyError("RuntimeError", "zlib inflateInit2 failed");
            zs.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(src.data()));
            zs.avail_in = static_cast<uInt>(src.size());
            std::string out;
            char buf[8192];
            int ret = Z_OK;
            while (ret == Z_OK) {
                zs.next_out = reinterpret_cast<Bytef*>(buf);
                zs.avail_out = sizeof(buf);
                ret = inflate(&zs, Z_NO_FLUSH);
                if (ret != Z_OK && ret != Z_STREAM_END) {
                    inflateEnd(&zs);
                    throw PyError("RuntimeError", "zlib decompression error");
                }
                out.append(buf, sizeof(buf) - zs.avail_out);
            }
            inflateEnd(&zs);
            return vm.heap().make_bytes(std::move(out));
        }});
    });

    // pkgutil & importlib.resources (direct filesystem package resource reading!)
    auto read_pkg_resource = [](VM& vm, const auto& a) -> Value {
        std::string pkg = vm.heap().get<StringObj>(a.at(0)).data;
        std::string res = vm.heap().get<StringObj>(a.at(1)).data;
        fs::path rel;
        std::stringstream ss(pkg);
        std::string part;
        while (std::getline(ss, part, '.')) if (!part.empty()) rel /= part;
        rel /= res;
        std::error_code ec;
        for (const auto& root : vm.search_paths()) {
            fs::path p = fs::path(root) / rel;
            if (fs::exists(p, ec) && fs::is_regular_file(p, ec)) {
                std::ifstream ifs(p, std::ios::binary);
                std::ostringstream oss;
                oss << ifs.rdbuf();
                return vm.heap().make_bytes(oss.str());
            }
        }
        throw PyError("FileNotFoundError", "resource not found: " + pkg + "/" + res);
    };
    add_mod("pkgutil", [&](ModuleObj& m) {
        m.attrs["get_data"] = heap_.alloc<BuiltinObj>(BuiltinObj{"pkgutil.get_data", read_pkg_resource});
    });
    add_mod("importlib.resources", [&](ModuleObj& m) {
        m.attrs["read_binary"] = heap_.alloc<BuiltinObj>(BuiltinObj{"importlib.resources.read_binary", read_pkg_resource});
    });
    add_mod("importlib", [&](ModuleObj& m) {
        m.attrs["resources"] = modules_["importlib.resources"];
    });

    // 4. os & os.path
    add_mod("os.path", [&](ModuleObj& m) {
        auto f = [&](const std::string& n, NativeFn fn) { m.attrs[n] = heap_.alloc<BuiltinObj>(BuiltinObj{"os.path." + n, std::move(fn)}); };
        f("join", [](VM& vm, const auto& a) {
            fs::path p;
            for (Value v : a) p /= vm.heap().get<StringObj>(v).data;
            return vm.heap().make_string(p.string());
        });
        f("exists", [](VM& vm, const auto& a) {
            std::error_code ec;
            return Value::from_bool(fs::exists(vm.heap().get<StringObj>(a.at(0)).data, ec));
        });
        f("isfile", [](VM& vm, const auto& a) {
            std::error_code ec;
            return Value::from_bool(fs::is_regular_file(vm.heap().get<StringObj>(a.at(0)).data, ec));
        });
        f("isdir", [](VM& vm, const auto& a) {
            std::error_code ec;
            return Value::from_bool(fs::is_directory(vm.heap().get<StringObj>(a.at(0)).data, ec));
        });
        f("basename", [](VM& vm, const auto& a) {
            return vm.heap().make_string(fs::path(vm.heap().get<StringObj>(a.at(0)).data).filename().string());
        });
        f("dirname", [](VM& vm, const auto& a) {
            return vm.heap().make_string(fs::path(vm.heap().get<StringObj>(a.at(0)).data).parent_path().string());
        });
        f("abspath", [](VM& vm, const auto& a) {
            std::error_code ec;
            return vm.heap().make_string(fs::absolute(vm.heap().get<StringObj>(a.at(0)).data, ec).string());
        });
        f("expanduser", [](VM& vm, const auto& a) {
            std::string s = vm.heap().get<StringObj>(a.at(0)).data;
            if (!s.empty() && s[0] == '~') {
                if (const char* h = std::getenv("HOME")) s = std::string(h) + s.substr(1);
            }
            return vm.heap().make_string(std::move(s));
        });
        f("normpath", [](VM& vm, const auto& a) {
            return vm.heap().make_string(fs::path(vm.heap().get<StringObj>(a.at(0)).data).lexically_normal().string());
        });
        f("split", [](VM& vm, const auto& a) {
            fs::path p(vm.heap().get<StringObj>(a.at(0)).data);
            return vm.heap().alloc<TupleObj>(TupleObj{{
                vm.heap().make_string(p.parent_path().string()),
                vm.heap().make_string(p.filename().string())
            }});
        });
    });

    add_mod("os", [&](ModuleObj& m) {
        m.attrs["name"] = heap_.make_string("posix");
        m.attrs["sep"] = heap_.make_string("/");
        m.attrs["pathsep"] = heap_.make_string(":");
        m.attrs["linesep"] = heap_.make_string("\n");
        m.attrs["path"] = modules_["os.path"];
        Value env_d = heap_.alloc<DictObj>();
        if (const char* home = std::getenv("HOME")) heap_.dict_set(heap_.get<DictObj>(env_d), heap_.make_string("HOME"), heap_.make_string(home));
        if (const char* user = std::getenv("USER")) heap_.dict_set(heap_.get<DictObj>(env_d), heap_.make_string("USER"), heap_.make_string(user));
        if (const char* path = std::getenv("PATH")) heap_.dict_set(heap_.get<DictObj>(env_d), heap_.make_string("PATH"), heap_.make_string(path));
        m.attrs["environ"] = env_d;

        auto f = [&](const std::string& n, NativeFn fn) { m.attrs[n] = heap_.alloc<BuiltinObj>(BuiltinObj{"os." + n, std::move(fn)}); };
        f("getcwd", [](VM& vm, const auto&) { return vm.heap().make_string(fs::current_path().string()); });
        f("getenv", [](VM& vm, const auto& a) {
            const char* v = std::getenv(vm.heap().get<StringObj>(a.at(0)).data.c_str());
            if (v) return vm.heap().make_string(v);
            return a.size() >= 2 ? a[1] : Value::none();
        });
        f("listdir", [](VM& vm, const auto& a) {
            std::string dir = a.empty() ? "." : vm.heap().get<StringObj>(a[0]).data;
            std::vector<Value> items;
            for (const auto& e : fs::directory_iterator(dir)) {
                items.push_back(vm.heap().make_string(e.path().filename().string()));
            }
            return vm.heap().alloc<ListObj>(ListObj{std::move(items)});
        });
        f("makedirs", [](VM& vm, const auto& a) {
            fs::create_directories(vm.heap().get<StringObj>(a.at(0)).data);
            return Value::none();
        });
        f("remove", [](VM& vm, const auto& a) {
            fs::remove(vm.heap().get<StringObj>(a.at(0)).data);
            return Value::none();
        });
    });

    // 5. json
    add_mod("json", [&](ModuleObj& m) {
        auto f = [&](const std::string& n, NativeFn fn) { m.attrs[n] = heap_.alloc<BuiltinObj>(BuiltinObj{"json." + n, std::move(fn)}); };
        f("dumps", [](VM& vm, const auto& a) {
            return vm.heap().make_string(json_dumps_impl(vm.heap(), a.at(0)));
        });
        f("loads", [](VM& vm, const auto& a) {
            JsonParser jp{vm.heap().get<StringObj>(a.at(0)).data, 0, vm.heap()};
            return jp.parse_val();
        });
    });

    // 6. re
    add_mod("re", [&](ModuleObj& m) {
        auto f = [&](const std::string& n, NativeFn fn) { m.attrs[n] = heap_.alloc<BuiltinObj>(BuiltinObj{"re." + n, std::move(fn)}); };
        f("findall", [](VM& vm, const auto& a) {
            std::regex rx(vm.heap().get<StringObj>(a.at(0)).data);
            const std::string& text = vm.heap().get<StringObj>(a.at(1)).data;
            std::vector<Value> out;
            auto begin = std::sregex_iterator(text.begin(), text.end(), rx);
            auto end = std::sregex_iterator();
            for (auto it = begin; it != end; ++it) {
                out.push_back(vm.heap().make_string(it->str()));
            }
            return vm.heap().alloc<ListObj>(ListObj{std::move(out)});
        });
        f("sub", [](VM& vm, const auto& a) {
            std::regex rx(vm.heap().get<StringObj>(a.at(0)).data);
            const std::string& repl = vm.heap().get<StringObj>(a.at(1)).data;
            const std::string& text = vm.heap().get<StringObj>(a.at(2)).data;
            return vm.heap().make_string(std::regex_replace(text, rx, repl));
        });
        f("search", [](VM& vm, const auto& a) {
            std::regex rx(vm.heap().get<StringObj>(a.at(0)).data);
            const std::string& text = vm.heap().get<StringObj>(a.at(1)).data;
            std::smatch sm;
            if (!std::regex_search(text, sm, rx)) return Value::none();
            return vm.heap().make_string(sm.str());
        });
        f("match", [](VM& vm, const auto& a) {
            std::regex rx(vm.heap().get<StringObj>(a.at(0)).data);
            const std::string& text = vm.heap().get<StringObj>(a.at(1)).data;
            std::smatch sm;
            if (!std::regex_search(text, sm, rx, std::regex_constants::match_continuous)) return Value::none();
            return vm.heap().make_string(sm.str());
        });
    });

    // 7. random
    add_mod("random", [&](ModuleObj& m) {
        auto f = [&](const std::string& n, NativeFn fn) { m.attrs[n] = heap_.alloc<BuiltinObj>(BuiltinObj{"random." + n, std::move(fn)}); };
        f("seed", [](VM&, const auto& a) {
            global_rng().seed(a.empty() ? std::random_device{}() : static_cast<uint64_t>(a[0].as_int()));
            return Value::none();
        });
        f("random", [](VM&, const auto&) {
            std::uniform_real_distribution<double> d(0.0, 1.0);
            return Value::from_float(d(global_rng()));
        });
        f("randint", [](VM&, const auto& a) {
            std::uniform_int_distribution<int64_t> d(a.at(0).as_int(), a.at(1).as_int());
            return Value::from_int(d(global_rng()));
        });
        f("choice", [](VM& vm, const auto& a) {
            auto items = vm.to_vector(a.at(0));
            if (items.empty()) throw PyError("IndexError", "cannot choose from an empty sequence");
            std::uniform_int_distribution<size_t> d(0, items.size() - 1);
            return items[d(global_rng())];
        });
        f("shuffle", [](VM& vm, const auto& a) {
            auto& items = vm.heap().get<ListObj>(a.at(0)).items;
            std::shuffle(items.begin(), items.end(), global_rng());
            return Value::none();
        });
    });

    // 8. hashlib
    add_mod("hashlib", [&](ModuleObj& m) {
        m.attrs["sha256"] = heap_.alloc<BuiltinObj>(BuiltinObj{"hashlib.sha256", [](VM& vm, const auto& a) {
            std::string data;
            if (!a.empty()) {
                if (vm.heap().is<BytesObj>(a[0])) data = vm.heap().get<BytesObj>(a[0]).data;
                else data = vm.heap().get<StringObj>(a[0]).data;
            }
            std::string hex = sha256_hex(data);
            ModuleObj hobj;
            hobj.name = "_sha256";
            hobj.attrs["hexdigest"] = vm.heap().alloc<BuiltinObj>(BuiltinObj{"hexdigest", [hex](VM& vm2, const auto&) {
                return vm2.heap().make_string(hex);
            }});
            return vm.heap().alloc<ModuleObj>(std::move(hobj));
        }});
    });

    // 9. base64
    add_mod("base64", [&](ModuleObj& m) {
        auto f = [&](const std::string& n, NativeFn fn) { m.attrs[n] = heap_.alloc<BuiltinObj>(BuiltinObj{"base64." + n, std::move(fn)}); };
        f("b64encode", [](VM& vm, const auto& a) {
            std::string s = vm.heap().is<BytesObj>(a.at(0)) ? vm.heap().get<BytesObj>(a[0]).data : vm.heap().get<StringObj>(a[0]).data;
            return vm.heap().make_bytes(b64_encode(s));
        });
        f("b64decode", [](VM& vm, const auto& a) {
            std::string s = vm.heap().is<BytesObj>(a.at(0)) ? vm.heap().get<BytesObj>(a[0]).data : vm.heap().get<StringObj>(a[0]).data;
            return vm.heap().make_bytes(b64_decode(s));
        });
    });

    // 10. functools
    add_mod("functools", [&](ModuleObj& m) {
        auto f = [&](const std::string& n, NativeFn fn) { m.attrs[n] = heap_.alloc<BuiltinObj>(BuiltinObj{"functools." + n, std::move(fn)}); };
        f("reduce", [](VM& vm, const auto& a) {
            auto items = vm.to_vector(a.at(1));
            size_t idx = 0;
            Value acc;
            if (a.size() >= 3) acc = a[2];
            else {
                if (items.empty()) throw PyError("TypeError", "reduce() of empty iterable with no initial value");
                acc = items[0]; idx = 1;
            }
            for (; idx < items.size(); ++idx) acc = vm.call_value_sync(a[0], {acc, items[idx]});
            return acc;
        });
        f("lru_cache", [](VM& vm, const auto&) {
            return vm.heap().alloc<BuiltinObj>(BuiltinObj{"lru_cache.dec", [](VM&, const auto& a) { return a.at(0); }});
        });
        f("wraps", [](VM& vm, const auto&) {
            return vm.heap().alloc<BuiltinObj>(BuiltinObj{"wraps.dec", [](VM&, const auto& a) { return a.at(0); }});
        });
    });

    // 11. itertools
    add_mod("itertools", [&](ModuleObj& m) {
        auto f = [&](const std::string& n, NativeFn fn) { m.attrs[n] = heap_.alloc<BuiltinObj>(BuiltinObj{"itertools." + n, std::move(fn)}); };
        f("chain", [](VM& vm, const auto& a) {
            std::vector<Value> res;
            for (Value seq : a) {
                auto v = vm.to_vector(seq);
                res.insert(res.end(), v.begin(), v.end());
            }
            return vm.heap().alloc<ListObj>(ListObj{std::move(res)});
        });
        f("islice", [](VM& vm, const auto& a) {
            auto items = vm.to_vector(a.at(0));
            size_t start = 0, stop = items.size(), step = 1;
            if (a.size() == 2) stop = std::min(items.size(), static_cast<size_t>(a[1].as_int()));
            else if (a.size() >= 3) {
                start = static_cast<size_t>(a[1].as_int());
                if (!a[2].is_none()) stop = std::min(items.size(), static_cast<size_t>(a[2].as_int()));
                if (a.size() >= 4 && !a[3].is_none()) step = static_cast<size_t>(a[3].as_int());
            }
            std::vector<Value> res;
            for (size_t i = start; i < stop; i += step) res.push_back(items[i]);
            return vm.heap().alloc<ListObj>(ListObj{std::move(res)});
        });
        f("repeat", [](VM& vm, const auto& a) {
            int64_t n = a.size() >= 2 ? a[1].as_int() : 0;
            return vm.heap().alloc<ListObj>(ListObj{std::vector<Value>(static_cast<size_t>(std::max<int64_t>(0, n)), a.at(0))});
        });
    });

    // 12. collections
    add_mod("collections", [&](ModuleObj& m) {
        m.attrs["Counter"] = heap_.alloc<BuiltinObj>(BuiltinObj{"Counter", [](VM& vm, const auto& a) {
            Value d = vm.heap().alloc<DictObj>();
            if (!a.empty()) {
                for (Value item : vm.to_vector(a[0])) {
                    Value cur;
                    if (vm.heap().dict_get(vm.heap().get<DictObj>(d), item, cur)) {
                        vm.heap().dict_set(vm.heap().get<DictObj>(d), item, Value::from_int(cur.as_int() + 1));
                    } else {
                        vm.heap().dict_set(vm.heap().get<DictObj>(d), item, Value::from_int(1));
                    }
                }
            }
            return d;
        }});
        m.attrs["OrderedDict"] = get_global("dict");
    });

    // 13. operator
    add_mod("operator", [&](ModuleObj& m) {
        auto f = [&](const std::string& n, NativeFn fn) { m.attrs[n] = heap_.alloc<BuiltinObj>(BuiltinObj{"operator." + n, std::move(fn)}); };
        f("add", [](VM&, const auto& a) { return Value::from_int(a.at(0).as_int() + a.at(1).as_int()); });
        f("mul", [](VM&, const auto& a) { return Value::from_int(a.at(0).as_int() * a.at(1).as_int()); });
        f("itemgetter", [](VM& vm, const auto& a) {
            Value key = a.at(0);
            return vm.heap().alloc<BuiltinObj>(BuiltinObj{"itemgetter", [key](VM& vm2, const auto& b) {
                return vm2.op_get_index(b.at(0), key);
            }});
        });
    });

    // 14. typing, __future__, abc, gc, asyncio, copy
    add_mod("typing", [&](ModuleObj& m) {
        m.attrs["TYPE_CHECKING"] = Value::from_bool(false);
        Value dummy = heap_.alloc<ClassObj>(ClassObj{"_TypingSpecial", {}, {}, {}});
        for (const char* tn : {"Any", "List", "Dict", "Tuple", "Set", "Optional", "Union", "Callable",
                               "Sequence", "Mapping", "Iterable", "Iterator", "Generic", "Final",
                               "ClassVar", "Literal", "Protocol", "NamedTuple", "Annotated"}) {
            m.attrs[tn] = dummy;
        }
        m.attrs["TypeVar"] = heap_.alloc<BuiltinObj>(BuiltinObj{"TypeVar", [dummy](VM&, const auto&) { return dummy; }});
        m.attrs["cast"] = heap_.alloc<BuiltinObj>(BuiltinObj{"cast", [](VM&, const auto& a) { return a.at(1); }});
        m.attrs["overload"] = heap_.alloc<BuiltinObj>(BuiltinObj{"overload", [](VM&, const auto& a) { return a.at(0); }});
    });

    add_mod("__future__", [&](ModuleObj& m) {
        m.attrs["annotations"] = Value::from_bool(true);
        m.attrs["division"] = Value::from_bool(true);
        m.attrs["print_function"] = Value::from_bool(true);
        m.attrs["unicode_literals"] = Value::from_bool(true);
    });

    add_mod("abc", [&](ModuleObj& m) {
        m.attrs["ABC"] = heap_.alloc<ClassObj>(ClassObj{"ABC", {}, {}, {}});
        m.attrs["ABCMeta"] = heap_.alloc<ClassObj>(ClassObj{"ABCMeta", {}, {}, {}});
        m.attrs["abstractmethod"] = heap_.alloc<BuiltinObj>(BuiltinObj{"abstractmethod", [](VM&, const auto& a) { return a.at(0); }});
    });

    add_mod("gc", [&](ModuleObj& m) {
        m.attrs["collect"] = heap_.alloc<BuiltinObj>(BuiltinObj{"gc.collect", [](VM& vm, const auto&) {
            size_t before = vm.heap().live_objects();
            vm.collect_garbage();
            size_t after = vm.heap().live_objects();
            return Value::from_int(static_cast<int64_t>(before > after ? before - after : 0));
        }});
    });

    add_mod("asyncio", [&](ModuleObj& m) {
        m.attrs["run"] = heap_.alloc<BuiltinObj>(BuiltinObj{"asyncio.run", [](VM& vm, const auto& a) {
            Value coro = a.at(0);
            if (!vm.heap().is<GeneratorObj>(coro)) return coro;
            bool yielded = false;
            Value res = Value::none();
            while (true) {
                res = vm.resume_generator(coro, Value::none(), yielded);
                if (!yielded) return res;
            }
        }});
        m.attrs["sleep"] = heap_.alloc<BuiltinObj>(BuiltinObj{"asyncio.sleep", [](VM&, const auto& a) {
            double s = a.at(0).as_number_double();
            if (s > 0) std::this_thread::sleep_for(std::chrono::duration<double>(s));
            return Value::none();
        }});
    });

    add_mod("copy", [&](ModuleObj& m) {
        m.attrs["copy"] = heap_.alloc<BuiltinObj>(BuiltinObj{"copy.copy", [](VM& vm, const auto& a) {
            Value v = a.at(0);
            if (vm.heap().is<ListObj>(v)) return vm.heap().alloc<ListObj>(vm.heap().get<ListObj>(v));
            if (vm.heap().is<DictObj>(v)) return vm.heap().alloc<DictObj>(vm.heap().get<DictObj>(v));
            if (vm.heap().is<SetObj>(v)) return vm.heap().alloc<SetObj>(vm.heap().get<SetObj>(v));
            return v;
        }});
        m.attrs["deepcopy"] = m.attrs["copy"];
    });

    // 15. Native venv & pip modules (import venv; import pip)
    add_mod("venv", [&](ModuleObj& m) {
        m.attrs["create"] = heap_.alloc<BuiltinObj>(BuiltinObj{
            "venv.create",
            [](VM& vm, const auto& a) {
                VenvOptions opts;
                if (a.size() >= 2) opts.system_site_packages = vm.heap().is_truthy(a[1]);
                create_venv(vm.heap().get<StringObj>(a.at(0)).data, vm.executable_path(), opts);
                return Value::none();
            },
            [](VM& vm, const auto& a, const auto& kw) {
                VenvOptions opts;
                for (const auto& [k, v] : kw) {
                    if (k == "system_site_packages") opts.system_site_packages = vm.heap().is_truthy(v);
                    else if (k == "clear") opts.clear = vm.heap().is_truthy(v);
                    else if (k == "prompt") opts.prompt = vm.heap().get<StringObj>(v).data;
                }
                create_venv(vm.heap().get<StringObj>(a.at(0)).data, vm.executable_path(), opts);
                return Value::none();
            }
        });
    });

    add_mod("pip", [&](ModuleObj& m) {
        m.attrs["main"] = heap_.alloc<BuiltinObj>(BuiltinObj{"pip.main", [](VM& vm, const auto& a) {
            std::vector<std::string> args;
            if (!a.empty()) {
                for (Value it : vm.to_vector(a[0])) args.push_back(vm.heap().get<StringObj>(it).data);
            }
            return Value::from_int(run_pip_cli(args, vm.executable_path()));
        }, nullptr});
        m.attrs["install"] = heap_.alloc<BuiltinObj>(BuiltinObj{"pip.install", [](VM& vm, const auto& a) {
            std::vector<std::string> args = {"install"};
            for (Value v : a) args.push_back(vm.heap().get<StringObj>(v).data);
            return Value::from_int(run_pip_cli(args, vm.executable_path()));
        }, nullptr});
        m.attrs["uninstall"] = heap_.alloc<BuiltinObj>(BuiltinObj{"pip.uninstall", [](VM& vm, const auto& a) {
            std::vector<std::string> args = {"uninstall", "-y"};
            for (Value v : a) args.push_back(vm.heap().get<StringObj>(v).data);
            return Value::from_int(run_pip_cli(args, vm.executable_path()));
        }, nullptr});
        m.attrs["list"] = heap_.alloc<BuiltinObj>(BuiltinObj{"pip.list", [](VM& vm, const auto&) {
            return Value::from_int(run_pip_cli({"list"}, vm.executable_path()));
        }, nullptr});
    });

    // 16. Native libffi ctypes module
    register_ctypes_module(*this);
}

} // namespace pysafe
