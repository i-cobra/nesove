#include "lexer.hpp"
#include <cctype>
#include <unordered_map>

namespace nesove {

namespace {

const std::unordered_map<std::string, TokenKind> kKeywords = {
    {"use",      TokenKind::KwUse},
    {"func",     TokenKind::KwFunc},
    {"portable", TokenKind::KwPortable},
    {"extern",   TokenKind::KwExtern},
    {"entry",    TokenKind::KwEntry},
    {"data",     TokenKind::KwData},
    {"class",    TokenKind::KwClass},
    {"val",      TokenKind::KwVal},
    {"var",      TokenKind::KwVar},
    {"return",   TokenKind::KwReturn},
    {"if",       TokenKind::KwIf},
    {"else",     TokenKind::KwElse},
    {"while",    TokenKind::KwWhile},
    {"repeat",   TokenKind::KwRepeat},
    {"as",       TokenKind::KwAs},
    {"break",    TokenKind::KwBreak},
    {"continue", TokenKind::KwContinue},
    {"memory",   TokenKind::KwMemory},
    {"ref",      TokenKind::KwRef},
    {"true",     TokenKind::KwTrue},
    {"false",    TokenKind::KwFalse},
    {"void",     TokenKind::KwVoid},
};

} // namespace

LexResult lex(const std::string& src) {
    LexResult res;
    size_t i = 0;
    int line = 1;
    int col = 1;

    // Skip optional UTF-8 BOM
    if (src.size() >= 3 &&
        static_cast<unsigned char>(src[0]) == 0xEF &&
        static_cast<unsigned char>(src[1]) == 0xBB &&
        static_cast<unsigned char>(src[2]) == 0xBF) {
        i = 3;
    }

    auto peek = [&](size_t offset = 0) -> char {
        return (i + offset < src.size()) ? src[i + offset] : '\0';
    };
    auto advance = [&]() -> char {
        char c = src[i++];
        if (c == '\n') { line++; col = 1; }
        else { col++; }
        return c;
    };

    while (i < src.size()) {
        char c = peek();

        // Skip spaces, tabs, carriage returns
        if (c == ' ' || c == '\t' || c == '\r') {
            advance();
            continue;
        }

        // Newline
        if (c == '\n') {
            SourceLoc loc{line, col};
            advance();
            if (!res.tokens.empty() && res.tokens.back().kind != TokenKind::Newline) {
                res.tokens.push_back({TokenKind::Newline, "\n", loc});
            }
            continue;
        }

        // Line comment
        if (c == '/' && peek(1) == '/') {
            while (i < src.size() && peek() != '\n') advance();
            continue;
        }

        // Block comment
        if (c == '/' && peek(1) == '*') {
            SourceLoc loc{line, col};
            advance(); advance();
            bool closed = false;
            while (i < src.size()) {
                if (peek() == '*' && peek(1) == '/') {
                    advance(); advance();
                    closed = true;
                    break;
                }
                advance();
            }
            if (!closed) {
                res.errors.push_back("Line " + std::to_string(loc.line) + ":" + std::to_string(loc.col) + ": unterminated block comment");
            }
            continue;
        }

        SourceLoc loc{line, col};

        // String literal
        if (c == '"') {
            advance();
            std::string val;
            bool closed = false;
            while (i < src.size()) {
                char sc = advance();
                if (sc == '"') {
                    closed = true;
                    break;
                }
                if (sc == '\\' && i < src.size()) {
                    char esc = advance();
                    switch (esc) {
                        case 'n': val.push_back('\n'); break;
                        case 't': val.push_back('\t'); break;
                        case 'r': val.push_back('\r'); break;
                        case '"': val.push_back('"'); break;
                        case '\\': val.push_back('\\'); break;
                        default: val.push_back('\\'); val.push_back(esc); break;
                    }
                } else {
                    val.push_back(sc);
                }
            }
            if (!closed) {
                res.errors.push_back("Line " + std::to_string(loc.line) + ":" + std::to_string(loc.col) + ": unterminated string literal");
            }
            res.tokens.push_back({TokenKind::StringLit, val, loc});
            continue;
        }

        // Number literal
        if (std::isdigit(static_cast<unsigned char>(c))) {
            std::string num;
            bool is_float = false;
            while (i < src.size() && std::isdigit(static_cast<unsigned char>(peek()))) {
                num.push_back(advance());
            }
            if (peek() == '.' && std::isdigit(static_cast<unsigned char>(peek(1)))) {
                is_float = true;
                num.push_back(advance());
                while (i < src.size() && std::isdigit(static_cast<unsigned char>(peek()))) {
                    num.push_back(advance());
                }
            }
            res.tokens.push_back({is_float ? TokenKind::FloatLit : TokenKind::IntLit, num, loc});
            continue;
        }

        // Identifier or keyword
        if (std::isalpha(static_cast<unsigned char>(c)) || c == '_') {
            std::string id;
            while (i < src.size() && (std::isalnum(static_cast<unsigned char>(peek())) || peek() == '_')) {
                id.push_back(advance());
            }
            auto it = kKeywords.find(id);
            if (it != kKeywords.end()) {
                res.tokens.push_back({it->second, id, loc});
            } else {
                res.tokens.push_back({TokenKind::Ident, id, loc});
            }
            continue;
        }

        // Two-character operators
        char c2 = peek(1);
        auto push2 = [&](TokenKind k, const char* s) {
            advance(); advance();
            res.tokens.push_back({k, s, loc});
        };
        if (c == ':' && c2 == '=') { push2(TokenKind::ColonEq, ":="); continue; }
        if (c == '+' && c2 == '=') { push2(TokenKind::PlusEq, "+="); continue; }
        if (c == '-' && c2 == '=') { push2(TokenKind::MinusEq, "-="); continue; }
        if (c == '*' && c2 == '=') { push2(TokenKind::StarEq, "*="); continue; }
        if (c == '/' && c2 == '=') { push2(TokenKind::SlashEq, "/="); continue; }
        if (c == '%' && c2 == '=') { push2(TokenKind::PercentEq, "%="); continue; }
        if (c == '=' && c2 == '=') { push2(TokenKind::EqEq, "=="); continue; }
        if (c == '!' && c2 == '=') { push2(TokenKind::BangEq, "!="); continue; }
        if (c == '<' && c2 == '=') { push2(TokenKind::LtEq, "<="); continue; }
        if (c == '>' && c2 == '=') { push2(TokenKind::GtEq, ">="); continue; }
        if (c == '&' && c2 == '&') { push2(TokenKind::AmpAmp, "&&"); continue; }
        if (c == '|' && c2 == '|') { push2(TokenKind::PipePipe, "||"); continue; }

        // Single-character tokens
        advance();
        switch (c) {
            case '+': res.tokens.push_back({TokenKind::Plus, "+", loc}); break;
            case '-': res.tokens.push_back({TokenKind::Minus, "-", loc}); break;
            case '*': res.tokens.push_back({TokenKind::Star, "*", loc}); break;
            case '/': res.tokens.push_back({TokenKind::Slash, "/", loc}); break;
            case '%': res.tokens.push_back({TokenKind::Percent, "%", loc}); break;
            case '<': res.tokens.push_back({TokenKind::Lt, "<", loc}); break;
            case '>': res.tokens.push_back({TokenKind::Gt, ">", loc}); break;
            case '!': res.tokens.push_back({TokenKind::Bang, "!", loc}); break;
            case '=': res.tokens.push_back({TokenKind::Eq, "=", loc}); break;
            case '(': res.tokens.push_back({TokenKind::LParen, "(", loc}); break;
            case ')': res.tokens.push_back({TokenKind::RParen, ")", loc}); break;
            case '{': res.tokens.push_back({TokenKind::LBrace, "{", loc}); break;
            case '}': res.tokens.push_back({TokenKind::RBrace, "}", loc}); break;
            case '[': res.tokens.push_back({TokenKind::LBracket, "[", loc}); break;
            case ']': res.tokens.push_back({TokenKind::RBracket, "]", loc}); break;
            case ',': res.tokens.push_back({TokenKind::Comma, ",", loc}); break;
            case ':': res.tokens.push_back({TokenKind::Colon, ":", loc}); break;
            case ';': res.tokens.push_back({TokenKind::Semicolon, ";", loc}); break;
            case '.': res.tokens.push_back({TokenKind::Dot, ".", loc}); break;
            default:
                res.errors.push_back("Line " + std::to_string(loc.line) + ":" + std::to_string(loc.col) +
                                     ": unexpected character '" + std::string(1, c) + "'");
                break;
        }
    }

    res.tokens.push_back({TokenKind::Eof, "", {line, col}});
    return res;
}

} // namespace nesove
