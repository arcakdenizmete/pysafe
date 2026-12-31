#include "pkg_manager.hpp"
#include "common.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <curl/curl.h>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>
#include <regex>
#include <sstream>
#include <sys/wait.h>
#include <unistd.h>
#include <unordered_map>
#include <unordered_set>
#include <zlib.h>

namespace fs = std::filesystem;

namespace pysafe {

namespace {

// ---------------- Pure C++23 SHA-256 (for PyPI wheel verification) ----------------
std::string compute_sha256(const std::string& input) {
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

std::string normalize_pkg_name(const std::string& s) {
    std::string out;
    bool prev_dash = false;
    for (unsigned char c : s) {
        if (c == '-' || c == '_' || c == '.') {
            if (!prev_dash) { out.push_back('-'); prev_dash = true; }
        } else {
            out.push_back(static_cast<char>(std::tolower(c)));
            prev_dash = false;
        }
    }
    return out;
}

std::string trim(const std::string& s) {
    size_t b = 0, e = s.size();
    while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
    return s.substr(b, e - b);
}

// ---------------- RAII libcurl HTTPS GET ----------------
size_t curl_write_cb(void* ptr, size_t size, size_t nmemb, void* userdata) {
    auto* buf = static_cast<std::string*>(userdata);
    size_t total = size * nmemb;
    buf->append(static_cast<const char*>(ptr), total);
    return total;
}

std::string http_get(const std::string& url) {
    static struct CurlGlobalInit {
        CurlGlobalInit() { curl_global_init(CURL_GLOBAL_DEFAULT); }
        ~CurlGlobalInit() { curl_global_cleanup(); }
    } curl_init;
    (void)curl_init;

    std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> curl(curl_easy_init(), &curl_easy_cleanup);
    if (!curl) throw PyError("RuntimeError", "failed to initialize libcurl");

    std::string body;
    curl_easy_setopt(curl.get(), CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl.get(), CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl.get(), CURLOPT_USERAGENT, "PySafeVM-pip/0.2.0");
    curl_easy_setopt(curl.get(), CURLOPT_TIMEOUT, 30L);
    curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, curl_write_cb);
    curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &body);

    CURLcode res = curl_easy_perform(curl.get());
    if (res != CURLE_OK) {
        throw PyError("OSError", std::string("HTTP request failed: ") + curl_easy_strerror(res));
    }
    long http_code = 0;
    curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &http_code);
    if (http_code < 200 || http_code >= 300) {
        throw PyError("RuntimeError", "HTTP " + std::to_string(http_code) + " for " + url);
    }
    return body;
}

// ---------------- Lightweight JSON helpers for PyPI JSON API ----------------
struct MiniJson {
    enum class Type { NUL, BOOL, NUM, STR, ARR, OBJ } type = Type::NUL;
    bool b = false;
    double num = 0.0;
    std::string str;
    std::vector<MiniJson> arr;
    std::unordered_map<std::string, MiniJson> obj;
};

struct MiniJsonParser {
    const std::string& s;
    size_t p = 0;
    void ws() { while (p < s.size() && std::isspace(static_cast<unsigned char>(s[p]))) ++p; }
    std::string parse_str() {
        ++p;
        std::string out;
        while (p < s.size() && s[p] != '"') {
            if (s[p] == '\\' && p + 1 < s.size()) {
                ++p;
                char esc = s[p++];
                switch (esc) {
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/': out.push_back('/'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    case 'u':
                        if (p + 4 <= s.size()) { p += 4; out.push_back('?'); }
                        break;
                    default: out.push_back(esc); break;
                }
            } else out.push_back(s[p++]);
        }
        if (p < s.size()) ++p;
        return out;
    }
    MiniJson parse() {
        ws();
        MiniJson v;
        if (p >= s.size()) return v;
        char c = s[p];
        if (c == '"') { v.type = MiniJson::Type::STR; v.str = parse_str(); return v; }
        if (c == '[') {
            v.type = MiniJson::Type::ARR; ++p; ws();
            if (p < s.size() && s[p] == ']') { ++p; return v; }
            while (p < s.size()) {
                v.arr.push_back(parse()); ws();
                if (p < s.size() && s[p] == ',') { ++p; continue; }
                if (p < s.size() && s[p] == ']') { ++p; break; }
                break;
            }
            return v;
        }
        if (c == '{') {
            v.type = MiniJson::Type::OBJ; ++p; ws();
            if (p < s.size() && s[p] == '}') { ++p; return v; }
            while (p < s.size()) {
                ws();
                std::string k = parse_str();
                ws(); if (p < s.size() && s[p] == ':') ++p;
                v.obj[std::move(k)] = parse(); ws();
                if (p < s.size() && s[p] == ',') { ++p; continue; }
                if (p < s.size() && s[p] == '}') { ++p; break; }
                break;
            }
            return v;
        }
        if (s.compare(p, 4, "true") == 0) { p += 4; v.type = MiniJson::Type::BOOL; v.b = true; return v; }
        if (s.compare(p, 5, "false") == 0) { p += 5; v.type = MiniJson::Type::BOOL; v.b = false; return v; }
        if (s.compare(p, 4, "null") == 0) { p += 4; return v; }
        size_t st = p;
        while (p < s.size() && (std::isdigit(static_cast<unsigned char>(s[p])) || s[p] == '-' || s[p] == '+' || s[p] == '.' || s[p] == 'e' || s[p] == 'E')) ++p;
        v.type = MiniJson::Type::NUM;
        if (p > st) v.num = std::stod(s.substr(st, p - st));
        return v;
    }
};

// ---------------- Metadata (.dist-info/METADATA) reader ----------------
struct PkgMeta {
    std::string name;
    std::string version;
    std::string summary;
    std::string home_page;
    std::string author;
    std::string license;
    std::string location;
    std::string dist_info_dir;
    std::vector<std::string> requires_dist;
};

PkgMeta parse_dist_info(const fs::path& dist_info, const std::string& site_dir) {
    PkgMeta m;
    m.location = site_dir;
    m.dist_info_dir = dist_info.string();
    std::ifstream ifs(dist_info / "METADATA");
    std::string line;
    while (std::getline(ifs, line)) {
        if (line.empty() || line == "\r") break;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        auto colon = line.find(':');
        if (colon == std::string::npos) continue;
        std::string key = line.substr(0, colon);
        std::string val = trim(line.substr(colon + 1));
        if (key == "Name") m.name = val;
        else if (key == "Version") m.version = val;
        else if (key == "Summary") m.summary = val;
        else if (key == "Home-page") m.home_page = val;
        else if (key == "Author") m.author = val;
        else if (key == "License") m.license = val;
        else if (key == "Requires-Dist") m.requires_dist.push_back(val);
    }
    return m;
}

std::vector<PkgMeta> scan_installed_packages(const std::string& site_dir) {
    std::vector<PkgMeta> res;
    std::error_code ec;
    if (!fs::exists(site_dir, ec) || !fs::is_directory(site_dir, ec)) return res;
    for (const auto& entry : fs::directory_iterator(site_dir, ec)) {
        if (!entry.is_directory(ec)) continue;
        std::string fname = entry.path().filename().string();
        if (fname.size() > 10 && fname.compare(fname.size() - 10, 10, ".dist-info") == 0) {
            PkgMeta pm = parse_dist_info(entry.path(), site_dir);
            if (!pm.name.empty()) res.push_back(std::move(pm));
        }
    }
    std::sort(res.begin(), res.end(), [](const PkgMeta& a, const PkgMeta& b) {
        return normalize_pkg_name(a.name) < normalize_pkg_name(b.name);
    });
    return res;
}

uint16_t read_le16(const std::string& b, size_t off) {
    return static_cast<uint16_t>(static_cast<unsigned char>(b[off])) |
           (static_cast<uint16_t>(static_cast<unsigned char>(b[off + 1])) << 8);
}

uint32_t read_le32(const std::string& b, size_t off) {
    return static_cast<uint32_t>(static_cast<unsigned char>(b[off])) |
           (static_cast<uint32_t>(static_cast<unsigned char>(b[off + 1])) << 8) |
           (static_cast<uint32_t>(static_cast<unsigned char>(b[off + 2])) << 16) |
           (static_cast<uint32_t>(static_cast<unsigned char>(b[off + 3])) << 24);
}

std::string inflate_raw(const std::string& data, size_t offset, size_t comp_size, size_t uncomp_size) {
    if (offset + comp_size > data.size()) throw PyError("ValueError", "corrupted wheel ZIP entry");
    z_stream zs{};
    if (inflateInit2(&zs, -MAX_WBITS) != Z_OK) throw PyError("RuntimeError", "zlib inflateInit2 failed");
    zs.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(data.data() + offset));
    zs.avail_in = static_cast<uInt>(comp_size);
    std::string out;
    out.reserve(uncomp_size);
    char buf[16384];
    int ret = Z_OK;
    while (ret == Z_OK) {
        zs.next_out = reinterpret_cast<Bytef*>(buf);
        zs.avail_out = sizeof(buf);
        ret = inflate(&zs, Z_NO_FLUSH);
        if (ret != Z_OK && ret != Z_STREAM_END) {
            inflateEnd(&zs);
            throw PyError("RuntimeError", "corrupted DEFLATE stream in wheel");
        }
        out.append(buf, sizeof(buf) - zs.avail_out);
    }
    inflateEnd(&zs);
    return out;
}

void install_wheel_file(const std::string& wheel_path, const std::string& site_dir) {
    std::ifstream ifs(wheel_path, std::ios::binary);
    if (!ifs) throw PyError("FileNotFoundError", "cannot open wheel: " + wheel_path);
    std::ostringstream oss;
    oss << ifs.rdbuf();
    auto files = extract_wheel_zip(oss.str(), site_dir);
    std::cout << "Successfully installed " << fs::path(wheel_path).filename().string()
              << " (" << files.size() << " files -> " << site_dir << ")\n";
}

// Forward declaration for dependency resolution
void install_from_pypi(const std::string& raw_spec, const std::string& site_dir,
                       bool no_deps, std::unordered_set<std::string>& visited);

// Shell-injection-free subprocess execution for git
int run_process(const std::vector<std::string>& argv) {
    pid_t pid = fork();
    if (pid < 0) throw PyError("OSError", "fork() failed");
    if (pid == 0) {
        std::vector<char*> cargs;
        cargs.reserve(argv.size() + 1);
        for (const auto& s : argv) cargs.push_back(const_cast<char*>(s.c_str()));
        cargs.push_back(nullptr);
        execvp(cargs[0], cargs.data());
        _exit(127);
    }
    int status = 0;
    if (waitpid(pid, &status, 0) < 0) throw PyError("OSError", "waitpid() failed");
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    return 1;
}

struct ProjectMeta {
    std::string name;
    std::string version = "0.0.0";
    std::string summary;
    std::vector<std::string> dependencies;
    fs::path src_root;
};

std::string strip_quotes(const std::string& s) {
    std::string t = trim(s);
    if (t.size() >= 2 && ((t.front() == '"' && t.back() == '"') || (t.front() == '\'' && t.back() == '\''))) {
        return t.substr(1, t.size() - 2);
    }
    return t;
}

ProjectMeta inspect_python_project(const fs::path& proj_dir) {
    ProjectMeta meta;
    meta.name = proj_dir.filename().string();
    meta.src_root = proj_dir;
    std::error_code ec;

    // Detect `src/` layout automatically
    fs::path src_sub = proj_dir / "src";
    if (fs::exists(src_sub, ec) && fs::is_directory(src_sub, ec)) {
        for (const auto& e : fs::directory_iterator(src_sub, ec)) {
            if ((e.is_directory(ec) && fs::exists(e.path() / "__init__.py", ec)) ||
                (e.is_regular_file(ec) && e.path().extension() == ".py")) {
                meta.src_root = src_sub;
                break;
            }
        }
    }

    // 1. Parse pyproject.toml ([project] section)
    fs::path pyproject = proj_dir / "pyproject.toml";
    if (fs::exists(pyproject, ec)) {
        std::ifstream ifs(pyproject);
        std::string line, section;
        bool in_deps = false;
        while (std::getline(ifs, line)) {
            auto hash = line.find('#');
            if (hash != std::string::npos) line = line.substr(0, hash);
            std::string t = trim(line);
            if (t.empty()) continue;
            if (t.front() == '[' && t.back() == ']') {
                section = t;
                in_deps = false;
                continue;
            }
            if (section == "[project]") {
                if (in_deps) {
                    auto rb = t.find(']');
                    std::string chunk = (rb != std::string::npos) ? t.substr(0, rb) : t;
                    std::stringstream ss(chunk);
                    std::string item;
                    while (std::getline(ss, item, ',')) {
                        std::string dep = strip_quotes(item);
                        if (!dep.empty()) meta.dependencies.push_back(dep);
                    }
                    if (rb != std::string::npos) in_deps = false;
                    continue;
                }
                auto eq = t.find('=');
                if (eq == std::string::npos) continue;
                std::string key = trim(t.substr(0, eq));
                std::string val = trim(t.substr(eq + 1));
                if (key == "name") meta.name = strip_quotes(val);
                else if (key == "version") meta.version = strip_quotes(val);
                else if (key == "description") meta.summary = strip_quotes(val);
                else if (key == "dependencies") {
                    auto lb = val.find('[');
                    if (lb != std::string::npos) {
                        std::string rest = val.substr(lb + 1);
                        auto rb = rest.find(']');
                        std::string chunk = (rb != std::string::npos) ? rest.substr(0, rb) : rest;
                        std::stringstream ss(chunk);
                        std::string item;
                        while (std::getline(ss, item, ',')) {
                            std::string dep = strip_quotes(item);
                            if (!dep.empty()) meta.dependencies.push_back(dep);
                        }
                        in_deps = (rb == std::string::npos);
                    }
                }
            }
        }
        return meta;
    }

    // 2. Fallback: setup.cfg
    fs::path setup_cfg = proj_dir / "setup.cfg";
    if (fs::exists(setup_cfg, ec)) {
        std::ifstream ifs(setup_cfg);
        std::string line, section;
        while (std::getline(ifs, line)) {
            std::string t = trim(line);
            if (t.empty() || t[0] == '#') continue;
            if (t.front() == '[' && t.back() == ']') { section = t; continue; }
            if (section == "[metadata]") {
                auto eq = t.find('=');
                if (eq == std::string::npos) continue;
                std::string key = trim(t.substr(0, eq));
                std::string val = trim(t.substr(eq + 1));
                if (key == "name") meta.name = val;
                else if (key == "version") meta.version = val;
                else if (key == "description") meta.summary = val;
            }
        }
        return meta;
    }

    // 3. Fallback: setup.py regex scan for name=... / version=...
    fs::path setup_py = proj_dir / "setup.py";
    if (fs::exists(setup_py, ec)) {
        std::ifstream ifs(setup_py);
        std::ostringstream oss;
        oss << ifs.rdbuf();
        std::string txt = oss.str();
        std::smatch m;
        if (std::regex_search(txt, m, std::regex(R"(name\s*=\s*['"]([^'"]+)['"])"))) meta.name = m[1].str();
        if (std::regex_search(txt, m, std::regex(R"(version\s*=\s*['"]([^'"]+)['"])"))) meta.version = m[1].str();
    }
    return meta;
}

void install_local_project(const std::string& path_str, const std::string& site_dir,
                           bool editable, bool no_deps,
                           std::unordered_set<std::string>& visited,
                           const std::string& origin_url = "") {
    fs::path proj_dir = fs::weakly_canonical(fs::absolute(path_str));
    std::error_code ec;
    if (!fs::exists(proj_dir, ec) || !fs::is_directory(proj_dir, ec)) {
        throw PyError("FileNotFoundError", "project directory not found: " + path_str);
    }

    ProjectMeta meta = inspect_python_project(proj_dir);
    std::string norm = normalize_pkg_name(meta.name);
    visited.insert(norm);

    fs::create_directories(site_dir);
    std::string dist_name = norm;
    std::replace(dist_name.begin(), dist_name.end(), '-', '_');
    std::string dist_info_name = dist_name + "-" + meta.version + ".dist-info";
    fs::path dist_info_dir = fs::path(site_dir) / dist_info_name;

    // Remove any previous dist-info for this package
    for (const auto& existing : scan_installed_packages(site_dir)) {
        if (normalize_pkg_name(existing.name) == norm) {
            fs::remove_all(existing.dist_info_dir, ec);
        }
    }
    fs::create_directories(dist_info_dir);

    std::vector<std::string> record_entries;

    if (editable) {
        std::string pth_name = "__editable__." + dist_name + ".pth";
        fs::path pth_path = fs::path(site_dir) / pth_name;
        std::ofstream pth(pth_path);
        pth << meta.src_root.string() << "\n";
        record_entries.push_back(pth_name);
    } else {
        static const std::unordered_set<std::string> skip_dirs = {
            ".git", ".hg", ".svn", "__pycache__", "build", "dist", "tests", "test", "venv", ".venv", "docs"
        };
        for (const auto& entry : fs::directory_iterator(meta.src_root, ec)) {
            std::string fn = entry.path().filename().string();
            if (fn.empty() || fn[0] == '.') continue;
            if (entry.is_directory(ec)) {
                if (skip_dirs.count(fn) || (fn.size() > 9 && fn.compare(fn.size() - 9, 9, ".egg-info") == 0)) continue;
                if (!fs::exists(entry.path() / "__init__.py", ec)) continue;
                fs::path dst_pkg = fs::path(site_dir) / fn;
                fs::remove_all(dst_pkg, ec);
                fs::create_directories(dst_pkg);
                for (const auto& sub : fs::recursive_directory_iterator(entry.path(), ec)) {
                    fs::path rel = fs::relative(sub.path(), meta.src_root, ec);
                    if (rel.string().find("__pycache__") != std::string::npos) continue;
                    fs::path dst_item = fs::path(site_dir) / rel;
                    if (sub.is_directory(ec)) {
                        fs::create_directories(dst_item);
                    } else if (sub.is_regular_file(ec)) {
                        fs::create_directories(dst_item.parent_path());
                        fs::copy_file(sub.path(), dst_item, fs::copy_options::overwrite_existing, ec);
                        record_entries.push_back(rel.string());
                    }
                }
            } else if (entry.is_regular_file(ec) && entry.path().extension() == ".py") {
                if (fn == "setup.py" || fn == "conftest.py") continue;
                fs::path dst_file = fs::path(site_dir) / fn;
                fs::copy_file(entry.path(), dst_file, fs::copy_options::overwrite_existing, ec);
                record_entries.push_back(fn);
            }
        }
    }

    // Write PEP 376 METADATA
    {
        std::ofstream mf(dist_info_dir / "METADATA");
        mf << "Metadata-Version: 2.1\n"
           << "Name: " << meta.name << "\n"
           << "Version: " << meta.version << "\n";
        if (!meta.summary.empty()) mf << "Summary: " << meta.summary << "\n";
        for (const auto& dep : meta.dependencies) mf << "Requires-Dist: " << dep << "\n";
        record_entries.push_back(dist_info_name + "/METADATA");
    }

    // Write PEP 610 direct_url.json
    {
        std::string url = origin_url.empty() ? ("file://" + proj_dir.string()) : origin_url;
        std::ofstream df(dist_info_dir / "direct_url.json");
        df << "{\"url\": \"" << url << "\", \"dir_info\": {\"editable\": "
           << (editable ? "true" : "false") << "}}\n";
        record_entries.push_back(dist_info_name + "/direct_url.json");
    }

    // Write PEP 376 RECORD
    {
        record_entries.push_back(dist_info_name + "/RECORD");
        std::ofstream rf(dist_info_dir / "RECORD");
        for (const auto& r : record_entries) rf << r << ",,\n";
    }

    std::cout << "Successfully installed " << meta.name << "-" << meta.version
              << (editable ? (" (editable -> " + meta.src_root.string() + ")") : (" -> " + site_dir)) << "\n";

    if (!no_deps) {
        for (const auto& dep : meta.dependencies) {
            install_from_pypi(dep, site_dir, no_deps, visited);
        }
    }
}

void install_from_git(const std::string& raw_spec, const std::string& site_dir,
                      bool editable, bool no_deps, std::unordered_set<std::string>& visited) {
    // Format: git+<url>[@<ref>][#subdirectory=<subpath>]
    std::string url = raw_spec.substr(4); // strip "git+"
    std::string subdir;
    auto hash_pos = url.find('#');
    if (hash_pos != std::string::npos) {
        std::string frag = url.substr(hash_pos + 1);
        url = url.substr(0, hash_pos);
        auto sub_pos = frag.find("subdirectory=");
        if (sub_pos != std::string::npos) {
            subdir = frag.substr(sub_pos + 13);
            auto amp = subdir.find('&');
            if (amp != std::string::npos) subdir = subdir.substr(0, amp);
        }
    }

    std::string ref;
    auto scheme_end = url.find("://");
    size_t search_from = (scheme_end == std::string::npos) ? 0 : (scheme_end + 3);
    auto at_pos = url.rfind('@');
    if (at_pos != std::string::npos && at_pos > search_from) {
        // Ensure '@' is after the host/path slash (not `user@host`)
        auto slash_pos = url.find('/', search_from);
        if (slash_pos != std::string::npos && at_pos > slash_pos) {
            ref = url.substr(at_pos + 1);
            url = url.substr(0, at_pos);
        }
    }

    // Determine clone target: persistent `<site>/../src/<repo>` for editable, temp dir otherwise
    std::string repo_name = fs::path(url).stem().string();
    if (repo_name.empty()) repo_name = "git_pkg";
    fs::path clone_dir;
    bool cleanup_clone = !editable;
    if (editable) {
        clone_dir = fs::path(site_dir).parent_path().parent_path() / "src" / repo_name;
        std::error_code ec;
        fs::remove_all(clone_dir, ec);
        fs::create_directories(clone_dir.parent_path());
    } else {
        clone_dir = fs::temp_directory_path() / ("pysafe_git_" + repo_name + "_" + std::to_string(getpid()));
        std::error_code ec;
        fs::remove_all(clone_dir, ec);
    }

    std::cout << "Cloning " << url << (ref.empty() ? "" : (" (ref=" + ref + ")")) << "\n";
    int rc = run_process({"git", "clone", "--quiet", url, clone_dir.string()});
    if (rc != 0) throw PyError("RuntimeError", "git clone failed for " + url);

    if (!ref.empty()) {
        int co = run_process({"git", "-C", clone_dir.string(), "checkout", "--quiet", ref});
        if (co != 0) {
            if (cleanup_clone) { std::error_code ec; fs::remove_all(clone_dir, ec); }
            throw PyError("RuntimeError", "git checkout failed for ref '" + ref + "'");
        }
    }

    fs::path pkg_root = subdir.empty() ? clone_dir : (clone_dir / subdir);
    try {
        install_local_project(pkg_root.string(), site_dir, editable, no_deps, visited, raw_spec);
    } catch (...) {
        if (cleanup_clone) { std::error_code ec; fs::remove_all(clone_dir, ec); }
        throw;
    }

    if (cleanup_clone) {
        std::error_code ec;
        fs::remove_all(clone_dir, ec);
    }
}

void install_from_pypi(const std::string& raw_spec, const std::string& site_dir,
                       bool no_deps, std::unordered_set<std::string>& visited) {
    // Parse `pkg==ver` or `pkg>=ver` or `pkg`
    std::string spec = trim(raw_spec);
    if (spec.empty() || spec[0] == '#') return;
    // Strip environment markers after `;`
    auto semi = spec.find(';');
    if (semi != std::string::npos) {
        std::string marker = spec.substr(semi + 1);
        if (marker.find("extra") != std::string::npos) return; // skip optional extras
        spec = trim(spec.substr(0, semi));
    }
    // Strip extras `[foo]`
    auto lbr = spec.find('[');
    if (lbr != std::string::npos) {
        auto rbr = spec.find(']', lbr);
        if (rbr != std::string::npos) spec.erase(lbr, rbr - lbr + 1);
    }

    std::string pkg_name = spec;
    std::string exact_ver;
    auto eq = spec.find("==");
    if (eq != std::string::npos) {
        pkg_name = trim(spec.substr(0, eq));
        exact_ver = trim(spec.substr(eq + 2));
    } else {
        for (const char* sep : {">=", "<=", "~=", "!=", ">", "<"}) {
            auto pos = spec.find(sep);
            if (pos != std::string::npos) { pkg_name = trim(spec.substr(0, pos)); break; }
        }
    }

    std::string norm = normalize_pkg_name(pkg_name);
    if (norm.empty() || visited.count(norm)) return;
    visited.insert(norm);

    // Check if already installed
    for (const auto& inst : scan_installed_packages(site_dir)) {
        if (normalize_pkg_name(inst.name) == norm && (exact_ver.empty() || inst.version == exact_ver)) {
            std::cout << "Requirement already satisfied: " << inst.name << "==" << inst.version
                      << " in " << site_dir << "\n";
            return;
        }
    }

    std::string url = exact_ver.empty()
                          ? ("https://pypi.org/pypi/" + norm + "/json")
                          : ("https://pypi.org/pypi/" + norm + "/" + exact_ver + "/json");
    std::cout << "Collecting " << (exact_ver.empty() ? pkg_name : (pkg_name + "==" + exact_ver)) << "\n";
    std::string json_text = http_get(url);
    MiniJson root = MiniJsonParser{json_text, 0}.parse();

    std::string version = root.obj["info"].obj["version"].str;
    std::string wheel_url, wheel_filename, expected_sha256;

    // Pick best pure-Python wheel (`none-any.whl`)
    const auto& urls = root.obj["urls"].arr;
    for (const auto& u : urls) {
        auto it_pt = u.obj.find("packagetype");
        auto it_fn = u.obj.find("filename");
        if (it_pt == u.obj.end() || it_pt->second.str != "bdist_wheel" || it_fn == u.obj.end()) continue;
        const std::string& fn = it_fn->second.str;
        if (fn.find("-none-any.whl") != std::string::npos) {
            wheel_url = u.obj.at("url").str;
            wheel_filename = fn;
            auto it_dig = u.obj.find("digests");
            if (it_dig != u.obj.end()) {
                auto it_sha = it_dig->second.obj.find("sha256");
                if (it_sha != it_dig->second.obj.end()) expected_sha256 = it_sha->second.str;
            }
            break;
        }
    }

    if (wheel_url.empty()) {
        throw PyError("RuntimeError", "No pure-Python wheel (*-none-any.whl) available on PyPI for '" + pkg_name + "'");
    }

    std::cout << "  Downloading " << wheel_filename << "\n";
    std::string wheel_bytes = http_get(wheel_url);
    if (!expected_sha256.empty()) {
        std::string actual_sha = compute_sha256(wheel_bytes);
        if (actual_sha != expected_sha256) {
            throw PyError("RuntimeError", "SHA-256 mismatch for " + wheel_filename);
        }
    }

    auto extracted = extract_wheel_zip(wheel_bytes, site_dir);
    std::cout << "Successfully installed " << pkg_name << "-" << version
              << " (" << extracted.size() << " files)\n";

    // Install transitive dependencies
    if (!no_deps) {
        auto it_req = root.obj["info"].obj.find("requires_dist");
        if (it_req != root.obj["info"].obj.end() && it_req->second.type == MiniJson::Type::ARR) {
            for (const auto& dep : it_req->second.arr) {
                if (dep.type == MiniJson::Type::STR) {
                    install_from_pypi(dep.str, site_dir, no_deps, visited);
                }
            }
        }
    }
}

} // namespace

// ---------------- Public API ----------------

std::vector<std::string> extract_wheel_zip(const std::string& zip, const std::string& dest_dir) {
    if (zip.size() < 22) throw PyError("ValueError", "invalid wheel/ZIP archive (too small)");
    // Locate End of Central Directory signature 0x06054b50
    size_t eocd = std::string::npos;
    size_t min_pos = (zip.size() > 65557) ? (zip.size() - 65557) : 0;
    for (size_t i = zip.size() - 22; ; --i) {
        if (read_le32(zip, i) == 0x06054b50U) { eocd = i; break; }
        if (i == min_pos) break;
    }
    if (eocd == std::string::npos) throw PyError("ValueError", "ZIP EOCD record not found");

    uint16_t entries = read_le16(zip, eocd + 10);
    uint32_t cd_offset = read_le32(zip, eocd + 16);

    fs::create_directories(dest_dir);
    fs::path canonical_dest = fs::weakly_canonical(dest_dir);
    std::vector<std::string> extracted;

    size_t pos = cd_offset;
    for (uint16_t i = 0; i < entries; ++i) {
        if (pos + 46 > zip.size() || read_le32(zip, pos) != 0x02014b50U) {
            throw PyError("ValueError", "corrupted ZIP central directory");
        }
        uint16_t method = read_le16(zip, pos + 10);
        uint32_t comp_sz = read_le32(zip, pos + 20);
        uint32_t uncomp_sz = read_le32(zip, pos + 24);
        uint16_t name_len = read_le16(zip, pos + 28);
        uint16_t extra_len = read_le16(zip, pos + 30);
        uint16_t comment_len = read_le16(zip, pos + 32);
        uint32_t local_hdr_off = read_le32(zip, pos + 42);
        if (pos + 46 + name_len > zip.size()) throw PyError("ValueError", "corrupted ZIP filename");
        std::string filename = zip.substr(pos + 46, name_len);
        pos += 46 + name_len + extra_len + comment_len;

        // Zip-Slip path traversal protection!
        if (filename.empty() || filename[0] == '/' || filename.find("..") != std::string::npos) {
            throw PyError("ValueError", "unsafe path in wheel archive: " + filename);
        }
        fs::path out_path = fs::weakly_canonical(canonical_dest / filename);
        if (out_path.string().rfind(canonical_dest.string(), 0) != 0) {
            throw PyError("ValueError", "path traversal detected in wheel: " + filename);
        }
        if (filename.back() == '/') {
            fs::create_directories(out_path);
            continue;
        }
        if (local_hdr_off + 30 > zip.size() || read_le32(zip, local_hdr_off) != 0x04034b50U) {
            throw PyError("ValueError", "corrupted ZIP local header");
        }
        uint16_t l_name = read_le16(zip, local_hdr_off + 26);
        uint16_t l_extra = read_le16(zip, local_hdr_off + 28);
        size_t data_off = local_hdr_off + 30 + l_name + l_extra;

        std::string content;
        if (method == 0) {
            if (data_off + comp_sz > zip.size()) throw PyError("ValueError", "truncated ZIP entry");
            content = zip.substr(data_off, comp_sz);
        } else if (method == 8) {
            content = inflate_raw(zip, data_off, comp_sz, uncomp_sz);
        } else {
            throw PyError("RuntimeError", "unsupported ZIP compression method: " + std::to_string(method));
        }

        fs::create_directories(out_path.parent_path());
        std::ofstream ofs(out_path, std::ios::binary);
        if (!ofs) throw PyError("OSError", "cannot write file: " + out_path.string());
        ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
        extracted.push_back(filename);
    }
    return extracted;
}

std::string detect_active_venv(const std::string& exe_path) {
    std::error_code ec;
    if (!exe_path.empty()) {
        fs::path p = fs::absolute(exe_path, ec);
        // If exe is `<venv>/bin/pysafe`, check `<venv>/pyvenv.cfg`
        fs::path candidate = p.parent_path().parent_path();
        if (fs::exists(candidate / "pyvenv.cfg", ec)) return candidate.string();
    }
    if (const char* venv = std::getenv("VIRTUAL_ENV")) {
        if (*venv && fs::exists(fs::path(venv) / "pyvenv.cfg", ec)) return std::string(venv);
        if (*venv && fs::exists(venv, ec)) return std::string(venv);
    }
    return "";
}

bool venv_includes_system_site(const std::string& venv_root) {
    std::ifstream ifs(fs::path(venv_root) / "pyvenv.cfg");
    std::string line;
    while (std::getline(ifs, line)) {
        auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        if (trim(line.substr(0, eq)) == "include-system-site-packages") {
            return trim(line.substr(eq + 1)) == "true";
        }
    }
    return false;
}

std::string resolve_pip_site_packages(const std::string& exe_path, const std::string& explicit_target) {
    if (!explicit_target.empty()) return explicit_target;
    std::string venv = detect_active_venv(exe_path);
    if (!venv.empty()) {
        fs::path sp = fs::path(venv) / "lib/python3.14/site-packages";
        fs::create_directories(sp);
        return sp.string();
    }
    if (const char* home = std::getenv("HOME")) {
        fs::path sp = fs::path(home) / ".local/lib/python3.14/site-packages";
        fs::create_directories(sp);
        return sp.string();
    }
    return "./site-packages";
}

void create_venv(const std::string& target_dir,
                 const std::string& pysafe_executable,
                 const VenvOptions& opts) {
    fs::path root = fs::absolute(target_dir);
    std::error_code ec;
    if (opts.clear && fs::exists(root, ec)) {
        fs::remove_all(root);
    }

    fs::path bin_dir = root / "bin";
    fs::path site_dir = root / "lib/python3.14/site-packages";
    fs::create_directories(bin_dir);
    fs::create_directories(site_dir);

    fs::path exe_real = fs::weakly_canonical(pysafe_executable, ec);
    if (exe_real.empty()) exe_real = fs::absolute(pysafe_executable);

    // Symlink pysafe, python, python3 into <venv>/bin/
    for (const char* name : {"pysafe", "python", "python3"}) {
        fs::path link = bin_dir / name;
        if (fs::exists(link, ec) || fs::is_symlink(link, ec)) fs::remove(link, ec);
        fs::create_symlink(exe_real, link);
    }

    // Write pyvenv.cfg
    {
        std::ofstream cfg(root / "pyvenv.cfg");
        cfg << "home = " << exe_real.parent_path().string() << "\n"
            << "implementation = PySafeVM\n"
            << "version = 3.14.0\n"
            << "include-system-site-packages = " << (opts.system_site_packages ? "true" : "false") << "\n";
        if (!opts.prompt.empty()) cfg << "prompt = " << opts.prompt << "\n";
    }

    // Write <venv>/bin/pip and <venv>/bin/pysafe-pip
    for (const char* pip_name : {"pip", "pip3", "pysafe-pip"}) {
        fs::path pip_path = bin_dir / pip_name;
        {
            std::ofstream pf(pip_path);
            pf << "#!/usr/bin/env bash\n"
               << "exec \"" << (bin_dir / "pysafe").string() << "\" -m pip \"$@\"\n";
        }
        fs::permissions(pip_path,
                        fs::perms::owner_all | fs::perms::group_read | fs::perms::group_exec |
                        fs::perms::others_read | fs::perms::others_exec,
                        fs::perm_options::replace);
    }

    // Write <venv>/bin/activate
    std::string prompt = opts.prompt.empty() ? root.filename().string() : opts.prompt;
    {
        std::ofstream act(bin_dir / "activate");
        act << "# PySafeVM virtual environment activation script\n"
            << "deactivate () {\n"
            << "    if [ -n \"${_OLD_VIRTUAL_PATH:-}\" ]; then\n"
            << "        PATH=\"$_OLD_VIRTUAL_PATH\"; export PATH; unset _OLD_VIRTUAL_PATH\n"
            << "    fi\n"
            << "    if [ -n \"${_OLD_VIRTUAL_PS1:-}\" ]; then\n"
            << "        PS1=\"$_OLD_VIRTUAL_PS1\"; export PS1; unset _OLD_VIRTUAL_PS1\n"
            << "    fi\n"
            << "    unset VIRTUAL_ENV\n"
            << "    unset -f deactivate\n"
            << "}\n"
            << "VIRTUAL_ENV=\"" << root.string() << "\"\n"
            << "export VIRTUAL_ENV\n"
            << "_OLD_VIRTUAL_PATH=\"$PATH\"\n"
            << "PATH=\"$VIRTUAL_ENV/bin:$PATH\"\n"
            << "export PATH\n"
            << "_OLD_VIRTUAL_PS1=\"${PS1:-}\"\n"
            << "PS1=\"(" << prompt << ") ${PS1:-}\"\n"
            << "export PS1\n";
    }
}

int run_venv_cli(const std::vector<std::string>& args, const std::string& pysafe_exe) {
    VenvOptions opts;
    std::string target;
    for (size_t i = 0; i < args.size(); ++i) {
        if (args[i] == "-h" || args[i] == "--help") {
            std::cout << "Usage: pysafe -m venv [--system-site-packages] [--clear] [--prompt NAME] ENV_DIR\n";
            return 0;
        } else if (args[i] == "--system-site-packages") opts.system_site_packages = true;
        else if (args[i] == "--clear") opts.clear = true;
        else if (args[i] == "--prompt" && i + 1 < args.size()) opts.prompt = args[++i];
        else if (!args[i].empty() && args[i][0] != '-') target = args[i];
    }
    if (target.empty()) {
        std::cerr << "Usage: pysafe -m venv ENV_DIR\n";
        return 2;
    }
    try {
        create_venv(target, pysafe_exe, opts);
        std::cout << "[PySafeVM] Created virtual environment at " << fs::absolute(target).string() << "\n"
                  << "Activate with: source " << target << "/bin/activate\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "venv error: " << ex.what() << "\n";
        return 1;
    }
}

int run_pip_cli(const std::vector<std::string>& args, const std::string& pysafe_exe) {
    if (args.empty() || args[0] == "-h" || args[0] == "--help") {
        std::cout << "PySafeVM Native pip Client (C++23, zero libpython)\n"
                  << "Usage: pysafe -m pip <command> [options]\n\n"
                  << "Commands:\n"
                  << "  install [-e] <pkg|pkg==ver|file.whl|dir|git+url[@ref]> [-r req.txt] [--target DIR] [--no-deps]\n"
                  << "  uninstall [-y] <pkg> ...\n"
                  << "  list [--target DIR]\n"
                  << "  freeze [--target DIR]\n"
                  << "  show <pkg> [--target DIR]\n"
                  << "  info <pkg>        Query live PyPI package metadata\n";
        return 0;
    }

    const std::string& cmd = args[0];
    std::string explicit_target;
    bool no_deps = false;
    struct InstallTarget { std::string spec; bool editable = false; };
    std::vector<InstallTarget> targets;
    std::vector<std::string> req_files;

    for (size_t i = 1; i < args.size(); ++i) {
        if ((args[i] == "-t" || args[i] == "--target") && i + 1 < args.size()) explicit_target = args[++i];
        else if (args[i] == "--no-deps") no_deps = true;
        else if (args[i] == "-y" || args[i] == "--yes") {}
        else if ((args[i] == "-e" || args[i] == "--editable") && i + 1 < args.size()) {
            targets.push_back(InstallTarget{args[++i], true});
        } else if (args[i] == "-r" && i + 1 < args.size()) req_files.push_back(args[++i]);
        else if (!args[i].empty() && args[i][0] != '-') targets.push_back(InstallTarget{args[i], false});
    }

    std::string site_dir = resolve_pip_site_packages(pysafe_exe, explicit_target);

    try {
        if (cmd == "list") {
            auto pkgs = scan_installed_packages(site_dir);
            std::cout << std::left << std::setw(30) << "Package" << "Version\n"
                      << std::string(42, '-') << "\n";
            for (const auto& p : pkgs) {
                std::cout << std::left << std::setw(30) << p.name << p.version << "\n";
            }
            return 0;
        }
        if (cmd == "freeze") {
            for (const auto& p : scan_installed_packages(site_dir)) {
                std::cout << p.name << "==" << p.version << "\n";
            }
            return 0;
        }
        if (cmd == "show") {
            auto pkgs = scan_installed_packages(site_dir);
            for (const auto& t : targets) {
                std::string norm = normalize_pkg_name(t.spec);
                bool found = false;
                for (const auto& p : pkgs) {
                    if (normalize_pkg_name(p.name) == norm) {
                        std::cout << "Name: " << p.name << "\n"
                                  << "Version: " << p.version << "\n"
                                  << "Summary: " << p.summary << "\n"
                                  << "Home-page: " << p.home_page << "\n"
                                  << "Author: " << p.author << "\n"
                                  << "License: " << p.license << "\n"
                                  << "Location: " << p.location << "\n";
                        found = true;
                        break;
                    }
                }
                if (!found) { std::cerr << "WARNING: Package(s) not found: " << t.spec << "\n"; return 1; }
            }
            return 0;
        }
        if (cmd == "info") {
            if (targets.empty()) { std::cerr << "Usage: pip info <package>\n"; return 2; }
            std::string json_text = http_get("https://pypi.org/pypi/" + normalize_pkg_name(targets[0].spec) + "/json");
            MiniJson root = MiniJsonParser{json_text, 0}.parse();
            const auto& info = root.obj["info"].obj;
            std::cout << "Name: " << info.at("name").str << "\n"
                      << "Version: " << info.at("version").str << "\n"
                      << "Summary: " << info.at("summary").str << "\n";
            return 0;
        }
        if (cmd == "install") {
            for (const auto& rf : req_files) {
                std::ifstream ifs(rf);
                if (!ifs) throw PyError("FileNotFoundError", "cannot open requirements file: " + rf);
                std::string line;
                while (std::getline(ifs, line)) {
                    std::string t = trim(line);
                    if (t.empty() || t[0] == '#') continue;
                    if (t.rfind("-e ", 0) == 0) targets.push_back(InstallTarget{trim(t.substr(3)), true});
                    else targets.push_back(InstallTarget{t, false});
                }
            }
            if (targets.empty()) { std::cerr << "ERROR: You must give at least one requirement to install\n"; return 2; }
            std::unordered_set<std::string> visited;
            for (const auto& t : targets) {
                const std::string& sp = t.spec;
                if (sp.rfind("git+", 0) == 0) {
                    install_from_git(sp, site_dir, t.editable, no_deps, visited);
                } else if (sp.size() > 4 && sp.compare(sp.size() - 4, 4, ".whl") == 0 && fs::exists(sp)) {
                    install_wheel_file(sp, site_dir);
                } else if (t.editable || fs::is_directory(sp)) {
                    install_local_project(sp, site_dir, t.editable, no_deps, visited);
                } else {
                    install_from_pypi(sp, site_dir, no_deps, visited);
                }
            }
            return 0;
        }
        if (cmd == "uninstall") {
            auto pkgs = scan_installed_packages(site_dir);
            for (const auto& t : targets) {
                std::string norm = normalize_pkg_name(t.spec);
                bool found = false;
                for (const auto& p : pkgs) {
                    if (normalize_pkg_name(p.name) != norm) continue;
                    found = true;
                    fs::path rec = fs::path(p.dist_info_dir) / "RECORD";
                    size_t removed = 0;
                    if (fs::exists(rec)) {
                        std::ifstream ifs(rec);
                        std::string line;
                        while (std::getline(ifs, line)) {
                            auto comma = line.find(',');
                            std::string rel = (comma == std::string::npos) ? trim(line) : trim(line.substr(0, comma));
                            if (rel.empty() || rel.find("..") != std::string::npos) continue;
                            fs::path fp = fs::path(site_dir) / rel;
                            std::error_code ec;
                            if (fs::remove(fp, ec)) ++removed;
                        }
                    }
                    std::error_code ec;
                    fs::remove_all(p.dist_info_dir, ec);
                    std::cout << "Successfully uninstalled " << p.name << "-" << p.version
                              << " (" << removed << " files removed)\n";
                    break;
                }
                if (!found) { std::cerr << "WARNING: Skipping " << t.spec << " as it is not installed.\n"; }
            }
            return 0;
        }
        std::cerr << "Unknown pip command: " << cmd << "\n";
        return 2;
    } catch (const std::exception& ex) {
        std::cerr << "ERROR: " << ex.what() << "\n";
        return 1;
    }
}

} // namespace pysafe
