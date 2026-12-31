#include "elf_emitter.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <unordered_set>

namespace fs = std::filesystem;

namespace pysafe {

namespace {

// Conservative AOT C++23 transpiler for pure int64_t numeric functions
// (e.g., `def fib(n):`, `def run_loop(n):`) -> compiles directly to native x86_64 machine code!
struct AotIntEmitter {
    const std::string& fn_name;
    std::unordered_set<std::string> locals;
    bool valid = true;

    bool check_expr(const Expr& e) {
        if (std::holds_alternative<IntLitExpr>(e.node)) return true;
        if (auto* v = std::get_if<VarExpr>(&e.node)) return locals.count(v->name) > 0;
        if (auto* u = std::get_if<UnaryExpr>(&e.node)) {
            return (u->op == UnaryOp::NEG || u->op == UnaryOp::POS) && check_expr(*u->operand);
        }
        if (auto* b = std::get_if<BinaryExpr>(&e.node)) {
            if (b->op != BinaryOp::ADD && b->op != BinaryOp::SUB && b->op != BinaryOp::MUL &&
                b->op != BinaryOp::FLOORDIV && b->op != BinaryOp::MOD) return false;
            return check_expr(*b->left) && check_expr(*b->right);
        }
        if (auto* c = std::get_if<CompareExpr>(&e.node)) {
            if (c->ops.size() != 1) return false;
            CompareOp op = c->ops[0];
            if (op != CompareOp::EQ && op != CompareOp::NE && op != CompareOp::LT &&
                op != CompareOp::LE && op != CompareOp::GT && op != CompareOp::GE) return false;
            return check_expr(*c->left) && check_expr(*c->comparators[0]);
        }
        if (auto* call = std::get_if<CallExpr>(&e.node)) {
            // Allow self-recursion
            if (auto* cv = std::get_if<VarExpr>(&call->callee->node)) {
                if (cv->name == fn_name && call->kwargs.empty()) {
                    for (const auto& a : call->args) {
                        if (a.is_star || !check_expr(*a.value)) return false;
                    }
                    return true;
                }
            }
            return false;
        }
        return false;
    }

    std::string emit_expr(const Expr& e) {
        if (auto* i = std::get_if<IntLitExpr>(&e.node)) return "int64_t(" + std::to_string(i->value) + "LL)";
        if (auto* v = std::get_if<VarExpr>(&e.node)) return "pyv_" + v->name;
        if (auto* u = std::get_if<UnaryExpr>(&e.node)) {
            return std::string(u->op == UnaryOp::NEG ? "(-" : "(+") + emit_expr(*u->operand) + ")";
        }
        if (auto* b = std::get_if<BinaryExpr>(&e.node)) {
            std::string l = emit_expr(*b->left), r = emit_expr(*b->right);
            switch (b->op) {
                case BinaryOp::ADD: return "(" + l + " + " + r + ")";
                case BinaryOp::SUB: return "(" + l + " - " + r + ")";
                case BinaryOp::MUL: return "(" + l + " * " + r + ")";
                case BinaryOp::FLOORDIV: return "pysafe::py_floordiv(" + l + ", " + r + ")";
                case BinaryOp::MOD: return "pysafe::py_mod(" + l + ", " + r + ")";
                default: return "0";
            }
        }
        if (auto* c = std::get_if<CompareExpr>(&e.node)) {
            std::string l = emit_expr(*c->left), r = emit_expr(*c->comparators[0]);
            const char* op = "==";
            switch (c->ops[0]) {
                case CompareOp::EQ: op = "=="; break;
                case CompareOp::NE: op = "!="; break;
                case CompareOp::LT: op = "<"; break;
                case CompareOp::LE: op = "<="; break;
                case CompareOp::GT: op = ">"; break;
                case CompareOp::GE: op = ">="; break;
                default: break;
            }
            return "(" + l + " " + op + " " + r + ")";
        }
        if (auto* call = std::get_if<CallExpr>(&e.node)) {
            std::string out = "aot_" + fn_name + "(";
            for (size_t i = 0; i < call->args.size(); ++i) {
                if (i > 0) out += ", ";
                out += emit_expr(*call->args[i].value);
            }
            return out + ")";
        }
        return "0";
    }

    bool check_stmts(const std::vector<StmtPtr>& stmts) {
        for (const auto& s : stmts) {
            if (auto* as = std::get_if<AssignStmt>(&s->node)) {
                if (as->targets.size() != 1) return false;
                auto* v = std::get_if<VarExpr>(&as->targets[0]->node);
                if (!v || !check_expr(*as->value)) return false;
                locals.insert(v->name);
            } else if (auto* aas = std::get_if<AugAssignStmt>(&s->node)) {
                auto* v = std::get_if<VarExpr>(&aas->target->node);
                if (!v || !locals.count(v->name) || !check_expr(*aas->value)) return false;
                if (aas->op != BinaryOp::ADD && aas->op != BinaryOp::SUB && aas->op != BinaryOp::MUL) return false;
            } else if (auto* rs = std::get_if<ReturnStmt>(&s->node)) {
                if (!rs->value || !check_expr(*rs->value)) return false;
            } else if (auto* ifs = std::get_if<IfStmt>(&s->node)) {
                for (const auto& br : ifs->branches) {
                    if (!check_expr(*br.cond) || !check_stmts(br.body)) return false;
                }
                if (!check_stmts(ifs->else_body)) return false;
            } else if (auto* ws = std::get_if<WhileStmt>(&s->node)) {
                if (!ws->else_body.empty() || !check_expr(*ws->cond) || !check_stmts(ws->body)) return false;
            } else if (auto* fs = std::get_if<ForStmt>(&s->node)) {
                if (!fs->else_body.empty()) return false;
                auto* tv = std::get_if<VarExpr>(&fs->target->node);
                auto* call = std::get_if<CallExpr>(&fs->iter->node);
                if (!tv || !call || !call->kwargs.empty()) return false;
                auto* cv = std::get_if<VarExpr>(&call->callee->node);
                if (!cv || cv->name != "range" || (call->args.size() != 1 && call->args.size() != 2)) return false;
                for (const auto& a : call->args) if (a.is_star || !check_expr(*a.value)) return false;
                locals.insert(tv->name);
                if (!check_stmts(fs->body)) return false;
            } else if (std::holds_alternative<PassStmt>(s->node) ||
                       std::holds_alternative<BreakStmt>(s->node) ||
                       std::holds_alternative<ContinueStmt>(s->node)) {
                continue;
            } else {
                return false;
            }
        }
        return true;
    }

    void emit_stmts(const std::vector<StmtPtr>& stmts, std::ostream& out, int indent) {
        std::string pad(static_cast<size_t>(indent) * 2, ' ');
        for (const auto& s : stmts) {
            if (auto* as = std::get_if<AssignStmt>(&s->node)) {
                const auto& v = std::get<VarExpr>(as->targets[0]->node);
                out << pad << "pyv_" << v.name << " = " << emit_expr(*as->value) << ";\n";
            } else if (auto* aas = std::get_if<AugAssignStmt>(&s->node)) {
                const auto& v = std::get<VarExpr>(aas->target->node);
                const char* op = aas->op == BinaryOp::ADD ? "+=" : (aas->op == BinaryOp::SUB ? "-=" : "*=");
                out << pad << "pyv_" << v.name << " " << op << " " << emit_expr(*aas->value) << ";\n";
            } else if (auto* rs = std::get_if<ReturnStmt>(&s->node)) {
                out << pad << "return " << emit_expr(*rs->value) << ";\n";
            } else if (auto* ifs = std::get_if<IfStmt>(&s->node)) {
                for (size_t i = 0; i < ifs->branches.size(); ++i) {
                    out << pad << (i == 0 ? "if (" : "} else if (") << emit_expr(*ifs->branches[i].cond) << ") {\n";
                    emit_stmts(ifs->branches[i].body, out, indent + 1);
                }
                if (!ifs->else_body.empty()) {
                    out << pad << "} else {\n";
                    emit_stmts(ifs->else_body, out, indent + 1);
                }
                out << pad << "}\n";
            } else if (auto* ws = std::get_if<WhileStmt>(&s->node)) {
                out << pad << "while (" << emit_expr(*ws->cond) << ") {\n";
                emit_stmts(ws->body, out, indent + 1);
                out << pad << "}\n";
            } else if (auto* fs = std::get_if<ForStmt>(&s->node)) {
                const auto& tv = std::get<VarExpr>(fs->target->node);
                const auto& call = std::get<CallExpr>(fs->iter->node);
                std::string start_e = (call.args.size() == 1) ? "int64_t(0)" : emit_expr(*call.args[0].value);
                std::string stop_e  = (call.args.size() == 1) ? emit_expr(*call.args[0].value) : emit_expr(*call.args[1].value);
                out << pad << "for (pyv_" << tv.name << " = " << start_e << "; pyv_" << tv.name
                    << " < " << stop_e << "; ++pyv_" << tv.name << ") {\n";
                emit_stmts(fs->body, out, indent + 1);
                out << pad << "}\n";
            } else if (std::holds_alternative<BreakStmt>(s->node)) {
                out << pad << "break;\n";
            } else if (std::holds_alternative<ContinueStmt>(s->node)) {
                out << pad << "continue;\n";
            }
        }
    }
};

} // namespace

void emit_elf_executable(const std::string& source_path,
                         const std::vector<StmtPtr>& ast,
                         const Chunk& chunk,
                         const Heap& heap,
                         const std::string& output_elf_path) {
    // 1. Serialize compiled bytecode to bytes
    std::ostringstream bc_stream(std::ios::binary);
    chunk.serialize(bc_stream, heap);
    std::string bc_bytes = bc_stream.str();

    // 2. Scan for AOT-transpilable pure numeric functions
    std::ostringstream aot_defs;
    std::vector<std::pair<std::string, size_t>> aot_funcs;
    for (const auto& st : ast) {
        if (auto* fd = std::get_if<FuncDefStmt>(&st->node)) {
            if (!fd->decorators.empty() || fd->is_async) continue;
            bool ok_params = true;
            for (const auto& p : fd->params) {
                if (p.is_varargs || p.is_varkwargs || p.default_val) { ok_params = false; break; }
            }
            if (!ok_params) continue;

            AotIntEmitter emitter{fd->name, {}, true};
            std::unordered_set<std::string> param_set;
            for (const auto& p : fd->params) {
                emitter.locals.insert(p.name);
                param_set.insert(p.name);
            }
            if (emitter.check_stmts(fd->body)) {
                aot_defs << "static int64_t aot_" << fd->name << "(";
                for (size_t i = 0; i < fd->params.size(); ++i) {
                    if (i > 0) aot_defs << ", ";
                    aot_defs << "int64_t pyv_" << fd->params[i].name;
                }
                aot_defs << ") {\n";
                for (const auto& loc : emitter.locals) {
                    if (!param_set.count(loc)) aot_defs << "  int64_t pyv_" << loc << " = 0;\n";
                }
                emitter.emit_stmts(fd->body, aot_defs, 1);
                aot_defs << "  return 0;\n}\n\n";
                aot_funcs.emplace_back(fd->name, fd->params.size());
            }
        }
    }

    // 3. Generate standalone C++23 entry source
    fs::path tmp_cpp = fs::temp_directory_path() / ("pysafe_aot_" + std::to_string(std::hash<std::string>{}(output_elf_path)) + ".cpp");
    {
        std::ofstream out(tmp_cpp);
        if (!out) throw PyError("OSError", "cannot write temporary AOT C++ file: " + tmp_cpp.string());

        out << "#include \"bytecode.hpp\"\n"
            << "#include \"vm.hpp\"\n"
            << "#include <cstdint>\n"
            << "#include <iostream>\n"
            << "#include <sstream>\n"
            << "#include <string>\n\n";

        out << aot_defs.str();

        out << "static const unsigned char kBytecode[] = {\n";
        for (size_t i = 0; i < bc_bytes.size(); ++i) {
            if (i % 16 == 0) out << "  ";
            out << static_cast<unsigned int>(static_cast<unsigned char>(bc_bytes[i]));
            if (i + 1 < bc_bytes.size()) out << ",";
            if (i % 16 == 15 || i + 1 == bc_bytes.size()) out << "\n";
        }
        out << "};\n\n";

        out << "int main(int argc, char** argv) {\n"
            << "  try {\n"
            << "    pysafe::VM vm;\n";

        // Add script directory to search path
        std::string script_dir = fs::path(source_path).parent_path().string();
        if (!script_dir.empty()) {
            out << "    vm.add_search_path(\"" << script_dir << "\");\n";
        }

        // Populate sys.argv
        out << "    auto& sys_mod = vm.heap().get<pysafe::ModuleObj>(vm.modules()[\"sys\"]);\n"
            << "    auto& argv_list = vm.heap().get<pysafe::ListObj>(sys_mod.attrs[\"argv\"]).items;\n"
            << "    for (int i = 0; i < argc; ++i) argv_list.push_back(vm.heap().make_string(argv[i]));\n";

        // Deserialize bytecode and run module
        out << "    std::string raw(reinterpret_cast<const char*>(kBytecode), sizeof(kBytecode));\n"
            << "    std::istringstream iss(raw, std::ios::binary);\n"
            << "    auto chunk = pysafe::Chunk::deserialize(iss, vm.heap());\n";

        // Register AOT native overrides for hot functions when called with int args!
        if (!aot_funcs.empty()) {
            out << "    // Patch pure-int functions with native x86_64 AOT implementations\n";
            for (const auto& [fname, arity] : aot_funcs) {
                out << "    for (auto& c : chunk->constants) {\n"
                    << "      if (vm.heap().is<pysafe::FunctionObj>(c) && vm.heap().get<pysafe::FunctionObj>(c).name == \"" << fname << "\") {\n"
                    << "        pysafe::Value fallback = c;\n"
                    << "        c = vm.heap().alloc<pysafe::BuiltinObj>(pysafe::BuiltinObj{\"" << fname << "\", [fallback](pysafe::VM& vm2, const std::vector<pysafe::Value>& a) -> pysafe::Value {\n"
                    << "          if (a.size() == " << arity;
                for (size_t i = 0; i < arity; ++i) out << " && a[" << i << "].is_int()";
                out << ") {\n"
                    << "            return pysafe::Value::from_int(aot_" << fname << "(";
                for (size_t i = 0; i < arity; ++i) {
                    if (i > 0) out << ", ";
                    out << "a[" << i << "].as_int()";
                }
                out << "));\n"
                    << "          }\n"
                    << "          return vm2.call_value_sync(fallback, a);\n"
                    << "        }, nullptr});\n"
                    << "      }\n"
                    << "    }\n";
            }
        }

        out << "    vm.execute(chunk);\n"
            << "    return 0;\n"
            << "  } catch (const pysafe::PyError& err) {\n"
            << "    std::cerr << err.type_name << \": \" << err.what() << \"\\n\";\n"
            << "    return 1;\n"
            << "  } catch (const std::exception& ex) {\n"
            << "    std::cerr << \"Error: \" << ex.what() << \"\\n\";\n"
            << "    return 1;\n"
            << "  }\n"
            << "}\n";
    }

    // 4. Compile & link into native Linux ELF binary using g++ + libpysafe_core.a
    std::string lib_path = std::string(PYSAFE_BUILD_DIR) + "/libpysafe_core.a";
    std::string inc_dir  = std::string(PYSAFE_SOURCE_DIR) + "/src";
    std::error_code ec_chk;
    if (!fs::exists(lib_path, ec_chk) || !fs::exists(inc_dir, ec_chk)) {
        if (fs::exists("/usr/lib/pysafe/libpysafe_core.a", ec_chk) && fs::exists("/usr/include/pysafe", ec_chk)) {
            lib_path = "/usr/lib/pysafe/libpysafe_core.a";
            inc_dir  = "/usr/include/pysafe";
        }
    }
    std::string cmd = "/usr/bin/g++ -std=c++23 -O3 -march=native -rdynamic -I\"" + inc_dir + "\" \"" +
                      tmp_cpp.string() + "\" \"" + lib_path + "\" -lz -lcurl -lffi -ldl -o \"" + output_elf_path + "\"";

    int rc = std::system(cmd.c_str());
    std::error_code ec;
    fs::remove(tmp_cpp, ec);
    if (rc != 0) {
        throw PyError("RuntimeError", "ELF compilation failed (g++ exited with code " + std::to_string(rc) + ")");
    }
}

} // namespace pysafe
