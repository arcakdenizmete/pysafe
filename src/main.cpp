#include "bytecode.hpp"
#include "compiler.hpp"
#include "elf_emitter.hpp"
#include "lexer.hpp"
#include "parser.hpp"
#include "pkg_manager.hpp"
#include "vm.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

namespace fs = std::filesystem;
using namespace pysafe;

namespace {

std::string read_file(const std::string& path) {
    std::ifstream ifs(path);
    if (!ifs) throw std::runtime_error("cannot open file: " + path);
    std::ostringstream oss;
    oss << ifs.rdbuf();
    return oss.str();
}

void print_disassembly(const Chunk& chunk, const Heap& heap) {
    std::cout << chunk.disassemble(heap) << "\n";
    for (Value c : chunk.constants) {
        if (heap.is<FunctionObj>(c)) {
            const auto& fn = heap.get<FunctionObj>(c);
            if (fn.chunk) print_disassembly(*fn.chunk, heap);
        }
    }
}

bool ends_with(const std::string& s, const std::string& suf) {
    return s.size() >= suf.size() && s.compare(s.size() - suf.size(), suf.size(), suf) == 0;
}

int run_source(VM& vm, const std::string& source, const std::string& filename,
               bool dump_dis, bool show_stats,
               const std::string& compile_bc_out,
               const std::string& emit_elf_out) {
    try {
        auto t0 = std::chrono::steady_clock::now();
        Lexer lexer(source);
        auto tokens = lexer.tokenize();
        Parser parser(std::move(tokens));
        auto stmts = parser.parse_module();
        Compiler compiler(vm.heap());
        auto chunk = compiler.compile_module(stmts, filename);

        if (dump_dis) {
            print_disassembly(*chunk, vm.heap());
            return 0;
        }

        if (!compile_bc_out.empty()) {
            std::ofstream ofs(compile_bc_out, std::ios::binary);
            if (!ofs) throw std::runtime_error("cannot write bytecode file: " + compile_bc_out);
            chunk->serialize(ofs, vm.heap());
            std::cout << "[PySafeVM] Compiled bytecode -> " << compile_bc_out << "\n";
            return 0;
        }

        if (!emit_elf_out.empty()) {
            emit_elf_executable(filename, stmts, *chunk, vm.heap(), emit_elf_out);
            auto t1 = std::chrono::steady_clock::now();
            double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
            std::cout << "[PySafeVM] Built standalone native ELF -> " << emit_elf_out
                      << " (" << ms << " ms)\n";
            return 0;
        }

        vm.execute(chunk);
        auto t1 = std::chrono::steady_clock::now();

        if (show_stats) {
            double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
            std::cerr << "[PySafeVM] elapsed=" << ms << " ms, live_objs="
                      << vm.heap().live_objects() << ", gc_runs=" << vm.heap().gc_runs() << "\n";
        }
        return 0;
    } catch (const PyError& err) {
        std::cerr << "Traceback (PySafeVM):\n";
        if (err.line > 0) std::cerr << "  File \"" << filename << "\", line " << err.line << "\n";
        std::cerr << err.type_name << ": " << err.what() << "\n";
        return 1;
    } catch (const std::exception& ex) {
        std::cerr << "Error: " << ex.what() << "\n";
        return 1;
    }
}

int run_bytecode_file(VM& vm, const std::string& path, bool dump_dis, bool show_stats) {
    try {
        auto t0 = std::chrono::steady_clock::now();
        std::ifstream ifs(path, std::ios::binary);
        if (!ifs) throw std::runtime_error("cannot open bytecode file: " + path);
        auto chunk = Chunk::deserialize(ifs, vm.heap());
        if (dump_dis) { print_disassembly(*chunk, vm.heap()); return 0; }
        vm.execute(chunk);
        auto t1 = std::chrono::steady_clock::now();
        if (show_stats) {
            double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
            std::cerr << "[PySafeVM] (psbc) elapsed=" << ms << " ms, live_objs="
                      << vm.heap().live_objects() << ", gc_runs=" << vm.heap().gc_runs() << "\n";
        }
        return 0;
    } catch (const PyError& err) {
        std::cerr << err.type_name << ": " << err.what() << "\n";
        return 1;
    } catch (const std::exception& ex) {
        std::cerr << "Error: " << ex.what() << "\n";
        return 1;
    }
}

void run_repl(VM& vm) {
    std::cout << "PySafeVM 0.2.0 (C++23 Memory-Safe Python Compiler + VM)\n"
              << "Modes: Interpreter | Bytecode (.psbc) | Native ELF (--emit-elf)\n"
              << "Type 'exit()' or Ctrl-D to quit.\n";

    std::string buffer;
    bool in_block = false;

    while (true) {
        std::cout << (in_block ? "... " : ">>> ") << std::flush;
        std::string line;
        if (!std::getline(std::cin, line)) { std::cout << "\n"; break; }
        if (!in_block && (line == "exit()" || line == "quit()")) break;

        if (in_block) {
            if (line.empty()) {
                run_source(vm, buffer + "\n", "<stdin>", false, false, "", "");
                buffer.clear();
                in_block = false;
            } else {
                buffer += line + "\n";
            }
            continue;
        }
        if (line.empty()) continue;

        size_t last = line.find_last_not_of(" \t\r");
        if (last != std::string::npos && line[last] == ':') {
            buffer = line + "\n";
            in_block = true;
            continue;
        }

        try {
            Lexer lex(line + "\n");
            auto toks = lex.tokenize();
            Parser parser(std::move(toks));
            auto stmts = parser.parse_module();
            if (stmts.size() == 1 && std::holds_alternative<ExprStmt>(stmts[0]->node)) {
                auto& es = std::get<ExprStmt>(stmts[0]->node);
                std::vector<ExprPtr> tgts;
                tgts.push_back(make_expr<VarExpr>(stmts[0]->line, "__repl_res__"));
                auto assign = make_stmt<AssignStmt>(stmts[0]->line, std::move(tgts), std::move(es.expr));
                std::vector<StmtPtr> wrapped;
                wrapped.push_back(std::move(assign));
                Compiler compiler(vm.heap());
                auto chunk = compiler.compile_module(wrapped, "<stdin>");
                vm.execute(chunk);
                if (vm.has_global("__repl_res__")) {
                    Value res = vm.get_global("__repl_res__");
                    if (!res.is_none()) std::cout << vm.to_string_dunder(res, true) << "\n";
                }
            } else {
                Compiler compiler(vm.heap());
                auto chunk = compiler.compile_module(stmts, "<stdin>");
                vm.execute(chunk);
            }
        } catch (const PyError& err) {
            std::cerr << err.type_name << ": " << err.what() << "\n";
        }
    }
}

void print_usage() {
    std::cout << "Usage: pysafe [options] [script.py | script.psbc]\n"
              << "Modes:\n"
              << "  <script.py>                 Interpret & run Python script\n"
              << "  <script.psbc>               Run precompiled PySafe bytecode\n"
              << "  -m venv <dir>               Create an isolated PySafe virtual environment\n"
              << "  -m pip <cmd> [args...]      Run native C++23 pip client (install/uninstall/list/show/freeze/info)\n"
              << "  -m <module> [args...]       Run a Python module as a script\n"
              << "  --compile -o <out.psbc>     Compile Python script to .psbc bytecode\n"
              << "  --emit-elf -o <out.elf>     Compile Python script to standalone native Linux ELF\n"
              << "  -c <code>                   Execute inline Python code\n"
              << "  --dis                       Disassemble compiled bytecode\n"
              << "  --stats                     Print execution time and GC stats\n"
              << "  -h, --help                  Show help\n";
}

} // namespace

int main(int argc, char** argv) {
    std::string exe_path = (argc > 0 && argv[0]) ? std::string(argv[0]) : "pysafe";

    // Handle `-m <mod> ...` or shorthand `pysafe venv ...` / `pysafe pip ...`
    if (argc >= 2) {
        std::string a1 = argv[1];
        if (a1 == "-m" && argc >= 3) {
            std::string mod = argv[2];
            std::vector<std::string> mod_args;
            for (int i = 3; i < argc; ++i) mod_args.emplace_back(argv[i]);
            if (mod == "venv") return run_venv_cli(mod_args, exe_path);
            if (mod == "pip") return run_pip_cli(mod_args, exe_path);
            VM vm;
            vm.set_executable_path(exe_path);
            try {
                vm.import_module(mod, 0, "");
                return 0;
            } catch (const PyError& err) {
                std::cerr << err.type_name << ": " << err.what() << "\n";
                return 1;
            }
        }
        if (a1 == "venv") {
            std::vector<std::string> mod_args;
            for (int i = 2; i < argc; ++i) mod_args.emplace_back(argv[i]);
            return run_venv_cli(mod_args, exe_path);
        }
        if (a1 == "pip") {
            std::vector<std::string> mod_args;
            for (int i = 2; i < argc; ++i) mod_args.emplace_back(argv[i]);
            return run_pip_cli(mod_args, exe_path);
        }
    }

    bool dump_dis = false;
    bool show_stats = false;
    bool mode_compile = false;
    bool mode_elf = false;
    std::string out_path;
    std::string inline_code;
    bool has_inline = false;
    std::string script_path;
    std::vector<std::string> script_args;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if ((mode_compile || mode_elf) && arg == "-o" && i + 1 < argc) {
            out_path = argv[++i];
            continue;
        }
        if (!script_path.empty()) {
            script_args.push_back(arg);
            continue;
        }
        if (arg == "-h" || arg == "--help") { print_usage(); return 0; }
        else if (arg == "--dis") dump_dis = true;
        else if (arg == "--stats") show_stats = true;
        else if (arg == "--compile") mode_compile = true;
        else if (arg == "--emit-elf" || arg == "--build-elf") mode_elf = true;
        else if (arg == "-o" && i + 1 < argc) out_path = argv[++i];
        else if (arg == "-c" && i + 1 < argc) { has_inline = true; inline_code = argv[++i]; }
        else if (!arg.empty() && arg[0] != '-') script_path = arg;
        else { std::cerr << "Unknown option: " << arg << "\n"; print_usage(); return 2; }
    }

    VM vm;
    vm.set_executable_path(exe_path);
    // Populate sys.argv
    {
        auto& sys_mod = vm.heap().get<ModuleObj>(vm.modules()["sys"]);
        auto& argv_list = vm.heap().get<ListObj>(sys_mod.attrs["argv"]).items;
        argv_list.push_back(vm.heap().make_string(script_path.empty() ? "" : script_path));
        for (const auto& a : script_args) argv_list.push_back(vm.heap().make_string(a));
    }

    if (has_inline) {
        std::string bc_out = mode_compile ? (out_path.empty() ? "a.psbc" : out_path) : "";
        std::string elf_out = mode_elf ? (out_path.empty() ? "a.elf" : out_path) : "";
        return run_source(vm, inline_code + "\n", "<string>", dump_dis, show_stats, bc_out, elf_out);
    }

    if (!script_path.empty()) {
        std::string parent_dir = fs::path(script_path).parent_path().string();
        if (!parent_dir.empty()) vm.add_search_path(parent_dir);

        if (ends_with(script_path, ".psbc")) {
            return run_bytecode_file(vm, script_path, dump_dis, show_stats);
        }

        try {
            std::string src = read_file(script_path);
            std::string bc_out = mode_compile ? (out_path.empty() ? (script_path + ".psbc") : out_path) : "";
            std::string elf_out = mode_elf ? (out_path.empty() ? "a.elf" : out_path) : "";
            return run_source(vm, src, script_path, dump_dis, show_stats, bc_out, elf_out);
        } catch (const std::exception& ex) {
            std::cerr << "Error: " << ex.what() << "\n";
            return 1;
        }
    }

    run_repl(vm);
    return 0;
}
