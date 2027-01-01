#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace pysafe {

struct Expr;
struct Stmt;

using ExprPtr = std::unique_ptr<Expr>;
using StmtPtr = std::unique_ptr<Stmt>;

enum class UnaryOp { NEG, POS, NOT, BIT_NOT };

enum class BinaryOp {
    ADD, SUB, MUL, DIV, FLOORDIV, MOD, POW, MATMUL,
    BIT_AND, BIT_OR, BIT_XOR, LSHIFT, RSHIFT
};

enum class CompareOp {
    EQ, NE, LT, LE, GT, GE, IN, NOT_IN, IS, IS_NOT
};

struct IntLitExpr { int64_t value; };
struct FloatLitExpr { double value; };
struct ImagLitExpr { double imag; };
struct BoolLitExpr { bool value; };
struct NoneLitExpr {};
struct EllipsisExpr {};
struct StringLitExpr { std::string value; };
struct BytesLitExpr { std::string value; };

struct FStringPart {
    bool is_expr = false;
    std::string literal;
    ExprPtr expr;
    std::string format_spec;
    char conversion = '\0'; // 'r', 's', 'a', or '\0'
};
struct FStringExpr { std::vector<FStringPart> parts; };

struct VarExpr { std::string name; };
struct StarredExpr { ExprPtr value; };

struct WalrusExpr {
    std::string name;
    ExprPtr value;
};

struct UnaryExpr {
    UnaryOp op;
    ExprPtr operand;
};

struct BinaryExpr {
    BinaryOp op;
    ExprPtr left;
    ExprPtr right;
};

struct LogicalExpr {
    bool is_and = true;
    ExprPtr left;
    ExprPtr right;
};

struct CompareExpr {
    ExprPtr left;
    std::vector<CompareOp> ops;
    std::vector<ExprPtr> comparators;
};

struct TernaryExpr {
    ExprPtr cond;
    ExprPtr then_expr;
    ExprPtr else_expr;
};

struct ListExpr { std::vector<ExprPtr> elements; };
struct TupleExpr { std::vector<ExprPtr> elements; };
struct SetExpr { std::vector<ExprPtr> elements; };
struct DictExpr { std::vector<std::pair<ExprPtr, ExprPtr>> entries; }; // key==nullptr means **unpack

struct CompClause {
    ExprPtr target;
    ExprPtr iter;
    std::vector<ExprPtr> ifs;
};

struct ListCompExpr {
    ExprPtr element;
    std::vector<CompClause> clauses;
};

struct SetCompExpr {
    ExprPtr element;
    std::vector<CompClause> clauses;
};

struct DictCompExpr {
    ExprPtr key;
    ExprPtr value;
    std::vector<CompClause> clauses;
};

struct GenExpr {
    ExprPtr element;
    std::vector<CompClause> clauses;
};

struct CallArg {
    ExprPtr value;
    bool is_star = false;
};

struct CallKwarg {
    std::string name;
    ExprPtr value;
    bool is_dstar = false;
};

struct CallExpr {
    ExprPtr callee;
    std::vector<CallArg> args;
    std::vector<CallKwarg> kwargs;
};

struct IndexExpr {
    ExprPtr object;
    ExprPtr index;
};

struct SliceExpr {
    ExprPtr object;
    ExprPtr start;
    ExprPtr stop;
    ExprPtr step;
};

struct AttrExpr {
    ExprPtr object;
    std::string attr;
};

struct ParamDef {
    std::string name;
    ExprPtr default_val;
    bool is_varargs = false;
    bool is_varkwargs = false;
};

struct LambdaExpr {
    std::vector<ParamDef> params;
    ExprPtr body;
};

struct YieldExpr {
    ExprPtr value; // nullable
    bool is_from = false;
};

struct AwaitExpr {
    ExprPtr value;
};

using ExprNode = std::variant<
    IntLitExpr,
    FloatLitExpr,
    ImagLitExpr,
    BoolLitExpr,
    NoneLitExpr,
    EllipsisExpr,
    StringLitExpr,
    BytesLitExpr,
    FStringExpr,
    VarExpr,
    StarredExpr,
    WalrusExpr,
    UnaryExpr,
    BinaryExpr,
    LogicalExpr,
    CompareExpr,
    TernaryExpr,
    ListExpr,
    TupleExpr,
    SetExpr,
    DictExpr,
    ListCompExpr,
    SetCompExpr,
    DictCompExpr,
    GenExpr,
    CallExpr,
    IndexExpr,
    SliceExpr,
    AttrExpr,
    LambdaExpr,
    YieldExpr,
    AwaitExpr
>;

struct Expr {
    ExprNode node;
    uint32_t line = 1;

    template <typename T>
    Expr(T&& n, uint32_t ln) : node(std::forward<T>(n)), line(ln) {}
};

// ---------------- Statements ----------------

struct ExprStmt { ExprPtr expr; };

struct AssignStmt {
    std::vector<ExprPtr> targets;
    ExprPtr value;
};

struct AnnAssignStmt {
    std::string name;
    std::string annotation;
    ExprPtr value; // may be null
};

struct AugAssignStmt {
    ExprPtr target;
    BinaryOp op;
    ExprPtr value;
};

struct IfBranch {
    ExprPtr cond;
    std::vector<StmtPtr> body;
};

struct IfStmt {
    std::vector<IfBranch> branches;
    std::vector<StmtPtr> else_body;
};

struct WhileStmt {
    ExprPtr cond;
    std::vector<StmtPtr> body;
    std::vector<StmtPtr> else_body;
};

struct ForStmt {
    ExprPtr target;
    ExprPtr iter;
    std::vector<StmtPtr> body;
    std::vector<StmtPtr> else_body;
    bool is_async = false;
};

struct FuncDefStmt {
    std::string name;
    std::vector<ParamDef> params;
    std::vector<StmtPtr> body;
    std::vector<ExprPtr> decorators;
    bool is_async = false;
};

struct ClassDefStmt {
    std::string name;
    std::vector<ExprPtr> bases;
    std::vector<StmtPtr> body;
    std::vector<ExprPtr> decorators;
};

struct ReturnStmt { ExprPtr value; };
struct BreakStmt {};
struct ContinueStmt {};
struct PassStmt {};

struct ExceptClause {
    std::vector<std::string> exc_types; // empty = bare except, multiple for `except (A, B):`
    std::string var_name;
    std::vector<StmtPtr> body;
};

struct TryStmt {
    std::vector<StmtPtr> try_body;
    std::vector<ExceptClause> excepts;
    std::vector<StmtPtr> else_body;
    std::vector<StmtPtr> finally_body;
};

struct RaiseStmt {
    ExprPtr exc;
    ExprPtr cause; // `raise X from Y`
};

struct AssertStmt {
    ExprPtr cond;
    ExprPtr msg;
};

struct DelStmt {
    std::vector<ExprPtr> targets;
};

struct GlobalStmt { std::vector<std::string> names; };
struct NonlocalStmt { std::vector<std::string> names; };

struct WithItem {
    ExprPtr context_expr;
    ExprPtr var_target; // nullable
};

struct WithStmt {
    std::vector<WithItem> items;
    std::vector<StmtPtr> body;
    bool is_async = false;
};

// Pattern matching (`match` / `case`) — Full PEP 634
struct MatchPattern {
    enum class Kind { WILDCARD, LITERAL, VALUE, CAPTURE, STAR, OR, SEQUENCE, MAPPING, CLASS } kind = Kind::WILDCARD;
    ExprPtr literal;
    std::string capture_name;
    std::string as_name; // `pattern as name`
    std::vector<MatchPattern> sub_patterns;
    std::vector<std::pair<ExprPtr, std::unique_ptr<MatchPattern>>> mapping_items;
    std::string mapping_rest; // `**rest` in mapping pattern
    std::string class_name;
    std::vector<std::pair<std::string, std::unique_ptr<MatchPattern>>> class_kwargs; // `Point(x=px, y=py)`
};

struct MatchCase {
    MatchPattern pattern;
    ExprPtr guard; // nullable
    std::vector<StmtPtr> body;
};

struct MatchStmt {
    ExprPtr subject;
    std::vector<MatchCase> cases;
};

struct ImportAlias {
    std::string module_name;
    std::string alias;
};

struct ImportStmt {
    std::vector<ImportAlias> items;
};

struct FromImportStmt {
    int relative_level = 0; // 0 = absolute, 1 = `.`, 2 = `..`
    std::string module_name;
    bool is_star = false;
    std::vector<std::pair<std::string, std::string>> names; // (orig, alias)
};

using StmtNode = std::variant<
    ExprStmt,
    AssignStmt,
    AnnAssignStmt,
    AugAssignStmt,
    IfStmt,
    WhileStmt,
    ForStmt,
    FuncDefStmt,
    ClassDefStmt,
    ReturnStmt,
    BreakStmt,
    ContinueStmt,
    PassStmt,
    TryStmt,
    RaiseStmt,
    AssertStmt,
    DelStmt,
    GlobalStmt,
    NonlocalStmt,
    WithStmt,
    MatchStmt,
    ImportStmt,
    FromImportStmt
>;

struct Stmt {
    StmtNode node;
    uint32_t line = 1;

    template <typename T>
    Stmt(T&& n, uint32_t ln) : node(std::forward<T>(n)), line(ln) {}
};

template <typename T, typename... Args>
ExprPtr make_expr(uint32_t line, Args&&... args) {
    return std::make_unique<Expr>(T{std::forward<Args>(args)...}, line);
}

template <typename T, typename... Args>
StmtPtr make_stmt(uint32_t line, Args&&... args) {
    return std::make_unique<Stmt>(T{std::forward<Args>(args)...}, line);
}

} // namespace pysafe
