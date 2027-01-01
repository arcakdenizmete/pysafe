#include "parser.hpp"

#include <utility>

namespace pysafe {

Parser::Parser(std::vector<Token> tokens) : tokens_(std::move(tokens)) {}

const Token& Parser::expect(TokenKind k, const char* msg) {
    if (check(k)) return advance();
    throw PyError("SyntaxError", std::string(msg) + " (got '" + peek().text + "')", peek().line);
}

void Parser::skip_newlines() {
    while (match(TokenKind::NEWLINE)) {}
}

std::vector<StmtPtr> Parser::parse_module() {
    std::vector<StmtPtr> stmts;
    skip_newlines();
    while (!check(TokenKind::END_OF_FILE)) {
        stmts.push_back(parse_stmt());
        skip_newlines();
    }
    return stmts;
}

ExprPtr Parser::parse_single_expr() {
    skip_newlines();
    ExprPtr e = parse_expr_or_tuple();
    skip_newlines();
    return e;
}

std::vector<StmtPtr> Parser::parse_block() {
    std::vector<StmtPtr> body;
    if (match(TokenKind::NEWLINE)) {
        skip_newlines();
        expect(TokenKind::INDENT, "expected an indented block");
        skip_newlines();
        while (!check(TokenKind::DEDENT) && !check(TokenKind::END_OF_FILE)) {
            body.push_back(parse_stmt());
            skip_newlines();
        }
        expect(TokenKind::DEDENT, "expected dedent");
    } else {
        while (!check(TokenKind::NEWLINE) && !check(TokenKind::END_OF_FILE) && !check(TokenKind::DEDENT)) {
            body.push_back(parse_simple_stmt());
            if (pos_ > 0 && tokens_[pos_ - 1].kind == TokenKind::NEWLINE) return body;
        }
        match(TokenKind::NEWLINE);
    }
    return body;
}

StmtPtr Parser::parse_stmt() {
    if (check(TokenKind::AT)) return parse_decorated();
    if (check(TokenKind::KW_ASYNC)) {
        advance();
        if (check(TokenKind::KW_DEF)) return parse_def({}, true);
        if (check(TokenKind::KW_FOR)) return parse_for(true);
        if (check(TokenKind::KW_WITH)) return parse_with(true);
        throw PyError("SyntaxError", "expected 'def', 'for', or 'with' after 'async'", peek().line);
    }
    if (check(TokenKind::IDENT) && peek().text == "type") {
        // PEP 695 soft keyword: `type Point = ...` or `type Alias[T] = ...`
        if (peek(1).kind == TokenKind::IDENT &&
            (peek(2).kind == TokenKind::ASSIGN || peek(2).kind == TokenKind::LBRACKET)) {
            uint32_t ln = advance().line; // consume 'type'
            std::string alias_name = advance().text;
            if (match(TokenKind::LBRACKET)) {
                int d = 1;
                while (!check(TokenKind::END_OF_FILE) && d > 0) {
                    if (check(TokenKind::LBRACKET)) ++d;
                    else if (check(TokenKind::RBRACKET)) --d;
                    advance();
                }
            }
            expect(TokenKind::ASSIGN, "expected '=' in type alias");
            skip_type_annotation();
            match(TokenKind::SEMICOLON);
            match(TokenKind::NEWLINE);
            std::vector<ExprPtr> tgts;
            tgts.push_back(make_expr<VarExpr>(ln, alias_name));
            return make_stmt<AssignStmt>(ln, std::move(tgts), make_expr<StringLitExpr>(ln, "TypeAlias(" + alias_name + ")"));
        }
    }
    if (check(TokenKind::IDENT) && peek().text == "match") {
        // Soft keyword check: `match <subject>:` (not `match = ...` or `match(...)` on its own line)
        // Scan ahead to see if there's a ':' before NEWLINE at bracket depth 0
        size_t scan = 1;
        int depth = 0;
        bool is_match_stmt = false;
        while (pos_ + scan < tokens_.size()) {
            TokenKind k = tokens_[pos_ + scan].kind;
            if (k == TokenKind::LPAREN || k == TokenKind::LBRACKET || k == TokenKind::LBRACE) ++depth;
            else if (k == TokenKind::RPAREN || k == TokenKind::RBRACKET || k == TokenKind::RBRACE) --depth;
            else if (depth == 0 && k == TokenKind::COLON) { is_match_stmt = true; break; }
            else if (depth == 0 && (k == TokenKind::NEWLINE || k == TokenKind::END_OF_FILE || k == TokenKind::ASSIGN)) break;
            ++scan;
        }
        if (is_match_stmt) return parse_match();
    }

    switch (peek().kind) {
        case TokenKind::KW_IF: return parse_if();
        case TokenKind::KW_WHILE: return parse_while();
        case TokenKind::KW_FOR: return parse_for(false);
        case TokenKind::KW_DEF: return parse_def();
        case TokenKind::KW_CLASS: return parse_class();
        case TokenKind::KW_TRY: return parse_try();
        case TokenKind::KW_WITH: return parse_with(false);
        default: return parse_simple_stmt();
    }
}

StmtPtr Parser::parse_decorated() {
    std::vector<ExprPtr> decorators;
    while (match(TokenKind::AT)) {
        decorators.push_back(parse_expr());
        expect(TokenKind::NEWLINE, "expected newline after decorator");
        skip_newlines();
    }
    if (match(TokenKind::KW_ASYNC)) {
        return parse_def(std::move(decorators), true);
    }
    if (check(TokenKind::KW_DEF)) return parse_def(std::move(decorators), false);
    if (check(TokenKind::KW_CLASS)) return parse_class(std::move(decorators));
    throw PyError("SyntaxError", "expected 'def' or 'class' after decorator", peek().line);
}

StmtPtr Parser::parse_if() {
    uint32_t ln = expect(TokenKind::KW_IF, "expected 'if'").line;
    IfStmt node;
    ExprPtr cond = parse_named_expr();
    expect(TokenKind::COLON, "expected ':' after if condition");
    node.branches.push_back(IfBranch{std::move(cond), parse_block()});
    skip_newlines();
    while (match(TokenKind::KW_ELIF)) {
        ExprPtr econd = parse_named_expr();
        expect(TokenKind::COLON, "expected ':' after elif condition");
        node.branches.push_back(IfBranch{std::move(econd), parse_block()});
        skip_newlines();
    }
    if (match(TokenKind::KW_ELSE)) {
        expect(TokenKind::COLON, "expected ':' after else");
        node.else_body = parse_block();
    }
    return make_stmt<IfStmt>(ln, std::move(node));
}

StmtPtr Parser::parse_while() {
    uint32_t ln = expect(TokenKind::KW_WHILE, "expected 'while'").line;
    ExprPtr cond = parse_named_expr();
    expect(TokenKind::COLON, "expected ':' after while condition");
    auto body = parse_block();
    std::vector<StmtPtr> else_body;
    skip_newlines();
    if (match(TokenKind::KW_ELSE)) {
        expect(TokenKind::COLON, "expected ':' after while-else");
        else_body = parse_block();
    }
    return make_stmt<WhileStmt>(ln, std::move(cond), std::move(body), std::move(else_body));
}

ExprPtr Parser::parse_target_list() {
    uint32_t ln = peek().line;
    std::vector<ExprPtr> targets;
    auto parse_one = [&]() -> ExprPtr {
        if (match(TokenKind::STAR)) {
            return make_expr<StarredExpr>(peek().line, parse_postfix());
        }
        return parse_postfix();
    };
    targets.push_back(parse_one());
    while (match(TokenKind::COMMA)) {
        if (check(TokenKind::KW_IN) || check(TokenKind::COLON) || check(TokenKind::ASSIGN)) break;
        targets.push_back(parse_one());
    }
    if (targets.size() == 1) return std::move(targets[0]);
    return make_expr<TupleExpr>(ln, std::move(targets));
}

StmtPtr Parser::parse_for(bool is_async) {
    uint32_t ln = expect(TokenKind::KW_FOR, "expected 'for'").line;
    ExprPtr target = parse_target_list();
    expect(TokenKind::KW_IN, "expected 'in' in for loop");
    ExprPtr iter = parse_expr_or_tuple();
    expect(TokenKind::COLON, "expected ':' after for header");
    auto body = parse_block();
    std::vector<StmtPtr> else_body;
    skip_newlines();
    if (match(TokenKind::KW_ELSE)) {
        expect(TokenKind::COLON, "expected ':' after for-else");
        else_body = parse_block();
    }
    return make_stmt<ForStmt>(ln, std::move(target), std::move(iter), std::move(body), std::move(else_body), is_async);
}

std::string Parser::skip_type_annotation() {
    int depth = 0;
    std::string ann;
    while (!check(TokenKind::END_OF_FILE)) {
        TokenKind k = peek().kind;
        if (k == TokenKind::LPAREN || k == TokenKind::LBRACKET || k == TokenKind::LBRACE) {
            ++depth;
            ann += peek().text;
            advance();
        } else if (k == TokenKind::RPAREN || k == TokenKind::RBRACKET || k == TokenKind::RBRACE) {
            if (depth == 0) break;
            --depth;
            ann += peek().text;
            advance();
        } else if (depth == 0 && (k == TokenKind::COMMA || k == TokenKind::ASSIGN ||
                                  k == TokenKind::COLON || k == TokenKind::NEWLINE ||
                                  k == TokenKind::SEMICOLON)) {
            break;
        } else {
            ann += peek().text;
            advance();
        }
    }
    return ann;
}

std::vector<ParamDef> Parser::parse_params(TokenKind end_tok) {
    std::vector<ParamDef> params;
    while (!check(end_tok) && !check(TokenKind::END_OF_FILE)) {
        if (match(TokenKind::SLASH)) {
            // Positional-only separator `/`
            if (!match(TokenKind::COMMA)) break;
            continue;
        }
        ParamDef p;
        if (match(TokenKind::DSTAR)) {
            p.is_varkwargs = true;
        } else if (match(TokenKind::STAR)) {
            if (check(TokenKind::COMMA) || check(end_tok)) {
                // Bare `*` keyword-only separator
                if (!match(TokenKind::COMMA)) break;
                continue;
            }
            p.is_varargs = true;
        }
        p.name = expect(TokenKind::IDENT, "expected parameter name").text;
        if (end_tok == TokenKind::RPAREN && match(TokenKind::COLON)) {
            skip_type_annotation();
        }
        if (match(TokenKind::ASSIGN)) {
            p.default_val = parse_expr();
        }
        params.push_back(std::move(p));
        if (!match(TokenKind::COMMA)) break;
    }
    return params;
}

StmtPtr Parser::parse_def(std::vector<ExprPtr> decorators, bool is_async) {
    uint32_t ln = expect(TokenKind::KW_DEF, "expected 'def'").line;
    std::string name = expect(TokenKind::IDENT, "expected function name").text;
    // Optional PEP 695 type parameters `def f[T](...)`
    if (match(TokenKind::LBRACKET)) {
        int d = 1;
        while (!check(TokenKind::END_OF_FILE) && d > 0) {
            if (check(TokenKind::LBRACKET)) ++d;
            else if (check(TokenKind::RBRACKET)) --d;
            advance();
        }
    }
    expect(TokenKind::LPAREN, "expected '(' after function name");
    auto params = parse_params(TokenKind::RPAREN);
    expect(TokenKind::RPAREN, "expected ')' after parameters");
    if (match(TokenKind::ARROW)) skip_type_annotation();
    expect(TokenKind::COLON, "expected ':' after function signature");
    auto body = parse_block();
    return make_stmt<FuncDefStmt>(ln, std::move(name), std::move(params), std::move(body),
                                  std::move(decorators), is_async);
}

StmtPtr Parser::parse_class(std::vector<ExprPtr> decorators) {
    uint32_t ln = expect(TokenKind::KW_CLASS, "expected 'class'").line;
    std::string name = expect(TokenKind::IDENT, "expected class name").text;
    if (match(TokenKind::LBRACKET)) {
        int d = 1;
        while (!check(TokenKind::END_OF_FILE) && d > 0) {
            if (check(TokenKind::LBRACKET)) ++d;
            else if (check(TokenKind::RBRACKET)) --d;
            advance();
        }
    }
    std::vector<ExprPtr> bases;
    if (match(TokenKind::LPAREN)) {
        while (!check(TokenKind::RPAREN) && !check(TokenKind::END_OF_FILE)) {
            if (check(TokenKind::IDENT) && peek(1).kind == TokenKind::ASSIGN) {
                // Skip metaclass=... keyword args in class header
                advance(); advance();
                parse_expr();
            } else {
                bases.push_back(parse_expr());
            }
            if (!match(TokenKind::COMMA)) break;
        }
        expect(TokenKind::RPAREN, "expected ')' after class bases");
    }
    expect(TokenKind::COLON, "expected ':' after class header");
    auto body = parse_block();
    return make_stmt<ClassDefStmt>(ln, std::move(name), std::move(bases), std::move(body), std::move(decorators));
}

StmtPtr Parser::parse_try() {
    uint32_t ln = expect(TokenKind::KW_TRY, "expected 'try'").line;
    expect(TokenKind::COLON, "expected ':' after try");
    TryStmt node;
    node.try_body = parse_block();
    skip_newlines();
    while (match(TokenKind::KW_EXCEPT)) {
        match(TokenKind::STAR); // Python 3.11 `except*`
        ExceptClause clause;
        if (!check(TokenKind::COLON)) {
            if (match(TokenKind::LPAREN)) {
                while (!check(TokenKind::RPAREN) && !check(TokenKind::END_OF_FILE)) {
                    std::string tname = expect(TokenKind::IDENT, "expected exception type").text;
                    while (match(TokenKind::DOT)) tname = expect(TokenKind::IDENT, "expected name").text;
                    clause.exc_types.push_back(std::move(tname));
                    if (!match(TokenKind::COMMA)) break;
                }
                expect(TokenKind::RPAREN, "expected ')'");
            } else {
                std::string tname = expect(TokenKind::IDENT, "expected exception type").text;
                while (match(TokenKind::DOT)) tname = expect(TokenKind::IDENT, "expected name").text;
                clause.exc_types.push_back(std::move(tname));
            }
            if (match(TokenKind::KW_AS)) {
                clause.var_name = expect(TokenKind::IDENT, "expected exception variable name").text;
            }
        }
        expect(TokenKind::COLON, "expected ':' after except");
        clause.body = parse_block();
        node.excepts.push_back(std::move(clause));
        skip_newlines();
    }
    if (match(TokenKind::KW_ELSE)) {
        expect(TokenKind::COLON, "expected ':' after try-else");
        node.else_body = parse_block();
        skip_newlines();
    }
    if (match(TokenKind::KW_FINALLY)) {
        expect(TokenKind::COLON, "expected ':' after finally");
        node.finally_body = parse_block();
    }
    return make_stmt<TryStmt>(ln, std::move(node));
}

StmtPtr Parser::parse_with(bool is_async) {
    uint32_t ln = expect(TokenKind::KW_WITH, "expected 'with'").line;
    WithStmt node;
    node.is_async = is_async;
    bool paren = match(TokenKind::LPAREN);
    do {
        if (paren && check(TokenKind::RPAREN)) break;
        WithItem item;
        item.context_expr = parse_expr();
        if (match(TokenKind::KW_AS)) {
            item.var_target = parse_postfix();
        }
        node.items.push_back(std::move(item));
    } while (match(TokenKind::COMMA));
    if (paren) expect(TokenKind::RPAREN, "expected ')'");
    expect(TokenKind::COLON, "expected ':' after with");
    node.body = parse_block();
    return make_stmt<WithStmt>(ln, std::move(node));
}

MatchPattern Parser::parse_closed_pattern() {
    const Token& tok = peek();
    if (match(TokenKind::STAR)) {
        MatchPattern p;
        p.kind = MatchPattern::Kind::STAR;
        p.capture_name = expect(TokenKind::IDENT, "expected name after '*' in pattern").text;
        return p;
    }
    if (tok.kind == TokenKind::IDENT && tok.text == "_") {
        advance();
        MatchPattern p;
        p.kind = MatchPattern::Kind::WILDCARD;
        return p;
    }
    if (tok.kind == TokenKind::INT || tok.kind == TokenKind::FLOAT || tok.kind == TokenKind::IMAG ||
        tok.kind == TokenKind::STRING || tok.kind == TokenKind::BYTES ||
        tok.kind == TokenKind::KW_TRUE || tok.kind == TokenKind::KW_FALSE ||
        tok.kind == TokenKind::KW_NONE || tok.kind == TokenKind::MINUS) {
        MatchPattern p;
        p.kind = MatchPattern::Kind::LITERAL;
        p.literal = parse_unary();
        return p;
    }
    if (match(TokenKind::LBRACKET) || match(TokenKind::LPAREN)) {
        TokenKind close = (tok.kind == TokenKind::LBRACKET) ? TokenKind::RBRACKET : TokenKind::RPAREN;
        if (close == TokenKind::RPAREN && !check(TokenKind::RPAREN)) {
            // Could be parenthesized pattern `(1 | 2)` or sequence `(a, b)`
            MatchPattern first = parse_pattern();
            if (!match(TokenKind::COMMA)) {
                expect(TokenKind::RPAREN, "expected ')'");
                return first;
            }
            MatchPattern p;
            p.kind = MatchPattern::Kind::SEQUENCE;
            p.sub_patterns.push_back(std::move(first));
            while (!check(TokenKind::RPAREN) && !check(TokenKind::END_OF_FILE)) {
                p.sub_patterns.push_back(parse_pattern());
                if (!match(TokenKind::COMMA)) break;
            }
            expect(TokenKind::RPAREN, "expected ')'");
            return p;
        }
        MatchPattern p;
        p.kind = MatchPattern::Kind::SEQUENCE;
        while (!check(close) && !check(TokenKind::END_OF_FILE)) {
            p.sub_patterns.push_back(parse_pattern());
            if (!match(TokenKind::COMMA)) break;
        }
        expect(close, "expected closing bracket in sequence pattern");
        return p;
    }
    if (match(TokenKind::LBRACE)) {
        MatchPattern p;
        p.kind = MatchPattern::Kind::MAPPING;
        while (!check(TokenKind::RBRACE) && !check(TokenKind::END_OF_FILE)) {
            if (match(TokenKind::DSTAR)) {
                p.mapping_rest = expect(TokenKind::IDENT, "expected name after '**' in mapping pattern").text;
                match(TokenKind::COMMA);
                break;
            }
            ExprPtr k = parse_primary();
            expect(TokenKind::COLON, "expected ':' in mapping pattern");
            MatchPattern vp = parse_pattern();
            p.mapping_items.emplace_back(std::move(k), std::make_unique<MatchPattern>(std::move(vp)));
            if (!match(TokenKind::COMMA)) break;
        }
        expect(TokenKind::RBRACE, "expected '}' in mapping pattern");
        return p;
    }
    if (check(TokenKind::IDENT)) {
        uint32_t ln = tok.line;
        std::string name = advance().text;
        // Dotted value pattern: `Color.RED`
        if (check(TokenKind::DOT)) {
            ExprPtr expr = make_expr<VarExpr>(ln, name);
            while (match(TokenKind::DOT)) {
                expr = make_expr<AttrExpr>(ln, std::move(expr), expect(TokenKind::IDENT, "expected attr").text);
            }
            MatchPattern p;
            p.kind = MatchPattern::Kind::VALUE;
            p.literal = std::move(expr);
            return p;
        }
        if (match(TokenKind::LPAREN)) {
            MatchPattern p;
            p.kind = MatchPattern::Kind::CLASS;
            p.class_name = std::move(name);
            while (!check(TokenKind::RPAREN) && !check(TokenKind::END_OF_FILE)) {
                if (check(TokenKind::IDENT) && peek(1).kind == TokenKind::ASSIGN) {
                    std::string k = advance().text;
                    advance(); // '='
                    MatchPattern vp = parse_pattern();
                    p.class_kwargs.emplace_back(std::move(k), std::make_unique<MatchPattern>(std::move(vp)));
                } else {
                    p.sub_patterns.push_back(parse_pattern());
                }
                if (!match(TokenKind::COMMA)) break;
            }
            expect(TokenKind::RPAREN, "expected ')' in class pattern");
            return p;
        }
        MatchPattern p;
        p.kind = MatchPattern::Kind::CAPTURE;
        p.capture_name = std::move(name);
        return p;
    }
    throw PyError("SyntaxError", "invalid match pattern", tok.line);
}

MatchPattern Parser::parse_pattern() {
    MatchPattern first = parse_closed_pattern();
    if (check(TokenKind::PIPE)) {
        MatchPattern orp;
        orp.kind = MatchPattern::Kind::OR;
        orp.sub_patterns.push_back(std::move(first));
        while (match(TokenKind::PIPE)) {
            orp.sub_patterns.push_back(parse_closed_pattern());
        }
        first = std::move(orp);
    }
    if (match(TokenKind::KW_AS)) {
        first.as_name = expect(TokenKind::IDENT, "expected variable name after 'as'").text;
    }
    return first;
}

StmtPtr Parser::parse_match() {
    uint32_t ln = advance().line; // consume 'match'
    MatchStmt node;
    node.subject = parse_expr_or_tuple();
    expect(TokenKind::COLON, "expected ':' after match subject");
    expect(TokenKind::NEWLINE, "expected newline after match:");
    skip_newlines();
    expect(TokenKind::INDENT, "expected indented case block");
    skip_newlines();
    while (!check(TokenKind::DEDENT) && !check(TokenKind::END_OF_FILE)) {
        if (!check(TokenKind::IDENT) || peek().text != "case") {
            throw PyError("SyntaxError", "expected 'case' inside match block", peek().line);
        }
        advance();
        MatchCase mc;
        mc.pattern = parse_pattern();
        if (match(TokenKind::KW_IF)) {
            mc.guard = parse_expr();
        }
        expect(TokenKind::COLON, "expected ':' after case pattern");
        mc.body = parse_block();
        node.cases.push_back(std::move(mc));
        skip_newlines();
    }
    expect(TokenKind::DEDENT, "expected dedent after match block");
    return make_stmt<MatchStmt>(ln, std::move(node));
}

StmtPtr Parser::parse_import() {
    uint32_t ln = expect(TokenKind::KW_IMPORT, "expected 'import'").line;
    ImportStmt node;
    do {
        std::string mod = expect(TokenKind::IDENT, "expected module name").text;
        std::string first_part = mod;
        while (match(TokenKind::DOT)) {
            mod += "." + expect(TokenKind::IDENT, "expected submodule name").text;
        }
        std::string alias = first_part;
        if (match(TokenKind::KW_AS)) {
            alias = expect(TokenKind::IDENT, "expected alias name").text;
        }
        node.items.push_back(ImportAlias{std::move(mod), std::move(alias)});
    } while (match(TokenKind::COMMA));
    match(TokenKind::SEMICOLON);
    match(TokenKind::NEWLINE);
    return make_stmt<ImportStmt>(ln, std::move(node));
}

StmtPtr Parser::parse_from_import() {
    uint32_t ln = expect(TokenKind::KW_FROM, "expected 'from'").line;
    FromImportStmt node;
    while (true) {
        if (match(TokenKind::DOT)) { node.relative_level += 1; }
        else if (match(TokenKind::ELLIPSIS)) { node.relative_level += 3; }
        else break;
    }
    if (check(TokenKind::IDENT)) {
        node.module_name = advance().text;
        while (match(TokenKind::DOT)) {
            node.module_name += "." + expect(TokenKind::IDENT, "expected submodule name").text;
        }
    }
    expect(TokenKind::KW_IMPORT, "expected 'import'");
    if (match(TokenKind::STAR)) {
        node.is_star = true;
    } else {
        bool paren = match(TokenKind::LPAREN);
        while (!check(TokenKind::END_OF_FILE)) {
            if (paren && check(TokenKind::RPAREN)) break;
            std::string orig = expect(TokenKind::IDENT, "expected imported symbol").text;
            std::string alias = orig;
            if (match(TokenKind::KW_AS)) {
                alias = expect(TokenKind::IDENT, "expected alias name").text;
            }
            node.names.emplace_back(std::move(orig), std::move(alias));
            if (!match(TokenKind::COMMA)) break;
            if (paren && check(TokenKind::RPAREN)) break;
        }
        if (paren) expect(TokenKind::RPAREN, "expected ')'");
    }
    match(TokenKind::SEMICOLON);
    match(TokenKind::NEWLINE);
    return make_stmt<FromImportStmt>(ln, std::move(node));
}

StmtPtr Parser::parse_simple_stmt() {
    uint32_t ln = peek().line;

    if (match(TokenKind::KW_RETURN)) {
        ExprPtr val;
        if (!check(TokenKind::NEWLINE) && !check(TokenKind::END_OF_FILE) &&
            !check(TokenKind::SEMICOLON) && !check(TokenKind::DEDENT)) {
            val = parse_expr_or_tuple(true);
        }
        match(TokenKind::SEMICOLON);
        match(TokenKind::NEWLINE);
        return make_stmt<ReturnStmt>(ln, std::move(val));
    }
    if (match(TokenKind::KW_BREAK)) {
        match(TokenKind::SEMICOLON); match(TokenKind::NEWLINE);
        return make_stmt<BreakStmt>(ln);
    }
    if (match(TokenKind::KW_CONTINUE)) {
        match(TokenKind::SEMICOLON); match(TokenKind::NEWLINE);
        return make_stmt<ContinueStmt>(ln);
    }
    if (match(TokenKind::KW_PASS)) {
        match(TokenKind::SEMICOLON); match(TokenKind::NEWLINE);
        return make_stmt<PassStmt>(ln);
    }
    if (match(TokenKind::KW_RAISE)) {
        ExprPtr exc, cause;
        if (!check(TokenKind::NEWLINE) && !check(TokenKind::END_OF_FILE) && !check(TokenKind::SEMICOLON)) {
            exc = parse_expr();
            if (match(TokenKind::KW_FROM)) cause = parse_expr();
        }
        match(TokenKind::SEMICOLON); match(TokenKind::NEWLINE);
        return make_stmt<RaiseStmt>(ln, std::move(exc), std::move(cause));
    }
    if (match(TokenKind::KW_ASSERT)) {
        ExprPtr cond = parse_expr();
        ExprPtr msg;
        if (match(TokenKind::COMMA)) msg = parse_expr();
        match(TokenKind::SEMICOLON); match(TokenKind::NEWLINE);
        return make_stmt<AssertStmt>(ln, std::move(cond), std::move(msg));
    }
    if (match(TokenKind::KW_DEL)) {
        std::vector<ExprPtr> targets;
        do { targets.push_back(parse_postfix()); } while (match(TokenKind::COMMA));
        match(TokenKind::SEMICOLON); match(TokenKind::NEWLINE);
        return make_stmt<DelStmt>(ln, std::move(targets));
    }
    if (match(TokenKind::KW_GLOBAL)) {
        std::vector<std::string> names;
        do { names.push_back(expect(TokenKind::IDENT, "expected variable name").text); } while (match(TokenKind::COMMA));
        match(TokenKind::SEMICOLON); match(TokenKind::NEWLINE);
        return make_stmt<GlobalStmt>(ln, std::move(names));
    }
    if (match(TokenKind::KW_NONLOCAL)) {
        std::vector<std::string> names;
        do { names.push_back(expect(TokenKind::IDENT, "expected variable name").text); } while (match(TokenKind::COMMA));
        match(TokenKind::SEMICOLON); match(TokenKind::NEWLINE);
        return make_stmt<NonlocalStmt>(ln, std::move(names));
    }
    if (check(TokenKind::KW_IMPORT)) return parse_import();
    if (check(TokenKind::KW_FROM)) return parse_from_import();

    // Standalone `yield` / `yield from` statement
    if (check(TokenKind::KW_YIELD)) {
        ExprPtr ye = parse_expr();
        match(TokenKind::SEMICOLON); match(TokenKind::NEWLINE);
        return make_stmt<ExprStmt>(ln, std::move(ye));
    }

    ExprPtr lhs = parse_expr_or_tuple(true);

    // Optional variable type annotation: `x: int = 5` or `x: int`
    if (match(TokenKind::COLON)) {
        std::string ann_str = skip_type_annotation();
        ExprPtr rhs;
        if (match(TokenKind::ASSIGN)) {
            rhs = parse_expr_or_tuple();
        }
        match(TokenKind::SEMICOLON); match(TokenKind::NEWLINE);
        if (auto* ne = std::get_if<VarExpr>(&lhs->node)) {
            return make_stmt<AnnAssignStmt>(ln, ne->name, std::move(ann_str), std::move(rhs));
        }
        if (rhs) {
            std::vector<ExprPtr> targets;
            targets.push_back(std::move(lhs));
            return make_stmt<AssignStmt>(ln, std::move(targets), std::move(rhs));
        }
        return make_stmt<PassStmt>(ln);
    }

    // Normal or chained assignment: `a = b = c = expr`
    if (match(TokenKind::ASSIGN)) {
        std::vector<ExprPtr> targets;
        targets.push_back(std::move(lhs));
        ExprPtr rhs = parse_expr_or_tuple(true);
        while (match(TokenKind::ASSIGN)) {
            targets.push_back(std::move(rhs));
            rhs = parse_expr_or_tuple(true);
        }
        match(TokenKind::SEMICOLON); match(TokenKind::NEWLINE);
        return make_stmt<AssignStmt>(ln, std::move(targets), std::move(rhs));
    }

    // Augmented assignment
    auto match_aug = [&]() -> std::optional<BinaryOp> {
        switch (peek().kind) {
            case TokenKind::PLUS_EQ: advance(); return BinaryOp::ADD;
            case TokenKind::MINUS_EQ: advance(); return BinaryOp::SUB;
            case TokenKind::STAR_EQ: advance(); return BinaryOp::MUL;
            case TokenKind::SLASH_EQ: advance(); return BinaryOp::DIV;
            case TokenKind::DSLASH_EQ: advance(); return BinaryOp::FLOORDIV;
            case TokenKind::PERCENT_EQ: advance(); return BinaryOp::MOD;
            case TokenKind::DSTAR_EQ: advance(); return BinaryOp::POW;
            case TokenKind::AT_EQ: advance(); return BinaryOp::MATMUL;
            case TokenKind::AMP_EQ: advance(); return BinaryOp::BIT_AND;
            case TokenKind::PIPE_EQ: advance(); return BinaryOp::BIT_OR;
            case TokenKind::CARET_EQ: advance(); return BinaryOp::BIT_XOR;
            case TokenKind::LSHIFT_EQ: advance(); return BinaryOp::LSHIFT;
            case TokenKind::RSHIFT_EQ: advance(); return BinaryOp::RSHIFT;
            default: return std::nullopt;
        }
    };

    if (auto op = match_aug()) {
        ExprPtr rhs = parse_expr_or_tuple();
        match(TokenKind::SEMICOLON); match(TokenKind::NEWLINE);
        return make_stmt<AugAssignStmt>(ln, std::move(lhs), *op, std::move(rhs));
    }

    match(TokenKind::SEMICOLON);
    match(TokenKind::NEWLINE);
    return make_stmt<ExprStmt>(ln, std::move(lhs));
}

// ---------------- Expressions ----------------

ExprPtr Parser::parse_expr_or_tuple(bool allow_star) {
    uint32_t ln = peek().line;
    auto parse_item = [&]() -> ExprPtr {
        if (allow_star && match(TokenKind::STAR)) {
            return make_expr<StarredExpr>(peek().line, parse_expr());
        }
        return parse_named_expr();
    };
    ExprPtr first = parse_item();
    if (!check(TokenKind::COMMA)) return first;
    std::vector<ExprPtr> elems;
    elems.push_back(std::move(first));
    while (match(TokenKind::COMMA)) {
        if (check(TokenKind::NEWLINE) || check(TokenKind::END_OF_FILE) ||
            check(TokenKind::ASSIGN) || check(TokenKind::COLON) ||
            check(TokenKind::RPAREN) || check(TokenKind::RBRACKET) ||
            check(TokenKind::SEMICOLON) || check(TokenKind::DEDENT)) {
            break;
        }
        elems.push_back(parse_item());
    }
    return make_expr<TupleExpr>(ln, std::move(elems));
}

ExprPtr Parser::parse_named_expr() {
    if (check(TokenKind::IDENT) && peek(1).kind == TokenKind::COLON_EQ) {
        uint32_t ln = peek().line;
        std::string name = advance().text;
        advance(); // ':='
        return make_expr<WalrusExpr>(ln, std::move(name), parse_expr());
    }
    return parse_expr();
}

ExprPtr Parser::parse_expr() {
    if (check(TokenKind::KW_YIELD)) {
        uint32_t ln = advance().line;
        bool is_from = match(TokenKind::KW_FROM);
        ExprPtr val;
        if (is_from || (!check(TokenKind::NEWLINE) && !check(TokenKind::RPAREN) &&
                        !check(TokenKind::SEMICOLON) && !check(TokenKind::END_OF_FILE) &&
                        !check(TokenKind::DEDENT))) {
            val = parse_expr_or_tuple();
        }
        return make_expr<YieldExpr>(ln, std::move(val), is_from);
    }
    if (check(TokenKind::KW_LAMBDA)) return parse_lambda();
    return parse_ternary();
}

ExprPtr Parser::parse_lambda() {
    uint32_t ln = expect(TokenKind::KW_LAMBDA, "expected 'lambda'").line;
    auto params = parse_params(TokenKind::COLON);
    expect(TokenKind::COLON, "expected ':' in lambda");
    ExprPtr body = parse_expr();
    return make_expr<LambdaExpr>(ln, std::move(params), std::move(body));
}

ExprPtr Parser::parse_ternary() {
    uint32_t ln = peek().line;
    ExprPtr expr = parse_or();
    if (match(TokenKind::KW_IF)) {
        ExprPtr cond = parse_or();
        expect(TokenKind::KW_ELSE, "expected 'else' in conditional expression");
        ExprPtr else_e = parse_expr();
        return make_expr<TernaryExpr>(ln, std::move(cond), std::move(expr), std::move(else_e));
    }
    return expr;
}

ExprPtr Parser::parse_or() {
    ExprPtr left = parse_and();
    while (match(TokenKind::KW_OR)) {
        uint32_t ln = peek().line;
        left = make_expr<LogicalExpr>(ln, false, std::move(left), parse_and());
    }
    return left;
}

ExprPtr Parser::parse_and() {
    ExprPtr left = parse_not();
    while (match(TokenKind::KW_AND)) {
        uint32_t ln = peek().line;
        left = make_expr<LogicalExpr>(ln, true, std::move(left), parse_not());
    }
    return left;
}

ExprPtr Parser::parse_not() {
    if (match(TokenKind::KW_NOT)) {
        uint32_t ln = peek().line;
        return make_expr<UnaryExpr>(ln, UnaryOp::NOT, parse_not());
    }
    return parse_comparison();
}

ExprPtr Parser::parse_comparison() {
    uint32_t ln = peek().line;
    ExprPtr left = parse_bitor();
    std::vector<CompareOp> ops;
    std::vector<ExprPtr> comps;

    while (true) {
        CompareOp op;
        if (match(TokenKind::EQ)) op = CompareOp::EQ;
        else if (match(TokenKind::NE)) op = CompareOp::NE;
        else if (match(TokenKind::LT)) op = CompareOp::LT;
        else if (match(TokenKind::LE)) op = CompareOp::LE;
        else if (match(TokenKind::GT)) op = CompareOp::GT;
        else if (match(TokenKind::GE)) op = CompareOp::GE;
        else if (match(TokenKind::KW_IN)) op = CompareOp::IN;
        else if (check(TokenKind::KW_NOT) && peek(1).kind == TokenKind::KW_IN) {
            advance(); advance(); op = CompareOp::NOT_IN;
        } else if (match(TokenKind::KW_IS)) {
            op = match(TokenKind::KW_NOT) ? CompareOp::IS_NOT : CompareOp::IS;
        } else break;
        ops.push_back(op);
        comps.push_back(parse_bitor());
    }

    if (ops.empty()) return left;
    return make_expr<CompareExpr>(ln, std::move(left), std::move(ops), std::move(comps));
}

ExprPtr Parser::parse_bitor() {
    ExprPtr left = parse_bitxor();
    while (match(TokenKind::PIPE)) {
        uint32_t ln = peek().line;
        left = make_expr<BinaryExpr>(ln, BinaryOp::BIT_OR, std::move(left), parse_bitxor());
    }
    return left;
}

ExprPtr Parser::parse_bitxor() {
    ExprPtr left = parse_bitand();
    while (match(TokenKind::CARET)) {
        uint32_t ln = peek().line;
        left = make_expr<BinaryExpr>(ln, BinaryOp::BIT_XOR, std::move(left), parse_bitand());
    }
    return left;
}

ExprPtr Parser::parse_bitand() {
    ExprPtr left = parse_shift();
    while (match(TokenKind::AMP)) {
        uint32_t ln = peek().line;
        left = make_expr<BinaryExpr>(ln, BinaryOp::BIT_AND, std::move(left), parse_shift());
    }
    return left;
}

ExprPtr Parser::parse_shift() {
    ExprPtr left = parse_add();
    while (true) {
        uint32_t ln = peek().line;
        if (match(TokenKind::LSHIFT)) left = make_expr<BinaryExpr>(ln, BinaryOp::LSHIFT, std::move(left), parse_add());
        else if (match(TokenKind::RSHIFT)) left = make_expr<BinaryExpr>(ln, BinaryOp::RSHIFT, std::move(left), parse_add());
        else break;
    }
    return left;
}

ExprPtr Parser::parse_add() {
    ExprPtr left = parse_mul();
    while (true) {
        uint32_t ln = peek().line;
        if (match(TokenKind::PLUS)) left = make_expr<BinaryExpr>(ln, BinaryOp::ADD, std::move(left), parse_mul());
        else if (match(TokenKind::MINUS)) left = make_expr<BinaryExpr>(ln, BinaryOp::SUB, std::move(left), parse_mul());
        else break;
    }
    return left;
}

ExprPtr Parser::parse_mul() {
    ExprPtr left = parse_unary();
    while (true) {
        uint32_t ln = peek().line;
        if (match(TokenKind::STAR)) left = make_expr<BinaryExpr>(ln, BinaryOp::MUL, std::move(left), parse_unary());
        else if (match(TokenKind::SLASH)) left = make_expr<BinaryExpr>(ln, BinaryOp::DIV, std::move(left), parse_unary());
        else if (match(TokenKind::DSLASH)) left = make_expr<BinaryExpr>(ln, BinaryOp::FLOORDIV, std::move(left), parse_unary());
        else if (match(TokenKind::PERCENT)) left = make_expr<BinaryExpr>(ln, BinaryOp::MOD, std::move(left), parse_unary());
        else if (match(TokenKind::AT)) left = make_expr<BinaryExpr>(ln, BinaryOp::MATMUL, std::move(left), parse_unary());
        else break;
    }
    return left;
}

ExprPtr Parser::parse_unary() {
    uint32_t ln = peek().line;
    if (match(TokenKind::MINUS)) return make_expr<UnaryExpr>(ln, UnaryOp::NEG, parse_unary());
    if (match(TokenKind::PLUS)) return make_expr<UnaryExpr>(ln, UnaryOp::POS, parse_unary());
    if (match(TokenKind::TILDE)) return make_expr<UnaryExpr>(ln, UnaryOp::BIT_NOT, parse_unary());
    return parse_power();
}

ExprPtr Parser::parse_power() {
    ExprPtr base = parse_await();
    if (match(TokenKind::DSTAR)) {
        uint32_t ln = peek().line;
        return make_expr<BinaryExpr>(ln, BinaryOp::POW, std::move(base), parse_unary());
    }
    return base;
}

ExprPtr Parser::parse_await() {
    if (match(TokenKind::KW_AWAIT)) {
        uint32_t ln = peek().line;
        return make_expr<AwaitExpr>(ln, parse_postfix());
    }
    return parse_postfix();
}

std::vector<CompClause> Parser::parse_comp_clauses() {
    std::vector<CompClause> clauses;
    while (check(TokenKind::KW_FOR) || (check(TokenKind::KW_ASYNC) && peek(1).kind == TokenKind::KW_FOR)) {
        match(TokenKind::KW_ASYNC);
        expect(TokenKind::KW_FOR, "expected 'for'");
        CompClause c;
        c.target = parse_target_list();
        expect(TokenKind::KW_IN, "expected 'in' in comprehension");
        c.iter = parse_or();
        while (match(TokenKind::KW_IF)) {
            c.ifs.push_back(parse_or());
        }
        clauses.push_back(std::move(c));
    }
    return clauses;
}

ExprPtr Parser::parse_postfix() {
    ExprPtr expr = parse_primary();
    while (true) {
        uint32_t ln = peek().line;
        if (match(TokenKind::LPAREN)) {
            std::vector<CallArg> args;
            std::vector<CallKwarg> kwargs;
            while (!check(TokenKind::RPAREN) && !check(TokenKind::END_OF_FILE)) {
                if (match(TokenKind::DSTAR)) {
                    kwargs.push_back(CallKwarg{"", parse_expr(), true});
                } else if (match(TokenKind::STAR)) {
                    args.push_back(CallArg{parse_expr(), true});
                } else if (check(TokenKind::IDENT) && peek(1).kind == TokenKind::ASSIGN) {
                    std::string k = advance().text;
                    advance();
                    kwargs.push_back(CallKwarg{std::move(k), parse_expr(), false});
                } else {
                    ExprPtr a = parse_named_expr();
                    // Generator expression as sole argument: `sum(x*x for x in range(10))`
                    if (check(TokenKind::KW_FOR)) {
                        auto clauses = parse_comp_clauses();
                        a = make_expr<GenExpr>(ln, std::move(a), std::move(clauses));
                    }
                    args.push_back(CallArg{std::move(a), false});
                }
                if (!match(TokenKind::COMMA)) break;
            }
            expect(TokenKind::RPAREN, "expected ')' after arguments");
            expr = make_expr<CallExpr>(ln, std::move(expr), std::move(args), std::move(kwargs));
        } else if (match(TokenKind::LBRACKET)) {
            ExprPtr first;
            if (!check(TokenKind::COLON)) first = parse_expr_or_tuple();
            if (match(TokenKind::COLON)) {
                ExprPtr stop, step;
                if (!check(TokenKind::COLON) && !check(TokenKind::RBRACKET)) stop = parse_expr();
                if (match(TokenKind::COLON)) {
                    if (!check(TokenKind::RBRACKET)) step = parse_expr();
                }
                expect(TokenKind::RBRACKET, "expected ']' after slice");
                expr = make_expr<SliceExpr>(ln, std::move(expr), std::move(first), std::move(stop), std::move(step));
            } else {
                expect(TokenKind::RBRACKET, "expected ']' after index");
                expr = make_expr<IndexExpr>(ln, std::move(expr), std::move(first));
            }
        } else if (match(TokenKind::DOT)) {
            std::string attr = expect(TokenKind::IDENT, "expected attribute name after '.'").text;
            expr = make_expr<AttrExpr>(ln, std::move(expr), std::move(attr));
        } else {
            break;
        }
    }
    return expr;
}

ExprPtr Parser::parse_fstring(const Token& tok) {
    FStringExpr fs;
    const std::string& s = tok.text;
    std::string lit;
    size_t i = 0;
    while (i < s.size()) {
        if (s[i] == '{') {
            if (i + 1 < s.size() && s[i + 1] == '{') {
                lit.push_back('{'); i += 2; continue;
            }
            if (!lit.empty()) {
                fs.parts.push_back(FStringPart{false, std::move(lit), nullptr, "", '\0'});
                lit.clear();
            }
            ++i;
            int depth = 1;
            size_t start = i;
            size_t colon_pos = std::string::npos;
            size_t bang_pos = std::string::npos;
            while (i < s.size() && depth > 0) {
                char ch = s[i];
                if (ch == '\'' || ch == '"') {
                    char iq = ch; ++i;
                    while (i < s.size()) {
                        if (s[i] == '\\' && i + 1 < s.size()) { i += 2; continue; }
                        if (s[i] == iq) { ++i; break; }
                        ++i;
                    }
                    continue;
                }
                if (ch == '{' || ch == '(' || ch == '[') ++depth;
                else if (ch == '}' || ch == ')' || ch == ']') {
                    --depth;
                    if (depth == 0 && ch == '}') break;
                } else if (depth == 1 && ch == '!' && bang_pos == std::string::npos && colon_pos == std::string::npos &&
                           i + 1 < s.size() && (s[i + 1] == 'r' || s[i + 1] == 's' || s[i + 1] == 'a') &&
                           (i + 2 >= s.size() || s[i + 2] == '}' || s[i + 2] == ':')) {
                    bang_pos = i;
                } else if (depth == 1 && ch == ':' && colon_pos == std::string::npos &&
                           (i + 1 >= s.size() || s[i + 1] != '=')) {
                    colon_pos = i;
                }
                ++i;
            }
            if (depth != 0) throw PyError("SyntaxError", "f-string: expecting '}'", tok.line);
            size_t expr_end = (bang_pos != std::string::npos) ? bang_pos : (colon_pos != std::string::npos ? colon_pos : i);
            std::string expr_src = s.substr(start, expr_end - start);
            char conv = (bang_pos != std::string::npos) ? s[bang_pos + 1] : '\0';
            std::string fmt_spec = (colon_pos != std::string::npos) ? s.substr(colon_pos + 1, i - colon_pos - 1) : "";
            ++i; // consume '}'

            // Support debug `f"{expr=}"` (PEP 498 / Python 3.8+)
            size_t trim_end = expr_src.find_last_not_of(" \t");
            if (trim_end != std::string::npos && expr_src[trim_end] == '=' &&
                (trim_end == 0 || (expr_src[trim_end - 1] != '=' && expr_src[trim_end - 1] != '!' &&
                                   expr_src[trim_end - 1] != '<' && expr_src[trim_end - 1] != '>'))) {
                fs.parts.push_back(FStringPart{false, expr_src, nullptr, "", '\0'});
                expr_src = expr_src.substr(0, trim_end);
                if (conv == '\0' && fmt_spec.empty()) conv = 'r';
            }

            Lexer sub_lex(expr_src);
            Parser sub_parser(sub_lex.tokenize());
            ExprPtr sub_expr = sub_parser.parse_single_expr();
            fs.parts.push_back(FStringPart{true, "", std::move(sub_expr), std::move(fmt_spec), conv});
        } else if (s[i] == '}' && i + 1 < s.size() && s[i + 1] == '}') {
            lit.push_back('}'); i += 2;
        } else {
            lit.push_back(s[i++]);
        }
    }
    if (!lit.empty()) {
        fs.parts.push_back(FStringPart{false, std::move(lit), nullptr, "", '\0'});
    }
    return make_expr<FStringExpr>(tok.line, std::move(fs));
}

ExprPtr Parser::parse_primary() {
    const Token& tok = peek();
    uint32_t ln = tok.line;

    if (match(TokenKind::INT)) return make_expr<IntLitExpr>(ln, tok.int_val);
    if (match(TokenKind::FLOAT)) return make_expr<FloatLitExpr>(ln, tok.float_val);
    if (match(TokenKind::IMAG)) return make_expr<ImagLitExpr>(ln, tok.float_val);
    if (match(TokenKind::KW_TRUE)) return make_expr<BoolLitExpr>(ln, true);
    if (match(TokenKind::KW_FALSE)) return make_expr<BoolLitExpr>(ln, false);
    if (match(TokenKind::KW_NONE)) return make_expr<NoneLitExpr>(ln);
    if (match(TokenKind::ELLIPSIS)) return make_expr<EllipsisExpr>(ln);
    if (match(TokenKind::BYTES)) {
        std::string val = tok.text;
        while (check(TokenKind::BYTES)) val += advance().text;
        return make_expr<BytesLitExpr>(ln, std::move(val));
    }
    if (check(TokenKind::STRING) || check(TokenKind::FSTRING)) {
        ExprPtr first = (peek().kind == TokenKind::FSTRING)
                            ? parse_fstring(advance())
                            : make_expr<StringLitExpr>(ln, advance().text);
        while (check(TokenKind::STRING) || check(TokenKind::FSTRING)) {
            ExprPtr next = (peek().kind == TokenKind::FSTRING)
                               ? parse_fstring(advance())
                               : make_expr<StringLitExpr>(peek().line, advance().text);
            first = make_expr<BinaryExpr>(ln, BinaryOp::ADD, std::move(first), std::move(next));
        }
        return first;
    }
    if (match(TokenKind::IDENT)) return make_expr<VarExpr>(ln, tok.text);

    if (match(TokenKind::LPAREN)) {
        if (match(TokenKind::RPAREN)) return make_expr<TupleExpr>(ln, std::vector<ExprPtr>{});
        ExprPtr first = match(TokenKind::STAR) ? make_expr<StarredExpr>(ln, parse_expr()) : parse_named_expr();
        if (check(TokenKind::KW_FOR)) {
            auto clauses = parse_comp_clauses();
            expect(TokenKind::RPAREN, "expected ')' after generator expression");
            return make_expr<GenExpr>(ln, std::move(first), std::move(clauses));
        }
        if (match(TokenKind::COMMA)) {
            std::vector<ExprPtr> elems;
            elems.push_back(std::move(first));
            while (!check(TokenKind::RPAREN) && !check(TokenKind::END_OF_FILE)) {
                elems.push_back(match(TokenKind::STAR) ? make_expr<StarredExpr>(peek().line, parse_expr()) : parse_named_expr());
                if (!match(TokenKind::COMMA)) break;
            }
            expect(TokenKind::RPAREN, "expected ')'");
            return make_expr<TupleExpr>(ln, std::move(elems));
        }
        expect(TokenKind::RPAREN, "expected ')'");
        return first;
    }

    if (match(TokenKind::LBRACKET)) {
        if (match(TokenKind::RBRACKET)) return make_expr<ListExpr>(ln, std::vector<ExprPtr>{});
        ExprPtr first = match(TokenKind::STAR) ? make_expr<StarredExpr>(ln, parse_expr()) : parse_named_expr();
        if (check(TokenKind::KW_FOR)) {
            auto clauses = parse_comp_clauses();
            expect(TokenKind::RBRACKET, "expected ']' after list comprehension");
            return make_expr<ListCompExpr>(ln, std::move(first), std::move(clauses));
        }
        std::vector<ExprPtr> elems;
        elems.push_back(std::move(first));
        while (match(TokenKind::COMMA)) {
            if (check(TokenKind::RBRACKET)) break;
            elems.push_back(match(TokenKind::STAR) ? make_expr<StarredExpr>(peek().line, parse_expr()) : parse_named_expr());
        }
        expect(TokenKind::RBRACKET, "expected ']'");
        return make_expr<ListExpr>(ln, std::move(elems));
    }

    if (match(TokenKind::LBRACE)) {
        if (match(TokenKind::RBRACE)) {
            return make_expr<DictExpr>(ln, std::vector<std::pair<ExprPtr, ExprPtr>>{});
        }
        // Set literal starting with `*iterable`: `{*a, 1, 2}`
        if (match(TokenKind::STAR)) {
            std::vector<ExprPtr> elems;
            elems.push_back(make_expr<StarredExpr>(ln, parse_expr()));
            while (match(TokenKind::COMMA)) {
                if (check(TokenKind::RBRACE)) break;
                elems.push_back(match(TokenKind::STAR) ? make_expr<StarredExpr>(peek().line, parse_expr()) : parse_expr());
            }
            expect(TokenKind::RBRACE, "expected '}'");
            return make_expr<SetExpr>(ln, std::move(elems));
        }
        // Dict unpacking `**d`
        if (match(TokenKind::DSTAR)) {
            std::vector<std::pair<ExprPtr, ExprPtr>> entries;
            entries.emplace_back(nullptr, parse_expr());
            while (match(TokenKind::COMMA)) {
                if (check(TokenKind::RBRACE)) break;
                if (match(TokenKind::DSTAR)) {
                    entries.emplace_back(nullptr, parse_expr());
                } else {
                    ExprPtr k = parse_expr();
                    expect(TokenKind::COLON, "expected ':' in dict literal");
                    entries.emplace_back(std::move(k), parse_expr());
                }
            }
            expect(TokenKind::RBRACE, "expected '}'");
            return make_expr<DictExpr>(ln, std::move(entries));
        }
        ExprPtr first = parse_expr();
        if (match(TokenKind::COLON)) {
            ExprPtr val = parse_expr();
            if (check(TokenKind::KW_FOR)) {
                auto clauses = parse_comp_clauses();
                expect(TokenKind::RBRACE, "expected '}' after dict comprehension");
                return make_expr<DictCompExpr>(ln, std::move(first), std::move(val), std::move(clauses));
            }
            std::vector<std::pair<ExprPtr, ExprPtr>> entries;
            entries.emplace_back(std::move(first), std::move(val));
            while (match(TokenKind::COMMA)) {
                if (check(TokenKind::RBRACE)) break;
                if (match(TokenKind::DSTAR)) {
                    entries.emplace_back(nullptr, parse_expr());
                } else {
                    ExprPtr k = parse_expr();
                    expect(TokenKind::COLON, "expected ':' in dict literal");
                    entries.emplace_back(std::move(k), parse_expr());
                }
            }
            expect(TokenKind::RBRACE, "expected '}'");
            return make_expr<DictExpr>(ln, std::move(entries));
        }
        // Set comprehension `{x for x in ...}`
        if (check(TokenKind::KW_FOR)) {
            auto clauses = parse_comp_clauses();
            expect(TokenKind::RBRACE, "expected '}' after set comprehension");
            return make_expr<SetCompExpr>(ln, std::move(first), std::move(clauses));
        }
        // Set literal `{1, 2, 3}` (supports starred unpacking `{1, *s, 2}`)
        std::vector<ExprPtr> elems;
        elems.push_back(std::move(first));
        while (match(TokenKind::COMMA)) {
            if (check(TokenKind::RBRACE)) break;
            elems.push_back(match(TokenKind::STAR) ? make_expr<StarredExpr>(peek().line, parse_expr()) : parse_expr());
        }
        expect(TokenKind::RBRACE, "expected '}'");
        return make_expr<SetExpr>(ln, std::move(elems));
    }

    throw PyError("SyntaxError", "unexpected token '" + tok.text + "'", ln);
}

} // namespace pysafe
