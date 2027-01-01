#pragma once

#include "ast.hpp"
#include "bytecode.hpp"
#include "value.hpp"

#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace pysafe {

class Compiler {
public:
    explicit Compiler(Heap& heap);
    std::shared_ptr<Chunk> compile_module(const std::vector<StmtPtr>& stmts, const std::string& name = "<module>");

private:
    struct LoopContext {
        size_t continue_target = 0;
        bool is_range_loop = false;
        std::vector<size_t> break_patches;
        std::vector<size_t> continue_patches;
    };

    struct CaptureInfo {
        bool from_parent_local = true; // true = parent's local slot (holding CellObj), false = parent's cell index
        uint16_t index = 0;
    };

    struct Scope {
        std::shared_ptr<Chunk> chunk;
        bool is_function = false;
        bool is_class_body = false; // class body compiled as a zero-arg function returning its namespace dict
        std::unordered_map<std::string, uint16_t> locals;
        std::unordered_set<std::string> globals;
        std::unordered_set<std::string> nonlocals;
        std::unordered_set<std::string> bound_in_class; // names already bound in a class body
        std::unordered_set<std::string> cell_locals; // locals in THIS scope captured by an inner function
        std::unordered_map<std::string, uint16_t> free_vars; // name -> index in this function's cells[]
        std::vector<CaptureInfo> captures;
        std::vector<LoopContext> loops;
        uint16_t next_hidden_local = 0;
    };

    Heap& heap_;
    std::vector<Scope> scopes_;

    Scope& cur() { return scopes_.back(); }
    Chunk& chunk() { return *scopes_.back().chunk; }

    void prescan_locals(const std::vector<StmtPtr>& stmts, Scope& scope);
    void collect_target_names(const Expr& target, Scope& scope);
    void collect_pattern_names(const MatchPattern& pat, Scope& scope);
    bool contains_yield(const std::vector<StmtPtr>& stmts) const;
    bool expr_contains_yield(const Expr& e) const;

    uint16_t alloc_hidden_local();
    int resolve_local(const std::string& name) const;
    int resolve_free(size_t scope_idx, const std::string& name);

    bool try_eval_const(const Expr& e, Value& out);

    void compile_stmts(const std::vector<StmtPtr>& stmts);
    void compile_stmt(const Stmt& stmt);
    void compile_expr(const Expr& expr);
    void compile_assign_target(const Expr& target, uint32_t line);
    void compile_load_var(const std::string& name, uint32_t line);
    void compile_store_var(const std::string& name, uint32_t line);
    void emit_value_const(Value v, uint32_t line);

    void compile_function_and_push(const std::string& name, const std::vector<ParamDef>& params,
                                   const std::vector<StmtPtr>& body, bool is_async, uint32_t line,
                                   const std::vector<std::string>* class_ns_names = nullptr);
    void compile_comp_clauses(const std::vector<CompClause>& clauses, size_t idx,
                              uint16_t container_depth, const std::function<void(uint16_t)>& emit_body,
                              uint32_t line);
    void compile_match_pattern(const MatchPattern& pat, uint16_t subj_slot,
                               std::vector<size_t>& fail_jumps, uint32_t line);

    void emit_binary_op(BinaryOp op, uint32_t line);
    void emit_compare_op(CompareOp op, uint32_t line);
};

} // namespace pysafe
