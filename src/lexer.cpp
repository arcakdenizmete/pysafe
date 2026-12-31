#include "lexer.hpp"

#include <cctype>
#include <cstdlib>
#include <unordered_map>

namespace pysafe {

namespace {

const std::unordered_map<std::string, TokenKind>& keywords() {
    static const std::unordered_map<std::string, TokenKind> kw = {
        {"def", TokenKind::KW_DEF},
        {"class", TokenKind::KW_CLASS},
        {"return", TokenKind::KW_RETURN},
        {"if", TokenKind::KW_IF},
        {"elif", TokenKind::KW_ELIF},
        {"else", TokenKind::KW_ELSE},
        {"while", TokenKind::KW_WHILE},
        {"for", TokenKind::KW_FOR},
        {"in", TokenKind::KW_IN},
        {"not", TokenKind::KW_NOT},
        {"and", TokenKind::KW_AND},
        {"or", TokenKind::KW_OR},
        {"is", TokenKind::KW_IS},
        {"break", TokenKind::KW_BREAK},
        {"continue", TokenKind::KW_CONTINUE},
        {"pass", TokenKind::KW_PASS},
        {"True", TokenKind::KW_TRUE},
        {"False", TokenKind::KW_FALSE},
        {"None", TokenKind::KW_NONE},
        {"lambda", TokenKind::KW_LAMBDA},
        {"try", TokenKind::KW_TRY},
        {"except", TokenKind::KW_EXCEPT},
        {"finally", TokenKind::KW_FINALLY},
        {"raise", TokenKind::KW_RAISE},
        {"as", TokenKind::KW_AS},
        {"import", TokenKind::KW_IMPORT},
        {"from", TokenKind::KW_FROM},
        {"global", TokenKind::KW_GLOBAL},
        {"nonlocal", TokenKind::KW_NONLOCAL},
        {"assert", TokenKind::KW_ASSERT},
        {"del", TokenKind::KW_DEL},
        {"with", TokenKind::KW_WITH},
        {"yield", TokenKind::KW_YIELD},
        {"async", TokenKind::KW_ASYNC},
        {"await", TokenKind::KW_AWAIT},
    };
    return kw;
}

bool is_ident_start(char c) noexcept {
    unsigned char uc = static_cast<unsigned char>(c);
    return std::isalpha(uc) || c == '_' || uc >= 0x80;
}

bool is_ident_char(char c) noexcept {
    unsigned char uc = static_cast<unsigned char>(c);
    return std::isalnum(uc) || c == '_' || uc >= 0x80;
}

void append_utf8(std::string& out, uint32_t cp) {
    if (cp <= 0x7F) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FF) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0xFFFF) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0x10FFFF) {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

} // namespace

Lexer::Lexer(std::string source) : src_(std::move(source)) {
    // Strip UTF-8 BOM if present
    if (src_.size() >= 3 && static_cast<unsigned char>(src_[0]) == 0xEF &&
        static_cast<unsigned char>(src_[1]) == 0xBB && static_cast<unsigned char>(src_[2]) == 0xBF) {
        src_.erase(0, 3);
    }
}

Token Lexer::scan_number() {
    uint32_t start_line = line_;
    uint32_t start_col = col_;
    std::string raw;
    bool is_float = false;

    if (peek() == '0' && (peek(1) == 'x' || peek(1) == 'X' ||
                          peek(1) == 'b' || peek(1) == 'B' ||
                          peek(1) == 'o' || peek(1) == 'O')) {
        char base_ch = peek(1);
        int base = (base_ch == 'x' || base_ch == 'X') ? 16 :
                   (base_ch == 'b' || base_ch == 'B') ? 2 : 8;
        advance();
        advance();
        while (!at_end() && (std::isxdigit(static_cast<unsigned char>(peek())) || peek() == '_')) {
            char c = advance();
            if (c != '_') raw.push_back(c);
        }
        if (raw.empty()) throw PyError("SyntaxError", "invalid numeric literal", start_line);
        Token t;
        t.kind = TokenKind::INT;
        t.text = raw;
        try {
            t.int_val = std::stoll(raw, nullptr, base);
        } catch (...) {
            t.kind = TokenKind::FLOAT;
            t.float_val = static_cast<double>(std::stoull(raw, nullptr, base));
        }
        t.line = start_line;
        t.col = start_col;
        return t;
    }

    while (!at_end() && (std::isdigit(static_cast<unsigned char>(peek())) || peek() == '_')) {
        char c = advance();
        if (c != '_') raw.push_back(c);
    }

    if (peek() == '.' && peek(1) != '.') {
        is_float = true;
        raw.push_back(advance());
        while (!at_end() && (std::isdigit(static_cast<unsigned char>(peek())) || peek() == '_')) {
            char c = advance();
            if (c != '_') raw.push_back(c);
        }
    }

    if (peek() == 'e' || peek() == 'E') {
        is_float = true;
        raw.push_back(advance());
        if (peek() == '+' || peek() == '-') raw.push_back(advance());
        while (!at_end() && (std::isdigit(static_cast<unsigned char>(peek())) || peek() == '_')) {
            char c = advance();
            if (c != '_') raw.push_back(c);
        }
    }
    bool is_imag = false;
    if (peek() == 'j' || peek() == 'J') {
        advance();
        is_imag = true;
    }

    Token t;
    t.text = raw;
    t.line = start_line;
    t.col = start_col;
    if (is_imag) {
        t.kind = TokenKind::IMAG;
        t.float_val = std::stod(raw);
    } else if (is_float) {
        t.kind = TokenKind::FLOAT;
        t.float_val = std::stod(raw);
    } else {
        t.kind = TokenKind::INT;
        try {
            t.int_val = std::stoll(raw);
        } catch (...) {
            t.kind = TokenKind::FLOAT;
            t.float_val = std::stod(raw);
        }
    }
    return t;
}

Token Lexer::scan_string(bool is_raw, bool is_fstring, bool is_bytes) {
    uint32_t start_line = line_;
    uint32_t start_col = col_;
    char quote = advance();
    bool triple = false;
    if (peek() == quote && peek(1) == quote) {
        triple = true;
        advance();
        advance();
    }

    std::string out;
    int fexpr_depth = 0;
    while (!at_end()) {
        if (fexpr_depth == 0) {
            if (triple) {
                if (peek() == quote && peek(1) == quote && peek(2) == quote) {
                    advance(); advance(); advance();
                    Token t;
                    t.kind = is_bytes ? TokenKind::BYTES : (is_fstring ? TokenKind::FSTRING : TokenKind::STRING);
                    t.text = std::move(out);
                    t.line = start_line;
                    t.col = start_col;
                    return t;
                }
            } else {
                if (peek() == quote) {
                    advance();
                    Token t;
                    t.kind = is_bytes ? TokenKind::BYTES : (is_fstring ? TokenKind::FSTRING : TokenKind::STRING);
                    t.text = std::move(out);
                    t.line = start_line;
                    t.col = start_col;
                    return t;
                }
                if (peek() == '\n') {
                    throw PyError("SyntaxError", "unterminated string literal", start_line);
                }
            }
        }

        char c = advance();
        if (is_fstring) {
            if (c == '{') {
                if (fexpr_depth == 0 && peek() == '{') {
                    out.push_back('{');
                    out.push_back(advance());
                    continue;
                }
                ++fexpr_depth;
                out.push_back(c);
                continue;
            }
            if (c == '}') {
                if (fexpr_depth == 0 && peek() == '}') {
                    out.push_back('}');
                    out.push_back(advance());
                    continue;
                }
                if (fexpr_depth > 0) --fexpr_depth;
                out.push_back(c);
                continue;
            }
            if (fexpr_depth > 0) {
                // PEP 701: preserve inner string literals verbatim inside f-string `{...}`
                if (c == '\'' || c == '"') {
                    char iq = c;
                    out.push_back(c);
                    while (!at_end()) {
                        char ic = advance();
                        out.push_back(ic);
                        if (ic == '\\' && !at_end()) out.push_back(advance());
                        else if (ic == iq) break;
                    }
                    continue;
                }
                out.push_back(c);
                continue;
            }
        }
        if (c == '\\' && !at_end()) {
            if (is_raw) {
                out.push_back(c);
                out.push_back(advance());
                continue;
            }
            char esc = advance();
            if (esc >= '0' && esc <= '7') {
                int val = esc - '0';
                for (int k = 0; k < 2 && !at_end() && peek() >= '0' && peek() <= '7'; ++k) {
                    val = val * 8 + (advance() - '0');
                }
                out.push_back(static_cast<char>(val & 0xFF));
                continue;
            }
            switch (esc) {
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'a': out.push_back('\a'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'v': out.push_back('\v'); break;
                case '\\': out.push_back('\\'); break;
                case '\'': out.push_back('\''); break;
                case '"': out.push_back('"'); break;
                case '\n': break;
                case '\r': if (peek() == '\n') advance(); break;
                case 'x': {
                    if (pos_ + 2 <= src_.size()) {
                        std::string hx = src_.substr(pos_, 2);
                        advance(); advance();
                        out.push_back(static_cast<char>(std::stoul(hx, nullptr, 16)));
                    }
                    break;
                }
                case 'u': {
                    if (pos_ + 4 <= src_.size()) {
                        std::string hx = src_.substr(pos_, 4);
                        for (int k = 0; k < 4; ++k) advance();
                        append_utf8(out, static_cast<uint32_t>(std::stoul(hx, nullptr, 16)));
                    }
                    break;
                }
                case 'U': {
                    if (pos_ + 8 <= src_.size()) {
                        std::string hx = src_.substr(pos_, 8);
                        for (int k = 0; k < 8; ++k) advance();
                        append_utf8(out, static_cast<uint32_t>(std::stoul(hx, nullptr, 16)));
                    }
                    break;
                }
                default:
                    out.push_back('\\');
                    out.push_back(esc);
                    break;
            }
        } else {
            out.push_back(c);
        }
    }
    throw PyError("SyntaxError", "unterminated string literal", start_line);
}

Token Lexer::scan_ident_or_keyword() {
    uint32_t start_line = line_;
    uint32_t start_col = col_;
    std::string ident;
    while (!at_end() && is_ident_char(peek())) {
        ident.push_back(advance());
    }
    Token t;
    t.line = start_line;
    t.col = start_col;
    const auto& kw = keywords();
    auto it = kw.find(ident);
    if (it != kw.end()) {
        t.kind = it->second;
    } else {
        t.kind = TokenKind::IDENT;
    }
    t.text = std::move(ident);
    return t;
}

std::vector<Token> Lexer::tokenize() {
    std::vector<Token> tokens;
    bool at_line_start = true;

    while (!at_end()) {
        if (at_line_start && bracket_depth_ == 0) {
            int indent = 0;
            size_t scan = pos_;
            while (scan < src_.size() && (src_[scan] == ' ' || src_[scan] == '\t')) {
                indent += (src_[scan] == '\t') ? 8 - (indent % 8) : 1;
                ++scan;
            }
            if (scan >= src_.size()) { pos_ = scan; break; }
            if (src_[scan] == '\n' || src_[scan] == '\r') {
                while (pos_ < scan) advance();
                if (peek() == '\r') advance();
                if (peek() == '\n') advance();
                continue;
            }
            if (src_[scan] == '#') {
                while (!at_end() && peek() != '\n') advance();
                if (!at_end() && peek() == '\n') advance();
                continue;
            }

            while (pos_ < scan) advance();
            at_line_start = false;

            int cur = indent_stack_.back();
            if (indent > cur) {
                indent_stack_.push_back(indent);
                tokens.push_back(Token{TokenKind::INDENT, "", 0, 0.0, line_, col_});
            } else if (indent < cur) {
                while (indent_stack_.size() > 1 && indent_stack_.back() > indent) {
                    indent_stack_.pop_back();
                    tokens.push_back(Token{TokenKind::DEDENT, "", 0, 0.0, line_, col_});
                }
                if (indent_stack_.back() != indent) {
                    throw PyError("IndentationError", "unindent does not match any outer indentation level", line_);
                }
            }
        }

        while (!at_end() && (peek() == ' ' || peek() == '\t' || peek() == '\r')) advance();
        if (at_end()) break;

        char c = peek();

        if (c == '\\' && (peek(1) == '\n' || (peek(1) == '\r' && peek(2) == '\n'))) {
            advance();
            if (peek() == '\r') advance();
            if (peek() == '\n') advance();
            continue;
        }

        if (c == '#') {
            while (!at_end() && peek() != '\n') advance();
            continue;
        }

        if (c == '\n') {
            uint32_t ln = line_, cl = col_;
            advance();
            if (bracket_depth_ == 0) {
                if (!tokens.empty() && tokens.back().kind != TokenKind::NEWLINE &&
                    tokens.back().kind != TokenKind::INDENT && tokens.back().kind != TokenKind::DEDENT) {
                    tokens.push_back(Token{TokenKind::NEWLINE, "\\n", 0, 0.0, ln, cl});
                }
                at_line_start = true;
            }
            continue;
        }

        // String prefixes: r, f, b, u, rf, fr, rb, br
        auto is_str_prefix = [](char ch) {
            char lo = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            return lo == 'r' || lo == 'f' || lo == 'b' || lo == 'u';
        };
        if (is_str_prefix(c) && (peek(1) == '"' || peek(1) == '\'')) {
            char lo = static_cast<char>(std::tolower(static_cast<unsigned char>(advance())));
            tokens.push_back(scan_string(lo == 'r', lo == 'f', lo == 'b'));
            continue;
        }
        if (is_str_prefix(c) && is_str_prefix(peek(1)) && (peek(2) == '"' || peek(2) == '\'')) {
            char lo1 = static_cast<char>(std::tolower(static_cast<unsigned char>(advance())));
            char lo2 = static_cast<char>(std::tolower(static_cast<unsigned char>(advance())));
            bool is_r = (lo1 == 'r' || lo2 == 'r');
            bool is_f = (lo1 == 'f' || lo2 == 'f');
            bool is_b = (lo1 == 'b' || lo2 == 'b');
            tokens.push_back(scan_string(is_r, is_f, is_b));
            continue;
        }

        if (c == '"' || c == '\'') {
            tokens.push_back(scan_string(false, false, false));
            continue;
        }

        if (std::isdigit(static_cast<unsigned char>(c)) ||
            (c == '.' && std::isdigit(static_cast<unsigned char>(peek(1))))) {
            tokens.push_back(scan_number());
            continue;
        }

        if (is_ident_start(c)) {
            tokens.push_back(scan_ident_or_keyword());
            continue;
        }

        uint32_t ln = line_, cl = col_;
        auto emit = [&](TokenKind k, std::string txt) {
            tokens.push_back(Token{k, std::move(txt), 0, 0.0, ln, cl});
        };

        advance();
        switch (c) {
            case '(': ++bracket_depth_; emit(TokenKind::LPAREN, "("); break;
            case ')': if (bracket_depth_ > 0) --bracket_depth_; emit(TokenKind::RPAREN, ")"); break;
            case '[': ++bracket_depth_; emit(TokenKind::LBRACKET, "["); break;
            case ']': if (bracket_depth_ > 0) --bracket_depth_; emit(TokenKind::RBRACKET, "]"); break;
            case '{': ++bracket_depth_; emit(TokenKind::LBRACE, "{"); break;
            case '}': if (bracket_depth_ > 0) --bracket_depth_; emit(TokenKind::RBRACE, "}"); break;
            case ',': emit(TokenKind::COMMA, ","); break;
            case ';': emit(TokenKind::SEMICOLON, ";"); break;
            case '~': emit(TokenKind::TILDE, "~"); break;
            case '.':
                if (peek() == '.' && peek(1) == '.') { advance(); advance(); emit(TokenKind::ELLIPSIS, "..."); }
                else emit(TokenKind::DOT, ".");
                break;
            case ':':
                if (peek() == '=') { advance(); emit(TokenKind::COLON_EQ, ":="); }
                else emit(TokenKind::COLON, ":");
                break;
            case '@':
                if (peek() == '=') { advance(); emit(TokenKind::AT_EQ, "@="); }
                else emit(TokenKind::AT, "@");
                break;
            case '+':
                if (peek() == '=') { advance(); emit(TokenKind::PLUS_EQ, "+="); }
                else emit(TokenKind::PLUS, "+");
                break;
            case '-':
                if (peek() == '=') { advance(); emit(TokenKind::MINUS_EQ, "-="); }
                else if (peek() == '>') { advance(); emit(TokenKind::ARROW, "->"); }
                else emit(TokenKind::MINUS, "-");
                break;
            case '*':
                if (peek() == '*') {
                    advance();
                    if (peek() == '=') { advance(); emit(TokenKind::DSTAR_EQ, "**="); }
                    else emit(TokenKind::DSTAR, "**");
                } else if (peek() == '=') { advance(); emit(TokenKind::STAR_EQ, "*="); }
                else emit(TokenKind::STAR, "*");
                break;
            case '/':
                if (peek() == '/') {
                    advance();
                    if (peek() == '=') { advance(); emit(TokenKind::DSLASH_EQ, "//="); }
                    else emit(TokenKind::DSLASH, "//");
                } else if (peek() == '=') { advance(); emit(TokenKind::SLASH_EQ, "/="); }
                else emit(TokenKind::SLASH, "/");
                break;
            case '%':
                if (peek() == '=') { advance(); emit(TokenKind::PERCENT_EQ, "%="); }
                else emit(TokenKind::PERCENT, "%");
                break;
            case '&':
                if (peek() == '=') { advance(); emit(TokenKind::AMP_EQ, "&="); }
                else emit(TokenKind::AMP, "&");
                break;
            case '|':
                if (peek() == '=') { advance(); emit(TokenKind::PIPE_EQ, "|="); }
                else emit(TokenKind::PIPE, "|");
                break;
            case '^':
                if (peek() == '=') { advance(); emit(TokenKind::CARET_EQ, "^="); }
                else emit(TokenKind::CARET, "^");
                break;
            case '=':
                if (peek() == '=') { advance(); emit(TokenKind::EQ, "=="); }
                else emit(TokenKind::ASSIGN, "=");
                break;
            case '!':
                if (peek() == '=') { advance(); emit(TokenKind::NE, "!="); }
                else throw PyError("SyntaxError", "unexpected character '!'", ln);
                break;
            case '<':
                if (peek() == '<') {
                    advance();
                    if (peek() == '=') { advance(); emit(TokenKind::LSHIFT_EQ, "<<="); }
                    else emit(TokenKind::LSHIFT, "<<");
                } else if (peek() == '=') { advance(); emit(TokenKind::LE, "<="); }
                else emit(TokenKind::LT, "<");
                break;
            case '>':
                if (peek() == '>') {
                    advance();
                    if (peek() == '=') { advance(); emit(TokenKind::RSHIFT_EQ, ">>="); }
                    else emit(TokenKind::RSHIFT, ">>");
                } else if (peek() == '=') { advance(); emit(TokenKind::GE, ">="); }
                else emit(TokenKind::GT, ">");
                break;
            default:
                throw PyError("SyntaxError", std::string("unexpected character: '") + c + "'", ln);
        }
    }

    if (!tokens.empty() && tokens.back().kind != TokenKind::NEWLINE &&
        tokens.back().kind != TokenKind::DEDENT) {
        tokens.push_back(Token{TokenKind::NEWLINE, "\\n", 0, 0.0, line_, col_});
    }
    while (indent_stack_.size() > 1) {
        indent_stack_.pop_back();
        tokens.push_back(Token{TokenKind::DEDENT, "", 0, 0.0, line_, col_});
    }
    tokens.push_back(Token{TokenKind::END_OF_FILE, "", 0, 0.0, line_, col_});
    return tokens;
}

} // namespace pysafe
