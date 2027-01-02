#include "compiler.hpp"
#include "cpyext.hpp"
#include "ffi_bridge.hpp"
#include "lexer.hpp"
#include "parser.hpp"
#include "pkg_manager.hpp"
#include "vm.hpp"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace fs = std::filesystem;

namespace pysafe {

namespace {

void load_pth_files(const fs::path& site_dir, std::vector<std::string>& out) {
    std::error_code ec;
    if (!fs::exists(site_dir, ec) || !fs::is_directory(site_dir, ec)) return;
    for (const auto& entry : fs::directory_iterator(site_dir, ec)) {
        if (!entry.is_regular_file(ec)) continue;
        std::string fn = entry.path().filename().string();
        if (fn.size() <= 4 || fn.compare(fn.size() - 4, 4, ".pth") != 0) continue;
        std::ifstream ifs(entry.path());
        std::string line;
        while (std::getline(ifs, line)) {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.pop_back();
            size_t b = 0;
            while (b < line.size() && (line[b] == ' ' || line[b] == '\t')) ++b;
            line = line.substr(b);
            if (line.empty() || line[0] == '#' || line.rfind("import ", 0) == 0) continue;
            fs::path p = fs::path(line).is_absolute() ? fs::path(line) : (site_dir / line);
            if (fs::exists(p, ec) && fs::is_directory(p, ec)) {
                std::string s = p.string();
                if (std::find(out.begin(), out.end(), s) == out.end()) out.push_back(std::move(s));
            }
        }
    }
}

void scan_python_dirs(const fs::path& base, const std::string& suffix, std::vector<std::string>& out) {
    std::error_code ec;
    if (!fs::exists(base, ec) || !fs::is_directory(base, ec)) return;
    std::vector<fs::path> py_dirs;
    for (const auto& entry : fs::directory_iterator(base, ec)) {
        if (!entry.is_directory(ec)) continue;
        std::string name = entry.path().filename().string();
        if (name.rfind("python3.", 0) == 0) {
            py_dirs.push_back(entry.path());
        }
    }
    // Prefer newest Python 3.x version first
    std::sort(py_dirs.begin(), py_dirs.end(), std::greater<>());
    for (const auto& pd : py_dirs) {
        fs::path target = suffix.empty() ? pd : (pd / suffix);
        if (fs::exists(target, ec) && fs::is_directory(target, ec)) {
            std::string s = target.string();
            if (std::find(out.begin(), out.end(), s) == out.end()) {
                out.push_back(std::move(s));
            }
            if (suffix == "site-packages") {
                load_pth_files(target, out);
            }
        }
    }
}

void bind_module_ref_recursive(Heap& heap, const std::shared_ptr<Chunk>& chunk, ObjRef mod_ref) {
    if (!chunk) return;
    for (Value c : chunk->constants) {
        if (heap.is<FunctionObj>(c)) {
            auto& fn = heap.get<FunctionObj>(c);
            if (fn.module_ref.generation == 0) {
                fn.module_ref = mod_ref;
                bind_module_ref_recursive(heap, fn.chunk, mod_ref);
            }
        }
    }
}

} // namespace

void VM::add_search_path(const std::string& dir) {
    if (dir.empty()) return;
    if (std::find(search_paths_.begin(), search_paths_.end(), dir) == search_paths_.end()) {
        search_paths_.insert(search_paths_.begin(), dir);
    }
}

void VM::set_executable_path(const std::string& exe_path) {
    exe_path_ = exe_path;
    init_search_paths();
    // Refresh sys.path and sys.executable
    auto it = modules_.find("sys");
    if (it != modules_.end() && heap_.is<ModuleObj>(it->second)) {
        auto& attrs = heap_.get<ModuleObj>(it->second).attrs;
        attrs["executable"] = heap_.make_string(exe_path_);
        std::vector<Value> paths;
        for (const auto& p : search_paths_) paths.push_back(heap_.make_string(p));
        attrs["path"] = heap_.alloc<ListObj>(ListObj{std::move(paths)});
    }
}

void VM::init_search_paths() {
    search_paths_.clear();
    search_paths_.push_back(".");

    if (const char* pypath = std::getenv("PYTHONPATH")) {
        std::stringstream ss(pypath);
        std::string item;
        while (std::getline(ss, item, ':')) {
            if (!item.empty()) search_paths_.push_back(item);
        }
    }

    std::string active_venv = detect_active_venv(exe_path_);
    bool include_sys_site = true;
    if (!active_venv.empty()) {
        scan_python_dirs(fs::path(active_venv) / "lib", "site-packages", search_paths_);
        scan_python_dirs(fs::path(active_venv) / "lib64", "site-packages", search_paths_);
        include_sys_site = venv_includes_system_site(active_venv);
    }

    if (include_sys_site) {
        if (const char* home = std::getenv("HOME")) {
            scan_python_dirs(fs::path(home) / ".local/lib", "site-packages", search_paths_);
            scan_python_dirs(fs::path(home) / ".local/lib64", "site-packages", search_paths_);
        }
        scan_python_dirs("/usr/local/lib", "site-packages", search_paths_);
        scan_python_dirs("/usr/local/lib64", "site-packages", search_paths_);
        scan_python_dirs("/usr/lib", "site-packages", search_paths_);
        scan_python_dirs("/usr/lib64", "site-packages", search_paths_);
    }

    // System Python stdlib .py directories (always available for stdlib modules)
    scan_python_dirs("/usr/lib64", "", search_paths_);
    scan_python_dirs("/usr/lib", "", search_paths_);
}

Value VM::import_module(const std::string& raw_name, int relative_level, const std::string& current_pkg) {
    std::string full_name = raw_name;

    if (relative_level > 0) {
        std::string base = current_pkg;
        for (int i = 1; i < relative_level; ++i) {
            auto dot = base.rfind('.');
            if (dot == std::string::npos) { base.clear(); break; }
            base = base.substr(0, dot);
        }
        if (base.empty()) full_name = raw_name;
        else if (raw_name.empty()) full_name = base;
        else full_name = base + "." + raw_name;
    }

    auto cached = modules_.find(full_name);
    if (cached != modules_.end()) return cached->second;

    // Handle dotted imports: load parent package first (e.g., `import pkg.sub`)
    std::vector<std::string> parts;
    {
        std::stringstream ss(full_name);
        std::string part;
        while (std::getline(ss, part, '.')) {
            if (!part.empty()) parts.push_back(part);
        }
    }
    if (parts.empty()) {
        throw PyError("ModuleNotFoundError", "empty module name");
    }

    // Build relative filesystem path from module parts
    fs::path rel_path;
    for (const auto& p : parts) rel_path /= p;

    std::string found_file;
    bool is_pkg = false;
    std::error_code ec;
    const EmbeddedModule* embedded = find_embedded_module(full_name);
    if (embedded) {
        found_file = "<frozen " + full_name + ">";
        is_pkg = embedded->is_pkg;
    }

    // Helper to keep sys.modules in sync
    auto sync_sys_modules = [&](const std::string& name, Value val, bool remove = false) {
        auto sit = modules_.find("sys");
        if (sit == modules_.end() || !heap_.is<ModuleObj>(sit->second)) return;
        auto& sattrs = heap_.get<ModuleObj>(sit->second).attrs;
        auto smit = sattrs.find("modules");
        if (smit == sattrs.end() || !heap_.is<DictObj>(smit->second)) return;
        auto& smdict = heap_.get<DictObj>(smit->second);
        if (remove) heap_.dict_del(smdict, heap_.make_string(name));
        else heap_.dict_set(smdict, heap_.make_string(name), val);
    };

    // Build effective search paths: dynamic sys.path entries + configured search_paths_
    std::vector<std::string> effective_paths;
    {
        auto sit = modules_.find("sys");
        if (sit != modules_.end() && heap_.is<ModuleObj>(sit->second)) {
            auto& sattrs = heap_.get<ModuleObj>(sit->second).attrs;
            auto spit = sattrs.find("path");
            if (spit != sattrs.end() && heap_.is<ListObj>(spit->second)) {
                for (Value pv : heap_.get<ListObj>(spit->second).items) {
                    if (heap_.is<StringObj>(pv)) effective_paths.push_back(heap_.get<StringObj>(pv).data);
                }
            }
        }
        for (const auto& rp : search_paths_) {
            if (std::find(effective_paths.begin(), effective_paths.end(), rp) == effective_paths.end()) {
                effective_paths.push_back(rp);
            }
        }
    }

    for (const auto& root : effective_paths) {
        if (embedded) break;
        fs::path pkg_init = fs::path(root) / rel_path / "__init__.py";
        if (fs::exists(pkg_init, ec) && fs::is_regular_file(pkg_init, ec)) {
            found_file = pkg_init.string();
            is_pkg = true;
            break;
        }
        fs::path py_file = fs::path(root) / rel_path;
        py_file += ".py";
        if (fs::exists(py_file, ec) && fs::is_regular_file(py_file, ec)) {
            found_file = py_file.string();
            is_pkg = false;
            break;
        }
    }

    if (found_file.empty()) {
        // Try loading native shared library (.so) directly via libffi / dlopen!
        std::string found_so;
        for (const auto& root : effective_paths) {
            fs::path so1 = fs::path(root) / rel_path;
            so1 += ".so";
            if (fs::exists(so1, ec) && fs::is_regular_file(so1, ec)) { found_so = so1.string(); break; }

            fs::path parent_dir = (fs::path(root) / rel_path).parent_path();
            std::string stem = parts.back();
            fs::path so2 = parent_dir / ("lib" + stem + ".so");
            if (fs::exists(so2, ec) && fs::is_regular_file(so2, ec)) { found_so = so2.string(); break; }

            if (fs::exists(parent_dir, ec) && fs::is_directory(parent_dir, ec)) {
                std::string prefix = stem + ".cpython-";
                for (const auto& entry : fs::directory_iterator(parent_dir, ec)) {
                    if (!entry.is_regular_file(ec)) continue;
                    std::string fn = entry.path().filename().string();
                    if (fn.rfind(prefix, 0) == 0 && fn.size() > 3 && fn.compare(fn.size() - 3, 3, ".so") == 0) {
                        found_so = entry.path().string();
                        break;
                    }
                }
                if (!found_so.empty()) break;
            }
        }
        if (!found_so.empty()) {
            // First try CPython C-API emulation layer (PyInit_<stem>) — zero libpython!
            Value ext_mod;
            if (cpyext_try_load_module(*this, found_so, parts.back(), ext_mod, full_name)) {
                modules_[full_name] = ext_mod;
                sync_sys_modules(full_name, ext_mod);
                return ext_mod;
            }
            // Otherwise fall back to plain C shared library via libffi!
            Value lib_val = ffi_load_library(*this, found_so);
            modules_[full_name] = lib_val;
            sync_sys_modules(full_name, lib_val);
            return lib_val;
        }

        // Check if parent module exists and has attribute (e.g., `import os.path`)
        if (parts.size() >= 2) {
            std::string parent_name = full_name.substr(0, full_name.rfind('.'));
            std::string child_name = parts.back();
            auto pit = modules_.find(parent_name);
            if (pit == modules_.end()) {
                try {
                    Value parent_mod = import_module(parent_name, 0, "");
                    if (heap_.is<ModuleObj>(parent_mod)) {
                        const auto& attrs = heap_.get<ModuleObj>(parent_mod).attrs;
                        auto ait = attrs.find(child_name);
                        if (ait != attrs.end()) {
                            modules_[full_name] = ait->second;
                            return ait->second;
                        }
                    }
                } catch (...) {}
            } else if (heap_.is<ModuleObj>(pit->second)) {
                const auto& attrs = heap_.get<ModuleObj>(pit->second).attrs;
                auto ait = attrs.find(child_name);
                if (ait != attrs.end()) {
                    modules_[full_name] = ait->second;
                    return ait->second;
                }
            }
        }
        throw PyError("ModuleNotFoundError", "No module named '" + full_name + "'");
    }

    // If loading a submodule, ensure parent package is loaded and attach child to parent
    Value parent_mod_val = Value::none();
    if (parts.size() > 1) {
        std::string parent_name = full_name.substr(0, full_name.rfind('.'));
        parent_mod_val = import_module(parent_name, 0, "");
    }

    std::string source;
    if (embedded) {
        source = embedded->source;
    } else {
        std::ifstream ifs(found_file);
        if (!ifs) {
            throw PyError("ImportError", "cannot read module file: " + found_file);
        }
        std::ostringstream buffer;
        buffer << ifs.rdbuf();
        source = buffer.str();
    }

    // Create ModuleObj and register BEFORE executing (supports circular imports)
    ModuleObj mod;
    mod.name = full_name;
    mod.file_path = found_file;
    mod.attrs["__name__"] = heap_.make_string(full_name);
    mod.attrs["__file__"] = heap_.make_string(found_file);
    std::string pkg_name = is_pkg ? full_name : (parts.size() > 1 ? full_name.substr(0, full_name.rfind('.')) : "");
    mod.attrs["__package__"] = heap_.make_string(pkg_name);
    if (is_pkg) {
        std::string pkg_dir = embedded ? std::string("<frozen>") : fs::path(found_file).parent_path().string();
        mod.attrs["__path__"] = heap_.alloc<ListObj>(ListObj{{heap_.make_string(pkg_dir)}});
    }

    Value mod_val = heap_.alloc<ModuleObj>(std::move(mod));
    modules_[full_name] = mod_val;
    sync_sys_modules(full_name, mod_val);

    try {
        Lexer lex(std::move(source));
        auto tokens = lex.tokenize();
        Parser parser(std::move(tokens));
        auto stmts = parser.parse_module();
        Compiler compiler(heap_);
        auto chunk = compiler.compile_module(stmts, found_file);
        bind_module_ref_recursive(heap_, chunk, mod_val.as_obj());
        execute(chunk, mod_val.as_obj());
    } catch (...) {
        modules_.erase(full_name);
        sync_sys_modules(full_name, Value::none(), true);
        throw;
    }

    if (!parent_mod_val.is_none() && heap_.is<ModuleObj>(parent_mod_val)) {
        heap_.get<ModuleObj>(parent_mod_val).attrs[parts.back()] = mod_val;
    }

    if (full_name == "datetime" && heap_.is<ModuleObj>(mod_val)) {
        Value cap = cpyext_make_datetime_capi_capsule(*this);
        heap_.get<ModuleObj>(mod_val).attrs["datetime_CAPI"] = cap;
    }

    // For `import a.b` without `as`, Python returns top-level `a` if caller expects it;
    // here we return the requested module `full_name` (and top-level `a` is already in modules_).
    return mod_val;
}

} // namespace pysafe
