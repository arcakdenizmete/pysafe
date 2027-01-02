#include "ffi_bridge.hpp"
#include "pkg_manager.hpp"
#include "vm.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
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
        m.attrs["version_info"] = heap_.alloc<TupleObj>(TupleObj{{Value::from_int(3), Value::from_int(14), Value::from_int(0), heap_.make_string("final"), Value::from_int(0)}});
        m.attrs["platform"] = heap_.make_string("linux");
        m.attrs["byteorder"] = heap_.make_string("little");
        m.attrs["executable"] = heap_.make_string(exe_path_.empty() ? "pysafe" : exe_path_);
        m.attrs["prefix"] = heap_.make_string("/usr");
        m.attrs["base_prefix"] = heap_.make_string("/usr");
        m.attrs["exec_prefix"] = heap_.make_string("/usr");
        m.attrs["base_exec_prefix"] = heap_.make_string("/usr");
        m.attrs["maxsize"] = Value::from_int(INT48_MAX_VAL);
        m.attrs["argv"] = heap_.alloc<ListObj>();
        m.attrs["modules"] = heap_.alloc<DictObj>();
        ModuleObj hinfo;
        hinfo.name = "sys.hash_info";
        hinfo.attrs["width"] = Value::from_int(64);
        hinfo.attrs["modulus"] = Value::from_int((1LL << 46) - 1);
        hinfo.attrs["inf"] = Value::from_int(314159);
        hinfo.attrs["nan"] = Value::from_int(0);
        hinfo.attrs["imag"] = Value::from_int(1000003);
        hinfo.attrs["algorithm"] = heap_.make_string("siphash13");
        hinfo.attrs["hash_bits"] = Value::from_int(64);
        hinfo.attrs["seed_bits"] = Value::from_int(128);
        hinfo.attrs["cutoff"] = Value::from_int(0);
        m.attrs["hash_info"] = heap_.alloc<ModuleObj>(std::move(hinfo));
        ModuleObj impl;
        impl.name = "sys.implementation";
        impl.attrs["name"] = heap_.make_string("pysafe");
        impl.attrs["cache_tag"] = heap_.make_string("cpython-314");
        impl.attrs["version"] = m.attrs["version_info"];
        m.attrs["implementation"] = heap_.alloc<ModuleObj>(std::move(impl));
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
        m.attrs["Z_NO_FLUSH"] = Value::from_int(Z_NO_FLUSH);
        m.attrs["Z_SYNC_FLUSH"] = Value::from_int(Z_SYNC_FLUSH);
        m.attrs["Z_FULL_FLUSH"] = Value::from_int(Z_FULL_FLUSH);
        m.attrs["Z_FINISH"] = Value::from_int(Z_FINISH);
        m.attrs["Z_BEST_COMPRESSION"] = Value::from_int(Z_BEST_COMPRESSION);
        m.attrs["Z_DEFAULT_COMPRESSION"] = Value::from_int(Z_DEFAULT_COMPRESSION);
        m.attrs["Z_DEFAULT_STRATEGY"] = Value::from_int(Z_DEFAULT_STRATEGY);
        m.attrs["DEFLATED"] = Value::from_int(Z_DEFLATED);
        m.attrs["DEF_MEM_LEVEL"] = Value::from_int(8);
        m.attrs["DEFLATED"] = Value::from_int(Z_DEFLATED);
        m.attrs["DEF_MEM_LEVEL"] = Value::from_int(8);
        m.attrs["Z_NO_FLUSH"] = Value::from_int(Z_NO_FLUSH);
        m.attrs["Z_SYNC_FLUSH"] = Value::from_int(Z_SYNC_FLUSH);
        m.attrs["Z_FULL_FLUSH"] = Value::from_int(Z_FULL_FLUSH);
        m.attrs["Z_FINISH"] = Value::from_int(Z_FINISH);
        m.attrs["Z_BEST_COMPRESSION"] = Value::from_int(Z_BEST_COMPRESSION);
        m.attrs["Z_DEFAULT_COMPRESSION"] = Value::from_int(Z_DEFAULT_COMPRESSION);
        m.attrs["Z_DEFAULT_STRATEGY"] = Value::from_int(Z_DEFAULT_STRATEGY);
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
        m.attrs["import_module"] = heap_.alloc<BuiltinObj>(BuiltinObj{"importlib.import_module", [](VM& vm, const auto& a) {
            return vm.import_module(vm.heap().get<StringObj>(a.at(0)).data);
        }, nullptr});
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
        f("putenv", [](VM& vm, const auto& a) {
            ::setenv(vm.heap().get<StringObj>(a.at(0)).data.c_str(),
                     vm.heap().get<StringObj>(a.at(1)).data.c_str(), 1);
            return Value::none();
        });
        f("unsetenv", [](VM& vm, const auto& a) {
            ::unsetenv(vm.heap().get<StringObj>(a.at(0)).data.c_str());
            return Value::none();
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
        f("mkdir", [](VM& vm, const auto& a) {
            std::error_code ec;
            if (!fs::create_directory(vm.heap().get<StringObj>(a.at(0)).data, ec) && ec) {
                throw PyError("OSError", ec.message());
            }
            return Value::none();
        });
        f("rmdir", [](VM& vm, const auto& a) {
            std::error_code ec;
            fs::remove(vm.heap().get<StringObj>(a.at(0)).data, ec);
            if (ec) throw PyError("OSError", ec.message());
            return Value::none();
        });
        f("remove", [](VM& vm, const auto& a) {
            std::error_code ec;
            fs::remove(vm.heap().get<StringObj>(a.at(0)).data, ec);
            if (ec) throw PyError("OSError", ec.message());
            return Value::none();
        });
        f("unlink", [](VM& vm, const auto& a) {
            std::error_code ec;
            fs::remove(vm.heap().get<StringObj>(a.at(0)).data, ec);
            if (ec) throw PyError("OSError", ec.message());
            return Value::none();
        });
        f("rename", [](VM& vm, const auto& a) {
            std::error_code ec;
            fs::rename(vm.heap().get<StringObj>(a.at(0)).data, vm.heap().get<StringObj>(a.at(1)).data, ec);
            if (ec) throw PyError("OSError", ec.message());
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
        f("fullmatch", [](VM& vm, const auto& a) {
            std::regex rx(vm.heap().get<StringObj>(a.at(0)).data);
            const std::string& text = vm.heap().get<StringObj>(a.at(1)).data;
            std::smatch sm;
            if (!std::regex_match(text, sm, rx)) return Value::none();
            return vm.heap().make_string(sm.str());
        });
        m.attrs["IGNORECASE"] = Value::from_int(2);
        m.attrs["I"] = Value::from_int(2);
        m.attrs["MULTILINE"] = Value::from_int(8);
        m.attrs["M"] = Value::from_int(8);
        m.attrs["DOTALL"] = Value::from_int(16);
        m.attrs["S"] = Value::from_int(16);
        m.attrs["VERBOSE"] = Value::from_int(64);
        m.attrs["X"] = Value::from_int(64);
        m.attrs["ASCII"] = Value::from_int(256);
        m.attrs["A"] = Value::from_int(256);
        f("compile", [](VM& vm, const auto& a) {
            std::string pat = vm.heap().get<StringObj>(a.at(0)).data;
            int flags = (a.size() >= 2 && a[1].is_int()) ? static_cast<int>(a[1].as_int()) : 0;
            auto rx_flags = std::regex_constants::ECMAScript;
            if (flags & 2) rx_flags |= std::regex_constants::icase;
            ModuleObj po;
            po.name = "re.Pattern";
            po.attrs["pattern"] = vm.heap().make_string(pat);
            po.attrs["flags"] = Value::from_int(flags);
            po.attrs["findall"] = vm.heap().alloc<BuiltinObj>(BuiltinObj{"Pattern.findall", [pat, rx_flags](VM& vm2, const auto& b) {
                std::regex rx(pat, rx_flags);
                const std::string& text = vm2.heap().get<StringObj>(b.at(0)).data;
                std::vector<Value> out;
                for (auto it = std::sregex_iterator(text.begin(), text.end(), rx), end = std::sregex_iterator(); it != end; ++it) {
                    out.push_back(vm2.heap().make_string(it->str()));
                }
                return vm2.heap().alloc<ListObj>(ListObj{std::move(out)});
            }, nullptr});
            po.attrs["sub"] = vm.heap().alloc<BuiltinObj>(BuiltinObj{"Pattern.sub", [pat, rx_flags](VM& vm2, const auto& b) {
                std::regex rx(pat, rx_flags);
                const std::string& repl = vm2.heap().get<StringObj>(b.at(0)).data;
                const std::string& text = vm2.heap().get<StringObj>(b.at(1)).data;
                return vm2.heap().make_string(std::regex_replace(text, rx, repl));
            }, nullptr});
            po.attrs["search"] = vm.heap().alloc<BuiltinObj>(BuiltinObj{"Pattern.search", [pat, rx_flags](VM& vm2, const auto& b) {
                std::regex rx(pat, rx_flags);
                const std::string& text = vm2.heap().get<StringObj>(b.at(0)).data;
                std::smatch sm;
                if (!std::regex_search(text, sm, rx)) return Value::none();
                return vm2.heap().make_string(sm.str());
            }, nullptr});
            po.attrs["match"] = vm.heap().alloc<BuiltinObj>(BuiltinObj{"Pattern.match", [pat, rx_flags](VM& vm2, const auto& b) {
                std::regex rx(pat, rx_flags);
                const std::string& text = vm2.heap().get<StringObj>(b.at(0)).data;
                std::smatch sm;
                if (!std::regex_search(text, sm, rx, std::regex_constants::match_continuous)) return Value::none();
                return vm2.heap().make_string(sm.str());
            }, nullptr});
            po.attrs["fullmatch"] = vm.heap().alloc<BuiltinObj>(BuiltinObj{"Pattern.fullmatch", [pat, rx_flags](VM& vm2, const auto& b) {
                std::regex rx(pat, rx_flags);
                const std::string& text = vm2.heap().get<StringObj>(b.at(0)).data;
                std::smatch sm;
                if (!std::regex_match(text, sm, rx)) return Value::none();
                return vm2.heap().make_string(sm.str());
            }, nullptr});
            return vm.heap().alloc<ModuleObj>(std::move(po));
        });
        f("match", [](VM& vm, const auto& a) {
            std::regex rx(vm.heap().get<StringObj>(a.at(0)).data);
            const std::string& text = vm.heap().get<StringObj>(a.at(1)).data;
            std::smatch sm;
            if (!std::regex_search(text, sm, rx, std::regex_constants::match_continuous)) return Value::none();
            return vm.heap().make_string(sm.str());
        });
        f("fullmatch", [](VM& vm, const auto& a) {
            std::regex rx(vm.heap().get<StringObj>(a.at(0)).data);
            const std::string& text = vm.heap().get<StringObj>(a.at(1)).data;
            std::smatch sm;
            if (!std::regex_match(text, sm, rx)) return Value::none();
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
        ClassObj sys_rng;
        sys_rng.name = "SystemRandom";
        sys_rng.methods["random"] = heap_.alloc<BuiltinObj>(BuiltinObj{"SystemRandom.random", [](VM&, const auto&) {
            std::random_device rd;
            std::uniform_real_distribution<double> d(0.0, 1.0);
            return Value::from_float(d(rd));
        }, nullptr});
        sys_rng.methods["randbelow"] = heap_.alloc<BuiltinObj>(BuiltinObj{"SystemRandom.randbelow", [](VM&, const auto& a) {
            int64_t n = a.size() >= 2 ? a[1].as_int() : a.at(0).as_int();
            if (n <= 0) throw PyError("ValueError", "Upper bound must be positive.");
            std::random_device rd;
            std::uniform_int_distribution<int64_t> d(0, n - 1);
            return Value::from_int(d(rd));
        }, nullptr});
        sys_rng.methods["choice"] = heap_.alloc<BuiltinObj>(BuiltinObj{"SystemRandom.choice", [](VM& vm, const auto& a) {
            auto items = vm.to_vector(a.size() >= 2 ? a[1] : a.at(0));
            if (items.empty()) throw PyError("IndexError", "cannot choose from an empty sequence");
            std::random_device rd;
            std::uniform_int_distribution<size_t> d(0, items.size() - 1);
            return items[d(rd)];
        }, nullptr});
        sys_rng.methods["getrandbits"] = heap_.alloc<BuiltinObj>(BuiltinObj{"SystemRandom.getrandbits", [](VM&, const auto& a) {
            int64_t k = a.size() >= 2 ? a[1].as_int() : a.at(0).as_int();
            if (k <= 0) return Value::from_int(0);
            if (k > 47) k = 47;
            std::random_device rd;
            uint64_t r = (static_cast<uint64_t>(rd()) << 32) ^ static_cast<uint64_t>(rd());
            return Value::from_int(static_cast<int64_t>(r & ((1ULL << k) - 1)));
        }, nullptr});
        sys_rng.methods["randbytes"] = heap_.alloc<BuiltinObj>(BuiltinObj{"SystemRandom.randbytes", [](VM& vm, const auto& a) {
            int64_t n = a.size() >= 2 ? a[1].as_int() : a.at(0).as_int();
            if (n < 0) throw PyError("ValueError", "number of bytes must be non-negative");
            std::string out(static_cast<size_t>(n), '\0');
            std::random_device rd;
            std::uniform_int_distribution<int> d(0, 255);
            for (int64_t i = 0; i < n; ++i) out[static_cast<size_t>(i)] = static_cast<char>(d(rd));
            return vm.heap().make_bytes(std::move(out));
        }, nullptr});
        m.attrs["SystemRandom"] = heap_.alloc<ClassObj>(std::move(sys_rng));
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
        f("sub", [](VM&, const auto& a) { return Value::from_int(a.at(0).as_int() - a.at(1).as_int()); });
        f("mul", [](VM&, const auto& a) { return Value::from_int(a.at(0).as_int() * a.at(1).as_int()); });
        f("truediv", [](VM&, const auto& a) { return Value::from_float(a.at(0).as_number_double() / a.at(1).as_number_double()); });
        f("floordiv", [](VM&, const auto& a) { return Value::from_int(a.at(0).as_int() / a.at(1).as_int()); });
        f("mod", [](VM&, const auto& a) { return Value::from_int(a.at(0).as_int() % a.at(1).as_int()); });
        f("pow", [](VM&, const auto& a) { return Value::from_float(std::pow(a.at(0).as_number_double(), a.at(1).as_number_double())); });
        f("neg", [](VM&, const auto& a) { return a.at(0).is_int() ? Value::from_int(-a[0].as_int()) : Value::from_float(-a[0].as_number_double()); });
        f("pos", [](VM&, const auto& a) { return a.at(0); });
        f("abs", [](VM&, const auto& a) { return a.at(0).is_int() ? Value::from_int(std::llabs(a[0].as_int())) : Value::from_float(std::fabs(a[0].as_number_double())); });
        f("inv", [](VM&, const auto& a) { return Value::from_int(~a.at(0).as_int()); });
        f("invert", [](VM&, const auto& a) { return Value::from_int(~a.at(0).as_int()); });
        f("and_", [](VM&, const auto& a) { return Value::from_int(a.at(0).as_int() & a.at(1).as_int()); });
        f("or_", [](VM&, const auto& a) { return Value::from_int(a.at(0).as_int() | a.at(1).as_int()); });
        f("xor", [](VM&, const auto& a) { return Value::from_int(a.at(0).as_int() ^ a.at(1).as_int()); });
        f("lshift", [](VM&, const auto& a) { return Value::from_int(a.at(0).as_int() << a.at(1).as_int()); });
        f("rshift", [](VM&, const auto& a) { return Value::from_int(a.at(0).as_int() >> a.at(1).as_int()); });
        f("index", [](VM&, const auto& a) {
            if (a.at(0).is_int()) return a[0];
            if (a[0].is_bool()) return Value::from_int(a[0].as_bool() ? 1 : 0);
            throw PyError("TypeError", "object cannot be interpreted as an integer");
        });
        f("truth", [](VM& vm, const auto& a) { return Value::from_bool(vm.heap().is_truthy(a.at(0))); });
        f("not_", [](VM& vm, const auto& a) { return Value::from_bool(!vm.heap().is_truthy(a.at(0))); });
        f("eq", [](VM& vm, const auto& a) { return Value::from_bool(vm.heap().values_equal(a.at(0), a.at(1))); });
        f("ne", [](VM& vm, const auto& a) { return Value::from_bool(!vm.heap().values_equal(a.at(0), a.at(1))); });
        f("lt", [](VM& vm, const auto& a) { return Value::from_bool(vm.compare_order(a.at(0), a.at(1)) < 0); });
        f("le", [](VM& vm, const auto& a) { return Value::from_bool(vm.compare_order(a.at(0), a.at(1)) <= 0); });
        f("gt", [](VM& vm, const auto& a) { return Value::from_bool(vm.compare_order(a.at(0), a.at(1)) > 0); });
        f("ge", [](VM& vm, const auto& a) { return Value::from_bool(vm.compare_order(a.at(0), a.at(1)) >= 0); });
        f("is_", [](VM&, const auto& a) { return Value::from_bool(a.at(0).raw_bits() == a.at(1).raw_bits()); });
        f("is_not", [](VM&, const auto& a) { return Value::from_bool(a.at(0).raw_bits() != a.at(1).raw_bits()); });
        f("getitem", [](VM& vm, const auto& a) { return vm.op_get_index(a.at(0), a.at(1)); });
        f("setitem", [](VM& vm, const auto& a) { vm.op_set_index(a.at(0), a.at(1), a.at(2)); return Value::none(); });
        f("itemgetter", [](VM& vm, const auto& a) {
            Value key = a.at(0);
            return vm.heap().alloc<BuiltinObj>(BuiltinObj{"itemgetter", [key](VM& vm2, const auto& b) {
                return vm2.op_get_index(b.at(0), key);
            }});
        });
        f("attrgetter", [](VM& vm, const auto& a) {
            std::string attr = vm.heap().get<StringObj>(a.at(0)).data;
            return vm.heap().alloc<BuiltinObj>(BuiltinObj{"attrgetter", [attr](VM& vm2, const auto& b) {
                return vm2.op_get_attr(b.at(0), attr);
            }});
        });
        f("methodcaller", [](VM& vm, const auto& a) {
            std::string name = vm.heap().get<StringObj>(a.at(0)).data;
            std::vector<Value> extra(a.begin() + 1, a.end());
            return vm.heap().alloc<BuiltinObj>(BuiltinObj{"methodcaller", [name, extra](VM& vm2, const auto& b) {
                Value fn = vm2.op_get_attr(b.at(0), name);
                return vm2.call_value_sync(fn, extra);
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

    // 17. _contextvars & contextvars
    auto build_contextvars = [&](ModuleObj& m) {
        m.attrs["ContextVar"] = heap_.alloc<BuiltinObj>(BuiltinObj{
            "ContextVar",
            [](VM& vm, const auto& a) {
                std::string name = vm.heap().get<StringObj>(a.at(0)).data;
                auto val_box = std::make_shared<Value>(a.size() >= 2 ? a[1] : Value::none());
                auto has_def = std::make_shared<bool>(a.size() >= 2);
                ModuleObj cv;
                cv.name = "ContextVar(" + name + ")";
                cv.attrs["name"] = vm.heap().make_string(name);
                cv.attrs["get"] = vm.heap().alloc<BuiltinObj>(BuiltinObj{"ContextVar.get", [val_box, has_def](VM&, const auto& ga) {
                    if (*has_def) return *val_box;
                    if (!ga.empty()) return ga[0];
                    throw PyError("LookupError", "ContextVar has no value");
                }, nullptr});
                cv.attrs["set"] = vm.heap().alloc<BuiltinObj>(BuiltinObj{"ContextVar.set", [val_box, has_def](VM& vm2, const auto& sa) {
                    Value prev = *val_box;
                    *val_box = sa.at(0);
                    *has_def = true;
                    return prev;
                }, nullptr});
                cv.attrs["reset"] = vm.heap().alloc<BuiltinObj>(BuiltinObj{"ContextVar.reset", [val_box](VM&, const auto& ra) {
                    *val_box = ra.at(0);
                    return Value::none();
                }, nullptr});
                return vm.heap().alloc<ModuleObj>(std::move(cv));
            },
            [](VM& vm, const auto& a, const auto& kw) {
                std::string name = vm.heap().get<StringObj>(a.at(0)).data;
                Value def = Value::none();
                bool has_d = false;
                if (a.size() >= 2) { def = a[1]; has_d = true; }
                for (const auto& [k, v] : kw) if (k == "default") { def = v; has_d = true; }
                auto val_box = std::make_shared<Value>(def);
                auto has_def = std::make_shared<bool>(has_d);
                ModuleObj cv;
                cv.name = "ContextVar(" + name + ")";
                cv.attrs["name"] = vm.heap().make_string(name);
                cv.attrs["get"] = vm.heap().alloc<BuiltinObj>(BuiltinObj{"ContextVar.get", [val_box, has_def](VM&, const auto& ga) {
                    if (*has_def) return *val_box;
                    if (!ga.empty()) return ga[0];
                    throw PyError("LookupError", "ContextVar has no value");
                }, nullptr});
                cv.attrs["set"] = vm.heap().alloc<BuiltinObj>(BuiltinObj{"ContextVar.set", [val_box, has_def](VM&, const auto& sa) {
                    Value prev = *val_box;
                    *val_box = sa.at(0);
                    *has_def = true;
                    return prev;
                }, nullptr});
                cv.attrs["reset"] = vm.heap().alloc<BuiltinObj>(BuiltinObj{"ContextVar.reset", [val_box](VM&, const auto& ra) {
                    *val_box = ra.at(0);
                    return Value::none();
                }, nullptr});
                return vm.heap().alloc<ModuleObj>(std::move(cv));
            }
        });
        m.attrs["Context"] = heap_.alloc<ClassObj>(ClassObj{"Context", {}, {}, {}});
        m.attrs["Token"] = heap_.alloc<ClassObj>(ClassObj{"Token", {}, {}, {}});
        m.attrs["copy_context"] = heap_.alloc<BuiltinObj>(BuiltinObj{"copy_context", [](VM& vm, const auto&) {
            return vm.heap().alloc<DictObj>();
        }, nullptr});
    };
    add_mod("_contextvars", build_contextvars);
    add_mod("contextvars", build_contextvars);

    // 18. warnings
    add_mod("warnings", [&](ModuleObj& m) {
        m.attrs["warn"] = heap_.alloc<BuiltinObj>(BuiltinObj{"warnings.warn", [](VM&, const auto&) { return Value::none(); }, nullptr});
        m.attrs["filterwarnings"] = heap_.alloc<BuiltinObj>(BuiltinObj{"warnings.filterwarnings", [](VM&, const auto&) { return Value::none(); }, nullptr});
        m.attrs["simplefilter"] = heap_.alloc<BuiltinObj>(BuiltinObj{"warnings.simplefilter", [](VM&, const auto&) { return Value::none(); }, nullptr});
        m.attrs["catch_warnings"] = heap_.alloc<BuiltinObj>(BuiltinObj{"warnings.catch_warnings", [](VM& vm, const auto&) {
            ModuleObj cm; cm.name = "catch_warnings";
            cm.attrs["__enter__"] = vm.heap().alloc<BuiltinObj>(BuiltinObj{"__enter__", [](VM& vm2, const auto&) { return vm2.heap().alloc<ListObj>(); }, nullptr});
            cm.attrs["__exit__"] = vm.heap().alloc<BuiltinObj>(BuiltinObj{"__exit__", [](VM&, const auto&) { return Value::from_bool(false); }, nullptr});
            return vm.heap().alloc<ModuleObj>(std::move(cm));
        }, nullptr});
    });

    // 19. _thread & threading
    auto make_lock = [](VM& vm, const auto&) {
        ModuleObj lk; lk.name = "Lock";
        lk.attrs["acquire"] = vm.heap().alloc<BuiltinObj>(BuiltinObj{"Lock.acquire", [](VM&, const auto&) { return Value::from_bool(true); }, nullptr});
        lk.attrs["release"] = vm.heap().alloc<BuiltinObj>(BuiltinObj{"Lock.release", [](VM&, const auto&) { return Value::none(); }, nullptr});
        lk.attrs["__enter__"] = vm.heap().alloc<BuiltinObj>(BuiltinObj{"Lock.__enter__", [](VM&, const auto&) { return Value::from_bool(true); }, nullptr});
        lk.attrs["__exit__"] = vm.heap().alloc<BuiltinObj>(BuiltinObj{"Lock.__exit__", [](VM&, const auto&) { return Value::from_bool(false); }, nullptr});
        return vm.heap().alloc<ModuleObj>(std::move(lk));
    };
    add_mod("_thread", [&](ModuleObj& m) {
        m.attrs["allocate_lock"] = heap_.alloc<BuiltinObj>(BuiltinObj{"allocate_lock", make_lock, nullptr});
        m.attrs["RLock"] = heap_.alloc<BuiltinObj>(BuiltinObj{"RLock", make_lock, nullptr});
        m.attrs["get_ident"] = heap_.alloc<BuiltinObj>(BuiltinObj{"get_ident", [](VM&, const auto&) { return Value::from_int(1); }, nullptr});
        m.attrs["_local"] = heap_.alloc<ClassObj>(ClassObj{"_local", {}, {}, {}});
    });
    add_mod("threading", [&](ModuleObj& m) {
        m.attrs["Lock"] = heap_.alloc<BuiltinObj>(BuiltinObj{"Lock", make_lock, nullptr});
        m.attrs["RLock"] = heap_.alloc<BuiltinObj>(BuiltinObj{"RLock", make_lock, nullptr});
        m.attrs["Condition"] = heap_.alloc<BuiltinObj>(BuiltinObj{"Condition", [make_lock](VM& vm, const auto& a) {
            Value lk = make_lock(vm, a);
            auto& attrs = vm.heap().get<ModuleObj>(lk).attrs;
            auto noop = vm.heap().alloc<BuiltinObj>(BuiltinObj{"Condition.noop", [](VM&, const auto&) { return Value::none(); }, nullptr});
            attrs["wait"] = vm.heap().alloc<BuiltinObj>(BuiltinObj{"Condition.wait", [](VM&, const auto&) { return Value::from_bool(true); }, nullptr});
            attrs["notify"] = noop;
            attrs["notify_all"] = noop;
            return lk;
        }, nullptr});
        m.attrs["local"] = heap_.alloc<ClassObj>(ClassObj{"local", {}, {}, {}});
        m.attrs["get_ident"] = heap_.alloc<BuiltinObj>(BuiltinObj{"get_ident", [](VM&, const auto&) { return Value::from_int(1); }, nullptr});
    });

    // 20. weakref, errno, atexit, signal, platform, stat, posix, inspect, types
    add_mod("weakref", [&](ModuleObj& m) {
        m.attrs["ref"] = heap_.alloc<BuiltinObj>(BuiltinObj{"weakref.ref", [](VM& vm, const auto& a) {
            Value target = a.at(0);
            return vm.heap().alloc<BuiltinObj>(BuiltinObj{"weakref_call", [target](VM&, const auto&) { return target; }, nullptr});
        }, nullptr});
        m.attrs["proxy"] = heap_.alloc<BuiltinObj>(BuiltinObj{"weakref.proxy", [](VM&, const auto& a) { return a.at(0); }, nullptr});
        m.attrs["WeakKeyDictionary"] = get_global("dict");
        m.attrs["WeakValueDictionary"] = get_global("dict");
    });

    add_mod("errno", [&](ModuleObj& m) {
        m.attrs["EPERM"] = Value::from_int(1);
        m.attrs["ENOENT"] = Value::from_int(2);
        m.attrs["EINTR"] = Value::from_int(4);
        m.attrs["EAGAIN"] = Value::from_int(11);
        m.attrs["EACCES"] = Value::from_int(13);
        m.attrs["EEXIST"] = Value::from_int(17);
        m.attrs["ENOTDIR"] = Value::from_int(20);
        m.attrs["EISDIR"] = Value::from_int(21);
        m.attrs["EINVAL"] = Value::from_int(22);
    });

    add_mod("atexit", [&](ModuleObj& m) {
        m.attrs["register"] = heap_.alloc<BuiltinObj>(BuiltinObj{"atexit.register", [](VM&, const auto& a) { return a.at(0); }, nullptr});
        m.attrs["unregister"] = heap_.alloc<BuiltinObj>(BuiltinObj{"atexit.unregister", [](VM&, const auto&) { return Value::none(); }, nullptr});
    });

    add_mod("signal", [&](ModuleObj& m) {
        m.attrs["SIGINT"] = Value::from_int(2);
        m.attrs["SIGKILL"] = Value::from_int(9);
        m.attrs["SIGTERM"] = Value::from_int(15);
        m.attrs["signal"] = heap_.alloc<BuiltinObj>(BuiltinObj{"signal.signal", [](VM&, const auto&) { return Value::none(); }, nullptr});
    });

    add_mod("platform", [&](ModuleObj& m) {
        m.attrs["system"] = heap_.alloc<BuiltinObj>(BuiltinObj{"platform.system", [](VM& vm, const auto&) { return vm.heap().make_string("Linux"); }, nullptr});
        m.attrs["machine"] = heap_.alloc<BuiltinObj>(BuiltinObj{"platform.machine", [](VM& vm, const auto&) { return vm.heap().make_string("x86_64"); }, nullptr});
        m.attrs["python_version"] = heap_.alloc<BuiltinObj>(BuiltinObj{"platform.python_version", [](VM& vm, const auto&) { return vm.heap().make_string("3.14.0"); }, nullptr});
        m.attrs["platform"] = heap_.alloc<BuiltinObj>(BuiltinObj{"platform.platform", [](VM& vm, const auto&) { return vm.heap().make_string("Linux-x86_64-PySafeVM"); }, nullptr});
    });

    add_mod("stat", [&](ModuleObj& m) {
        m.attrs["S_ISDIR"] = heap_.alloc<BuiltinObj>(BuiltinObj{"S_ISDIR", [](VM&, const auto& a) { return Value::from_bool((a.at(0).as_int() & 0170000) == 0040000); }, nullptr});
        m.attrs["S_ISREG"] = heap_.alloc<BuiltinObj>(BuiltinObj{"S_ISREG", [](VM&, const auto& a) { return Value::from_bool((a.at(0).as_int() & 0170000) == 0100000); }, nullptr});
    });
    modules_["posix"] = modules_["os"];

    add_mod("inspect", [&](ModuleObj& m) {
        m.attrs["isfunction"] = heap_.alloc<BuiltinObj>(BuiltinObj{"isfunction", [](VM& vm, const auto& a) { return Value::from_bool(vm.heap().is<FunctionObj>(a.at(0))); }, nullptr});
        m.attrs["isclass"] = heap_.alloc<BuiltinObj>(BuiltinObj{"isclass", [](VM& vm, const auto& a) { return Value::from_bool(vm.heap().is<ClassObj>(a.at(0))); }, nullptr});
        m.attrs["ismethod"] = heap_.alloc<BuiltinObj>(BuiltinObj{"ismethod", [](VM& vm, const auto& a) { return Value::from_bool(vm.heap().is<BoundMethodObj>(a.at(0))); }, nullptr});
        m.attrs["ismodule"] = heap_.alloc<BuiltinObj>(BuiltinObj{"ismodule", [](VM& vm, const auto& a) { return Value::from_bool(vm.heap().is<ModuleObj>(a.at(0))); }, nullptr});
        m.attrs["isbuiltin"] = heap_.alloc<BuiltinObj>(BuiltinObj{"isbuiltin", [](VM& vm, const auto& a) { return Value::from_bool(vm.heap().is<BuiltinObj>(a.at(0))); }, nullptr});
    });

    add_mod("types", [&](ModuleObj& m) {
        m.attrs["SimpleNamespace"] = heap_.alloc<BuiltinObj>(BuiltinObj{
            "SimpleNamespace",
            [](VM& vm, const auto&) { return vm.heap().alloc<ModuleObj>(ModuleObj{"SimpleNamespace", "", {}}); },
            [](VM& vm, const auto&, const auto& kw) {
                ModuleObj ns{"SimpleNamespace", "", {}};
                for (const auto& [k, v] : kw) ns.attrs[k] = v;
                return vm.heap().alloc<ModuleObj>(std::move(ns));
            }
        });
        m.attrs["ModuleType"] = heap_.alloc<ClassObj>(ClassObj{"module", {}, {}, {}});
        m.attrs["FunctionType"] = heap_.alloc<ClassObj>(ClassObj{"function", {}, {}, {}});
        m.attrs["LambdaType"] = m.attrs["FunctionType"];
        m.attrs["MethodType"] = heap_.alloc<ClassObj>(ClassObj{"method", {}, {}, {}});
        m.attrs["BuiltinFunctionType"] = heap_.alloc<ClassObj>(ClassObj{"builtin_function_or_method", {}, {}, {}});
        m.attrs["BuiltinMethodType"] = m.attrs["BuiltinFunctionType"];
        m.attrs["GeneratorType"] = heap_.alloc<ClassObj>(ClassObj{"generator", {}, {}, {}});
        m.attrs["CoroutineType"] = heap_.alloc<ClassObj>(ClassObj{"coroutine", {}, {}, {}});
        m.attrs["AsyncGeneratorType"] = heap_.alloc<ClassObj>(ClassObj{"async_generator", {}, {}, {}});
        m.attrs["CodeType"] = heap_.alloc<ClassObj>(ClassObj{"code", {}, {}, {}});
        m.attrs["FrameType"] = heap_.alloc<ClassObj>(ClassObj{"frame", {}, {}, {}});
        m.attrs["TracebackType"] = heap_.alloc<ClassObj>(ClassObj{"traceback", {}, {}, {}});
        m.attrs["CellType"] = heap_.alloc<ClassObj>(ClassObj{"cell", {}, {}, {}});
        m.attrs["NoneType"] = heap_.alloc<ClassObj>(ClassObj{"NoneType", {}, {}, {}});
        m.attrs["EllipsisType"] = heap_.alloc<ClassObj>(ClassObj{"ellipsis", {}, {}, {}});
        m.attrs["NotImplementedType"] = heap_.alloc<ClassObj>(ClassObj{"NotImplementedType", {}, {}, {}});
        m.attrs["GenericAlias"] = heap_.alloc<ClassObj>(ClassObj{"GenericAlias", {}, {}, {}});
        m.attrs["UnionType"] = heap_.alloc<ClassObj>(ClassObj{"UnionType", {}, {}, {}});
        m.attrs["GetSetDescriptorType"] = heap_.alloc<ClassObj>(ClassObj{"getset_descriptor", {}, {}, {}});
        m.attrs["MemberDescriptorType"] = heap_.alloc<ClassObj>(ClassObj{"member_descriptor", {}, {}, {}});
        m.attrs["MethodWrapperType"] = heap_.alloc<ClassObj>(ClassObj{"method-wrapper", {}, {}, {}});
        m.attrs["WrapperDescriptorType"] = heap_.alloc<ClassObj>(ClassObj{"wrapper_descriptor", {}, {}, {}});
        m.attrs["MethodDescriptorType"] = heap_.alloc<ClassObj>(ClassObj{"method_descriptor", {}, {}, {}});
        m.attrs["ClassMethodDescriptorType"] = heap_.alloc<ClassObj>(ClassObj{"classmethod_descriptor", {}, {}, {}});
        m.attrs["MappingProxyType"] = get_global("dict");
        m.attrs["DynamicClassAttribute"] = get_global("property");
        m.attrs["new_class"] = heap_.alloc<BuiltinObj>(BuiltinObj{"types.new_class", [](VM& vm, const auto& a) {
            std::string name = a.empty() ? "DynamicClass" : vm.heap().get<StringObj>(a[0]).data;
            return vm.heap().alloc<ClassObj>(ClassObj{name, {}, {}, {}});
        }, nullptr});
        m.attrs["resolve_bases"] = heap_.alloc<BuiltinObj>(BuiltinObj{"types.resolve_bases", [](VM&, const auto& a) {
            return a.empty() ? Value::none() : a[0];
        }, nullptr});
    });

    // 21. struct (binary pack/unpack/calcsize for <, >, = + bBhHiIqQfd)
    add_mod("struct", [&](ModuleObj& m) {
        auto fmt_size = [](const std::string& fmt) -> size_t {
            size_t total = 0;
            for (char c : fmt) {
                switch (c) {
                    case 'b': case 'B': case 'c': case '?': total += 1; break;
                    case 'h': case 'H': total += 2; break;
                    case 'i': case 'I': case 'f': total += 4; break;
                    case 'q': case 'Q': case 'd': total += 8; break;
                    default: break;
                }
            }
            return total;
        };
        m.attrs["calcsize"] = heap_.alloc<BuiltinObj>(BuiltinObj{"struct.calcsize", [fmt_size](VM& vm, const auto& a) {
            return Value::from_int(static_cast<int64_t>(fmt_size(vm.heap().get<StringObj>(a.at(0)).data)));
        }, nullptr});
        m.attrs["pack"] = heap_.alloc<BuiltinObj>(BuiltinObj{"struct.pack", [](VM& vm, const auto& a) {
            const std::string& fmt = vm.heap().get<StringObj>(a.at(0)).data;
            bool big = (!fmt.empty() && (fmt[0] == '>' || fmt[0] == '!'));
            std::string out;
            size_t ai = 1;
            auto append_bytes = [&](const void* ptr, size_t n) {
                const auto* p = static_cast<const char*>(ptr);
                if (!big) out.append(p, n);
                else for (size_t i = n; i > 0; --i) out.push_back(p[i - 1]);
            };
            for (char c : fmt) {
                if (c == '<' || c == '>' || c == '=' || c == '!' || c == '@' || c == ' ') continue;
                Value v = a.at(ai++);
                switch (c) {
                    case 'b': { int8_t x = static_cast<int8_t>(v.as_int()); append_bytes(&x, 1); break; }
                    case 'B': { uint8_t x = static_cast<uint8_t>(v.as_int()); append_bytes(&x, 1); break; }
                    case 'h': { int16_t x = static_cast<int16_t>(v.as_int()); append_bytes(&x, 2); break; }
                    case 'H': { uint16_t x = static_cast<uint16_t>(v.as_int()); append_bytes(&x, 2); break; }
                    case 'i': { int32_t x = static_cast<int32_t>(v.as_int()); append_bytes(&x, 4); break; }
                    case 'I': { uint32_t x = static_cast<uint32_t>(v.as_int()); append_bytes(&x, 4); break; }
                    case 'q': { int64_t x = v.as_int(); append_bytes(&x, 8); break; }
                    case 'Q': { uint64_t x = static_cast<uint64_t>(v.as_int()); append_bytes(&x, 8); break; }
                    case 'f': { float x = static_cast<float>(v.as_number_double()); append_bytes(&x, 4); break; }
                    case 'd': { double x = v.as_number_double(); append_bytes(&x, 8); break; }
                    default: break;
                }
            }
            return vm.heap().make_bytes(std::move(out));
        }, nullptr});
        m.attrs["unpack"] = heap_.alloc<BuiltinObj>(BuiltinObj{"struct.unpack", [](VM& vm, const auto& a) {
            const std::string& fmt = vm.heap().get<StringObj>(a.at(0)).data;
            const std::string& buf = vm.heap().get<BytesObj>(a.at(1)).data;
            bool big = (!fmt.empty() && (fmt[0] == '>' || fmt[0] == '!'));
            std::vector<Value> res;
            size_t off = 0;
            auto read_bytes = [&](void* dst, size_t n) {
                if (off + n > buf.size()) throw PyError("ValueError", "struct.unpack buffer too short");
                auto* p = static_cast<char*>(dst);
                if (!big) std::memcpy(p, buf.data() + off, n);
                else for (size_t i = 0; i < n; ++i) p[i] = buf[off + n - 1 - i];
                off += n;
            };
            for (char c : fmt) {
                if (c == '<' || c == '>' || c == '=' || c == '!' || c == '@' || c == ' ') continue;
                switch (c) {
                    case 'b': { int8_t x = 0; read_bytes(&x, 1); res.push_back(Value::from_int(x)); break; }
                    case 'B': { uint8_t x = 0; read_bytes(&x, 1); res.push_back(Value::from_int(x)); break; }
                    case 'h': { int16_t x = 0; read_bytes(&x, 2); res.push_back(Value::from_int(x)); break; }
                    case 'H': { uint16_t x = 0; read_bytes(&x, 2); res.push_back(Value::from_int(x)); break; }
                    case 'i': { int32_t x = 0; read_bytes(&x, 4); res.push_back(Value::from_int(x)); break; }
                    case 'I': { uint32_t x = 0; read_bytes(&x, 4); res.push_back(Value::from_int(x)); break; }
                    case 'q': { int64_t x = 0; read_bytes(&x, 8); res.push_back(Value::from_int(x)); break; }
                    case 'Q': { uint64_t x = 0; read_bytes(&x, 8); res.push_back(Value::from_int(static_cast<int64_t>(x))); break; }
                    case 'f': { float x = 0; read_bytes(&x, 4); res.push_back(Value::from_float(x)); break; }
                    case 'd': { double x = 0; read_bytes(&x, 8); res.push_back(Value::from_float(x)); break; }
                    default: break;
                }
            }
            return vm.heap().alloc<TupleObj>(TupleObj{std::move(res)});
        }, nullptr});
    });

    // 22. io & _io (StringIO, BytesIO)
    auto build_io = [&](ModuleObj& m) {
        m.attrs["DEFAULT_BUFFER_SIZE"] = Value::from_int(8192);
        auto make_mem_io = [](bool is_bytes) {
            return [is_bytes](VM& vm, const auto& a) {
                auto buf = std::make_shared<std::string>();
                if (!a.empty()) {
                    *buf = vm.heap().is<BytesObj>(a[0]) ? vm.heap().get<BytesObj>(a[0]).data : vm.heap().get<StringObj>(a[0]).data;
                }
                ModuleObj io_obj; io_obj.name = is_bytes ? "BytesIO" : "StringIO";
                io_obj.attrs["write"] = vm.heap().alloc<BuiltinObj>(BuiltinObj{"write", [buf](VM& vm2, const auto& wa) {
                    const std::string& s = vm2.heap().is<BytesObj>(wa.at(0)) ? vm2.heap().get<BytesObj>(wa[0]).data : vm2.heap().get<StringObj>(wa[0]).data;
                    *buf += s;
                    return Value::from_int(static_cast<int64_t>(s.size()));
                }, nullptr});
                io_obj.attrs["getvalue"] = vm.heap().alloc<BuiltinObj>(BuiltinObj{"getvalue", [buf, is_bytes](VM& vm2, const auto&) {
                    return is_bytes ? vm2.heap().make_bytes(*buf) : vm2.heap().make_string(*buf);
                }, nullptr});
                io_obj.attrs["read"] = io_obj.attrs["getvalue"];
                io_obj.attrs["close"] = vm.heap().alloc<BuiltinObj>(BuiltinObj{"close", [](VM&, const auto&) { return Value::none(); }, nullptr});
                Value v = vm.heap().alloc<ModuleObj>(std::move(io_obj));
                vm.heap().get<ModuleObj>(v).attrs["__enter__"] = vm.heap().alloc<BuiltinObj>(BuiltinObj{"__enter__", [v](VM&, const auto&) { return v; }, nullptr});
                vm.heap().get<ModuleObj>(v).attrs["__exit__"] = vm.heap().alloc<BuiltinObj>(BuiltinObj{"__exit__", [](VM&, const auto&) { return Value::from_bool(false); }, nullptr});
                return v;
            };
        };
        m.attrs["StringIO"] = heap_.alloc<BuiltinObj>(BuiltinObj{"StringIO", make_mem_io(false), nullptr});
        m.attrs["BytesIO"] = heap_.alloc<BuiltinObj>(BuiltinObj{"BytesIO", make_mem_io(true), nullptr});
        Value io_base = heap_.alloc<ClassObj>(ClassObj{"IOBase", {}, {}, {}});
        m.attrs["IOBase"] = io_base;
        m.attrs["RawIOBase"] = heap_.alloc<ClassObj>(ClassObj{"RawIOBase", {io_base.as_obj()}, {}, {}});
        m.attrs["BufferedIOBase"] = heap_.alloc<ClassObj>(ClassObj{"BufferedIOBase", {io_base.as_obj()}, {}, {}});
        m.attrs["TextIOBase"] = heap_.alloc<ClassObj>(ClassObj{"TextIOBase", {io_base.as_obj()}, {}, {}});
        m.attrs["DEFAULT_BUFFER_SIZE"] = Value::from_int(8192);
        m.attrs["SEEK_SET"] = Value::from_int(0);
        m.attrs["SEEK_CUR"] = Value::from_int(1);
        m.attrs["SEEK_END"] = Value::from_int(2);
    };
    add_mod("io", build_io);
    add_mod("_io", build_io);

    // 23. cmath
    add_mod("cmath", [&](ModuleObj& m) {
        m.attrs["pi"] = Value::from_float(3.14159265358979323846);
        m.attrs["e"] = Value::from_float(2.71828182845904523536);
        m.attrs["phase"] = heap_.alloc<BuiltinObj>(BuiltinObj{"cmath.phase", [](VM& vm, const auto& a) {
            if (vm.heap().is<ComplexObj>(a.at(0))) {
                const auto& c = vm.heap().get<ComplexObj>(a[0]);
                return Value::from_float(std::atan2(c.imag, c.real));
            }
            return Value::from_float(a[0].as_number_double() < 0 ? 3.14159265358979323846 : 0.0);
        }, nullptr});
        m.attrs["rect"] = heap_.alloc<BuiltinObj>(BuiltinObj{"cmath.rect", [](VM& vm, const auto& a) {
            double r = a.at(0).as_number_double(), phi = a.at(1).as_number_double();
            return vm.heap().alloc<ComplexObj>(ComplexObj{r * std::cos(phi), r * std::sin(phi)});
        }, nullptr});
    });

    // 24. builtins module (exposes all VM builtins for `import builtins`)
    add_mod("builtins", [&](ModuleObj& m) {
        for (const auto& [k, id] : global_ids_) {
            if (id < global_present_.size() && global_present_[id]) {
                m.attrs[k] = global_values_[id];
            }
        }
        m.attrs["__build_class__"] = heap_.alloc<BuiltinObj>(BuiltinObj{"__build_class__", [](VM&, const auto&) { return Value::none(); }, nullptr});
    });

    // 25. codecs, _codecs, locale, textwrap, fnmatch, glob, tempfile, shutil, importlib, subprocess
    auto build_codecs = [&](ModuleObj& m) {
        m.attrs["utf_8_encode"] = heap_.alloc<BuiltinObj>(BuiltinObj{"utf_8_encode", [](VM& vm, const auto& a) {
            const std::string& s = vm.heap().get<StringObj>(a.at(0)).data;
            return vm.heap().alloc<TupleObj>(TupleObj{{vm.heap().make_bytes(s), Value::from_int(static_cast<int64_t>(s.size()))}});
        }, nullptr});
        m.attrs["utf_8_decode"] = heap_.alloc<BuiltinObj>(BuiltinObj{"utf_8_decode", [](VM& vm, const auto& a) {
            const std::string& s = vm.heap().is<BytesObj>(a.at(0)) ? vm.heap().get<BytesObj>(a[0]).data : vm.heap().get<StringObj>(a[0]).data;
            return vm.heap().alloc<TupleObj>(TupleObj{{vm.heap().make_string(s), Value::from_int(static_cast<int64_t>(s.size()))}});
        }, nullptr});
        m.attrs["lookup"] = heap_.alloc<BuiltinObj>(BuiltinObj{"codecs.lookup", [](VM&, const auto&) { return Value::none(); }, nullptr});
    };
    add_mod("codecs", build_codecs);
    add_mod("_codecs", build_codecs);

    add_mod("locale", [&](ModuleObj& m) {
        m.attrs["getpreferredencoding"] = heap_.alloc<BuiltinObj>(BuiltinObj{"locale.getpreferredencoding", [](VM& vm, const auto&) {
            return vm.heap().make_string("UTF-8");
        }, nullptr});
        m.attrs["getencoding"] = m.attrs["getpreferredencoding"];
    });

    add_mod("textwrap", [&](ModuleObj& m) {
        m.attrs["dedent"] = heap_.alloc<BuiltinObj>(BuiltinObj{"textwrap.dedent", [](VM&, const auto& a) { return a.at(0); }, nullptr});
        m.attrs["indent"] = heap_.alloc<BuiltinObj>(BuiltinObj{"textwrap.indent", [](VM& vm, const auto& a) {
            std::string txt = vm.heap().get<StringObj>(a.at(0)).data;
            std::string pre = vm.heap().get<StringObj>(a.at(1)).data;
            return vm.heap().make_string(pre + txt);
        }, nullptr});
    });

    // 25c. fnmatch, glob, tempfile, shutil, subprocess, string, urllib.parse
    auto glob_match = [](const std::string& pat, const std::string& str) -> bool {
        size_t pi = 0, si = 0, star = std::string::npos, match = 0;
        while (si < str.size()) {
            if (pi < pat.size() && (pat[pi] == '?' || pat[pi] == str[si])) { ++pi; ++si; }
            else if (pi < pat.size() && pat[pi] == '*') { star = pi++; match = si; }
            else if (star != std::string::npos) { pi = star + 1; si = ++match; }
            else return false;
        }
        while (pi < pat.size() && pat[pi] == '*') ++pi;
        return pi == pat.size();
    };

    add_mod("fnmatch", [&](ModuleObj& m) {
        m.attrs["fnmatch"] = heap_.alloc<BuiltinObj>(BuiltinObj{"fnmatch.fnmatch", [glob_match](VM& vm, const auto& a) {
            return Value::from_bool(glob_match(vm.heap().get<StringObj>(a.at(1)).data, vm.heap().get<StringObj>(a.at(0)).data));
        }, nullptr});
        m.attrs["fnmatchcase"] = m.attrs["fnmatch"];
        m.attrs["filter"] = heap_.alloc<BuiltinObj>(BuiltinObj{"fnmatch.filter", [glob_match](VM& vm, const auto& a) {
            const std::string& pat = vm.heap().get<StringObj>(a.at(1)).data;
            std::vector<Value> out;
            for (Value item : vm.to_vector(a.at(0))) {
                if (glob_match(pat, vm.heap().get<StringObj>(item).data)) out.push_back(item);
            }
            return vm.heap().alloc<ListObj>(ListObj{std::move(out)});
        }, nullptr});
    });

    add_mod("glob", [&](ModuleObj& m) {
        m.attrs["glob"] = heap_.alloc<BuiltinObj>(BuiltinObj{"glob.glob", [glob_match](VM& vm, const auto& a) {
            std::filesystem::path p(vm.heap().get<StringObj>(a.at(0)).data);
            std::filesystem::path dir = p.has_parent_path() ? p.parent_path() : std::filesystem::path(".");
            std::string pat = p.filename().string();
            std::vector<Value> out;
            std::error_code ec;
            if (std::filesystem::exists(dir, ec)) {
                for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
                    std::string fn = entry.path().filename().string();
                    if (glob_match(pat, fn)) {
                        out.push_back(vm.heap().make_string(p.has_parent_path() ? entry.path().string() : fn));
                    }
                }
            }
            return vm.heap().alloc<ListObj>(ListObj{std::move(out)});
        }, nullptr});
        m.attrs["iglob"] = m.attrs["glob"];
    });

    add_mod("tempfile", [&](ModuleObj& m) {
        m.attrs["gettempdir"] = heap_.alloc<BuiltinObj>(BuiltinObj{"tempfile.gettempdir", [](VM& vm, const auto&) {
            const char* td = std::getenv("TMPDIR");
            return vm.heap().make_string((td && *td) ? td : "/tmp");
        }, nullptr});
        m.attrs["mkdtemp"] = heap_.alloc<BuiltinObj>(BuiltinObj{"tempfile.mkdtemp", [](VM& vm, const auto& a) {
            std::string prefix = a.empty() ? "tmp" : vm.heap().get<StringObj>(a[0]).data;
            static uint64_t seq = 0;
            std::string dir = "/tmp/" + prefix + std::to_string(static_cast<uint64_t>(::getpid())) + "_" + std::to_string(++seq);
            std::filesystem::create_directories(dir);
            return vm.heap().make_string(dir);
        }, nullptr});
    });

    add_mod("shutil", [&](ModuleObj& m) {
        m.attrs["copyfile"] = heap_.alloc<BuiltinObj>(BuiltinObj{"shutil.copyfile", [](VM& vm, const auto& a) {
            std::filesystem::copy_file(vm.heap().get<StringObj>(a.at(0)).data,
                                       vm.heap().get<StringObj>(a.at(1)).data,
                                       std::filesystem::copy_options::overwrite_existing);
            return a.at(1);
        }, nullptr});
        m.attrs["copy"] = m.attrs["copyfile"];
        m.attrs["copy2"] = m.attrs["copyfile"];
        m.attrs["rmtree"] = heap_.alloc<BuiltinObj>(BuiltinObj{"shutil.rmtree", [](VM& vm, const auto& a) {
            std::error_code ec;
            std::filesystem::remove_all(vm.heap().get<StringObj>(a.at(0)).data, ec);
            return Value::none();
        }, nullptr});
        m.attrs["which"] = heap_.alloc<BuiltinObj>(BuiltinObj{"shutil.which", [](VM& vm, const auto& a) {
            std::string cmd = vm.heap().get<StringObj>(a.at(0)).data;
            const char* path_env = std::getenv("PATH");
            if (!path_env) return Value::none();
            std::stringstream ss(path_env);
            std::string dir;
            while (std::getline(ss, dir, ':')) {
                std::filesystem::path full = std::filesystem::path(dir) / cmd;
                if (::access(full.c_str(), X_OK) == 0) return vm.heap().make_string(full.string());
            }
            return Value::none();
        }, nullptr});
    });

    add_mod("string", [&](ModuleObj& m) {
        m.attrs["ascii_lowercase"] = heap_.make_string("abcdefghijklmnopqrstuvwxyz");
        m.attrs["ascii_uppercase"] = heap_.make_string("ABCDEFGHIJKLMNOPQRSTUVWXYZ");
        m.attrs["ascii_letters"] = heap_.make_string("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ");
        m.attrs["digits"] = heap_.make_string("0123456789");
        m.attrs["hexdigits"] = heap_.make_string("0123456789abcdefABCDEF");
        m.attrs["octdigits"] = heap_.make_string("01234567");
        m.attrs["punctuation"] = heap_.make_string("!\"#$%&'()*+,-./:;<=>?@[\\]^_`{|}~");
        m.attrs["whitespace"] = heap_.make_string(" \t\n\r\x0b\x0c");
    });

    add_mod("subprocess", [&](ModuleObj& m) {
        m.attrs["PIPE"] = Value::from_int(-1);
        m.attrs["STDOUT"] = Value::from_int(-2);
        m.attrs["DEVNULL"] = Value::from_int(-3);
        auto run_impl = [](VM& vm, const std::vector<Value>& a) -> Value {
            std::string cmd;
            if (vm.heap().is<StringObj>(a.at(0))) {
                cmd = vm.heap().get<StringObj>(a[0]).data;
            } else {
                for (Value part : vm.to_vector(a[0])) {
                    if (!cmd.empty()) cmd += ' ';
                    cmd += vm.heap().get<StringObj>(part).data;
                }
            }
            FILE* fp = ::popen(cmd.c_str(), "r");
            std::string out;
            int rc = -1;
            if (fp) {
                char buf[4096];
                while (size_t n = std::fread(buf, 1, sizeof(buf), fp)) out.append(buf, n);
                int st = ::pclose(fp);
                rc = WIFEXITED(st) ? WEXITSTATUS(st) : st;
            }
            ModuleObj res{"CompletedProcess", "", {}};
            res.attrs["returncode"] = Value::from_int(rc);
            res.attrs["stdout"] = vm.heap().make_string(out);
            res.attrs["stderr"] = vm.heap().make_string("");
            return vm.heap().alloc<ModuleObj>(std::move(res));
        };
        m.attrs["run"] = heap_.alloc<BuiltinObj>(BuiltinObj{
            "subprocess.run",
            run_impl,
            [run_impl](VM& vm, const auto& a, const auto&) { return run_impl(vm, a); }
        });
        m.attrs["check_output"] = heap_.alloc<BuiltinObj>(BuiltinObj{
            "subprocess.check_output",
            [run_impl](VM& vm, const auto& a) {
                Value cp = run_impl(vm, a);
                return vm.heap().get<ModuleObj>(cp).attrs["stdout"];
            },
            nullptr
        });
    });

    // 25b. enum (Enum, IntEnum, StrEnum, Flag, IntFlag, EnumType, auto, unique, FlagBoundary)
    add_mod("enum", [&](ModuleObj& m) {
        Value enum_cls = heap_.alloc<ClassObj>(ClassObj{"Enum", {}, {}, {}});
        m.attrs["Enum"] = enum_cls;
        m.attrs["IntEnum"] = heap_.alloc<ClassObj>(ClassObj{"IntEnum", {enum_cls.as_obj()}, {}, {}});
        m.attrs["StrEnum"] = heap_.alloc<ClassObj>(ClassObj{"StrEnum", {enum_cls.as_obj()}, {}, {}});
        m.attrs["ReprEnum"] = heap_.alloc<ClassObj>(ClassObj{"ReprEnum", {enum_cls.as_obj()}, {}, {}});
        m.attrs["Flag"] = heap_.alloc<ClassObj>(ClassObj{"Flag", {enum_cls.as_obj()}, {}, {}});
        m.attrs["IntFlag"] = heap_.alloc<ClassObj>(ClassObj{"IntFlag", {enum_cls.as_obj()}, {}, {}});
        m.attrs["EnumType"] = get_global("type");
        m.attrs["EnumMeta"] = get_global("type");
        m.attrs["FlagBoundary"] = heap_.alloc<ClassObj>(ClassObj{"FlagBoundary", {enum_cls.as_obj()}, {}, {}});
        m.attrs["STRICT"] = heap_.make_string("strict");
        m.attrs["CONFORM"] = heap_.make_string("conform");
        m.attrs["EJECT"] = heap_.make_string("eject");
        m.attrs["KEEP"] = heap_.make_string("keep");
        auto auto_counter = std::make_shared<int64_t>(0);
        m.attrs["auto"] = heap_.alloc<BuiltinObj>(BuiltinObj{"enum.auto", [auto_counter](VM&, const auto&) {
            return Value::from_int(++(*auto_counter));
        }, nullptr});
        m.attrs["unique"] = heap_.alloc<BuiltinObj>(BuiltinObj{"enum.unique", [](VM&, const auto& a) { return a.at(0); }, nullptr});
        m.attrs["global_enum"] = m.attrs["unique"];
        m.attrs["verify"] = heap_.alloc<BuiltinObj>(BuiltinObj{"enum.verify", [](VM& vm, const auto&) {
            return vm.heap().alloc<BuiltinObj>(BuiltinObj{"enum.verify_dec", [](VM&, const auto& a) { return a.at(0); }, nullptr});
        }, nullptr});
        m.attrs["property"] = get_global("property");
        m.attrs["member"] = m.attrs["unique"];
        m.attrs["nonmember"] = m.attrs["unique"];
        m.attrs["_simple_enum"] = heap_.alloc<BuiltinObj>(BuiltinObj{"enum._simple_enum", [](VM& vm, const auto&) {
            return vm.heap().alloc<BuiltinObj>(BuiltinObj{"enum._simple_enum_dec", [](VM&, const auto& a) { return a.at(0); }, nullptr});
        }, nullptr});
    });

    // 26. Internal C-module aliases used by Python stdlib .py wrappers
    // `operator` / `_operator` and `collections` / `_collections` are provided by embedded pure-Python modules.
    modules_.erase("operator");
    modules_.erase("collections");
    modules_["_functools"] = modules_["functools"];
    modules_["_abc"] = modules_["abc"];
    modules_["_random"] = modules_["random"];
    modules_["_json"] = modules_["json"];
    modules_["_weakref"] = modules_["weakref"];
    modules_["_warnings"] = modules_["warnings"];
    modules_["_struct"] = modules_["struct"];
    modules_["_signal"] = modules_["signal"];
    modules_["_stat"] = modules_["stat"];

    // Populate sys.modules with all initially registered modules
    auto sys_it = modules_.find("sys");
    if (sys_it != modules_.end() && heap_.is<ModuleObj>(sys_it->second)) {
        auto& sys_attrs = heap_.get<ModuleObj>(sys_it->second).attrs;
        auto sm_it = sys_attrs.find("modules");
        if (sm_it != sys_attrs.end() && heap_.is<DictObj>(sm_it->second)) {
            auto& sm_dict = heap_.get<DictObj>(sm_it->second);
            for (const auto& [mname, mval] : modules_) {
                heap_.dict_set(sm_dict, heap_.make_string(mname), mval);
            }
        }
    }
}

} // namespace pysafe
