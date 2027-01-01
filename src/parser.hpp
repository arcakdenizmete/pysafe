#pragma once

#include "ast.hpp"
#include "lexer.hpp"

#include <vector>

namespace pysafe {

class Parser {
public:
    explicit Parser(std::vector<Token> tokens);
    std::vector<StmtPtr> parse_module();
    ExprPtr parse_single_expr();

private:
    std::vector<Token> tokens_;
    size_t pos_ = 0;

    const Token& peek(size_t offset = 0) const noexcept {
        size_t idx = pos_ + offset;
        return idx < tokens_.size() ? tokens_[idx] : tokens_.back();
    }
    const Token& advance() noexcept {
        const Token& t = peek();
        if (pos_ + 1 < tokens_.size()) ++pos_;
        return t;
    }
    bool check(TokenKind k) const noexcept { return peek().kind == k; }
    bool match(TokenKind k) noexcept {
        if (check(k)) { advance(); return true; }
        return false;
    }
    const Token& expect(TokenKind k, const char* msg);
    void skip_newlines();

    // Statements
    std::vector<StmtPtr> parse_block();
    StmtPtr parse_stmt();
    StmtPtr parse_decorated();
    StmtPtr parse_if();
    StmtPtr parse_while();
    StmtPtr parse_for(bool is_async = false);
    StmtPtr parse_def(std::vector<ExprPtr> decorators = {}, bool is_async = false);
    StmtPtr parse_class(std::vector<ExprPtr> decorators = {});
    StmtPtr parse_try();
    StmtPtr parse_with(bool is_async = false);
    StmtPtr parse_match();
    MatchPattern parse_pattern();
    MatchPattern parse_closed_pattern();
    StmtPtr parse_import();
    StmtPtr parse_from_import();
    StmtPtr parse_simple_stmt();
    std::vector<ParamDef> parse_params(TokenKind end_tok);
    std::string skip_type_annotation();

    // Expressions
    ExprPtr parse_expr();
    ExprPtr parse_named_expr();
    ExprPtr parse_expr_or_tuple(bool allow_star = false);
    ExprPtr parse_lambda();
    ExprPtr parse_ternary();
    ExprPtr parse_or();
    ExprPtr parse_and();
    ExprPtr parse_not();
    ExprPtr parse_comparison();
    ExprPtr parse_bitor();
    ExprPtr parse_bitxor();
    ExprPtr parse_bitand();
    ExprPtr parse_shift();
    ExprPtr parse_add();
    ExprPtr parse_mul();
    ExprPtr parse_unary();
    ExprPtr parse_power();
    ExprPtr parse_await();
    ExprPtr parse_postfix();
    ExprPtr parse_primary();
    ExprPtr parse_fstring(const Token& tok);
    std::vector<CompClause> parse_comp_clauses();
    ExprPtr parse_target_list();
};

} // namespace pysafe
