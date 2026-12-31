#pragma once

#include "common.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace pysafe {

enum class TokenKind {
    // Literals & identifiers
    IDENT,
    INT,
    FLOAT,
    IMAG,
    STRING,
    FSTRING,
    BYTES,

    // Keywords
    KW_DEF,
    KW_CLASS,
    KW_RETURN,
    KW_IF,
    KW_ELIF,
    KW_ELSE,
    KW_WHILE,
    KW_FOR,
    KW_IN,
    KW_NOT,
    KW_AND,
    KW_OR,
    KW_IS,
    KW_BREAK,
    KW_CONTINUE,
    KW_PASS,
    KW_TRUE,
    KW_FALSE,
    KW_NONE,
    KW_LAMBDA,
    KW_TRY,
    KW_EXCEPT,
    KW_FINALLY,
    KW_RAISE,
    KW_AS,
    KW_IMPORT,
    KW_FROM,
    KW_GLOBAL,
    KW_NONLOCAL,
    KW_ASSERT,
    KW_DEL,
    KW_WITH,
    KW_YIELD,
    KW_ASYNC,
    KW_AWAIT,

    // Operators
    PLUS,        // +
    MINUS,       // -
    STAR,        // *
    SLASH,       // /
    DSLASH,      // //
    PERCENT,     // %
    DSTAR,       // **
    AT,          // @
    AMP,         // &
    PIPE,        // |
    CARET,       // ^
    TILDE,       // ~
    LSHIFT,      // <<
    RSHIFT,      // >>

    EQ,          // ==
    NE,          // !=
    LT,          // <
    LE,          // <=
    GT,          // >
    GE,          // >=

    ASSIGN,      // =
    COLON_EQ,    // :=
    PLUS_EQ,     // +=
    MINUS_EQ,    // -=
    STAR_EQ,     // *=
    SLASH_EQ,    // /=
    DSLASH_EQ,   // //=
    PERCENT_EQ,  // %=
    DSTAR_EQ,    // **=
    AT_EQ,       // @=
    AMP_EQ,      // &=
    PIPE_EQ,     // |=
    CARET_EQ,    // ^=
    LSHIFT_EQ,   // <<=
    RSHIFT_EQ,   // >>=

    // Delimiters
    LPAREN,      // (
    RPAREN,      // )
    LBRACKET,    // [
    RBRACKET,    // ]
    LBRACE,      // {
    RBRACE,      // }
    COMMA,       // ,
    COLON,       // :
    DOT,         // .
    ELLIPSIS,    // ...
    SEMICOLON,   // ;
    ARROW,       // ->

    // Layout
    NEWLINE,
    INDENT,
    DEDENT,
    END_OF_FILE
};

struct Token {
    TokenKind kind = TokenKind::END_OF_FILE;
    std::string text;
    int64_t int_val = 0;
    double float_val = 0.0;
    uint32_t line = 1;
    uint32_t col = 1;
};

class Lexer {
public:
    explicit Lexer(std::string source);
    std::vector<Token> tokenize();

private:
    std::string src_;
    size_t pos_ = 0;
    uint32_t line_ = 1;
    uint32_t col_ = 1;
    int bracket_depth_ = 0;
    std::vector<int> indent_stack_{0};

    bool at_end() const noexcept { return pos_ >= src_.size(); }
    char peek(size_t offset = 0) const noexcept {
        return (pos_ + offset < src_.size()) ? src_[pos_ + offset] : '\0';
    }
    char advance() noexcept {
        char c = src_[pos_++];
        if (c == '\n') {
            ++line_;
            col_ = 1;
        } else {
            ++col_;
        }
        return c;
    }

    Token scan_number();
    Token scan_string(bool is_raw, bool is_fstring, bool is_bytes);
    Token scan_ident_or_keyword();
};

} // namespace pysafe
