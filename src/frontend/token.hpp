#pragma once

#include <string>
#include <cstdint>

namespace nesove {

enum class TokenKind {
    // End / Invalid
    Eof,
    Invalid,
    Newline,

    // Literals & Identifiers
    Ident,
    IntLit,
    FloatLit,
    StringLit,
    InterpStringStart, // unused directly; we lex raw strings and parse interpolation in parser

    // Keywords
    KwUse,
    KwFunc,
    KwPortable,
    KwExtern,
    KwEntry,
    KwData,
    KwClass,
    KwVal,
    KwVar,
    KwReturn,
    KwIf,
    KwElse,
    KwWhile,
    KwRepeat,
    KwAs,
    KwBreak,
    KwContinue,
    KwMemory,
    KwRef,
    KwTrue,
    KwFalse,
    KwVoid,

    // Operators
    ColonEq,     // :=
    PlusEq,      // +=
    MinusEq,     // -=
    StarEq,      // *=
    SlashEq,     // /=
    PercentEq,   // %=
    EqEq,        // ==
    BangEq,      // !=
    LtEq,        // <=
    GtEq,        // >=
    AmpAmp,      // &&
    PipePipe,    // ||
    Plus,        // +
    Minus,       // -
    Star,        // *
    Slash,       // /
    Percent,     // %
    Lt,          // <
    Gt,          // >
    Bang,        // !
    Eq,          // =

    // Delimiters
    LParen,      // (
    RParen,      // )
    LBrace,      // {
    RBrace,      // }
    LBracket,    // [
    RBracket,    // ]
    Comma,       // ,
    Colon,       // :
    Semicolon,   // ;
    Dot,         // .
};

struct SourceLoc {
    int line = 1;
    int col = 1;
};

struct Token {
    TokenKind kind = TokenKind::Eof;
    std::string text;
    SourceLoc loc;
};

inline const char* token_kind_name(TokenKind k) {
    switch (k) {
        case TokenKind::Eof: return "EOF";
        case TokenKind::Invalid: return "INVALID";
        case TokenKind::Newline: return "NEWLINE";
        case TokenKind::Ident: return "IDENT";
        case TokenKind::IntLit: return "INT";
        case TokenKind::FloatLit: return "FLOAT";
        case TokenKind::StringLit: return "STRING";
        case TokenKind::KwUse: return "use";
        case TokenKind::KwFunc: return "func";
        case TokenKind::KwPortable: return "portable";
        case TokenKind::KwExtern: return "extern";
        case TokenKind::KwEntry: return "entry";
        case TokenKind::KwData: return "data";
        case TokenKind::KwClass: return "class";
        case TokenKind::KwVal: return "val";
        case TokenKind::KwVar: return "var";
        case TokenKind::KwReturn: return "return";
        case TokenKind::KwIf: return "if";
        case TokenKind::KwElse: return "else";
        case TokenKind::KwWhile: return "while";
        case TokenKind::KwRepeat: return "repeat";
        case TokenKind::KwAs: return "as";
        case TokenKind::KwBreak: return "break";
        case TokenKind::KwContinue: return "continue";
        case TokenKind::KwMemory: return "memory";
        case TokenKind::KwRef: return "ref";
        case TokenKind::KwTrue: return "true";
        case TokenKind::KwFalse: return "false";
        case TokenKind::KwVoid: return "void";
        case TokenKind::ColonEq: return ":=";
        case TokenKind::PlusEq: return "+=";
        case TokenKind::MinusEq: return "-=";
        case TokenKind::StarEq: return "*=";
        case TokenKind::SlashEq: return "/=";
        case TokenKind::PercentEq: return "%=";
        case TokenKind::EqEq: return "==";
        case TokenKind::BangEq: return "!=";
        case TokenKind::LtEq: return "<=";
        case TokenKind::GtEq: return ">=";
        case TokenKind::AmpAmp: return "&&";
        case TokenKind::PipePipe: return "||";
        case TokenKind::Plus: return "+";
        case TokenKind::Minus: return "-";
        case TokenKind::Star: return "*";
        case TokenKind::Slash: return "/";
        case TokenKind::Percent: return "%";
        case TokenKind::Lt: return "<";
        case TokenKind::Gt: return ">";
        case TokenKind::Bang: return "!";
        case TokenKind::Eq: return "=";
        case TokenKind::LParen: return "(";
        case TokenKind::RParen: return ")";
        case TokenKind::LBrace: return "{";
        case TokenKind::RBrace: return "}";
        case TokenKind::LBracket: return "[";
        case TokenKind::RBracket: return "]";
        case TokenKind::Comma: return ",";
        case TokenKind::Colon: return ":";
        case TokenKind::Semicolon: return ";";
        case TokenKind::Dot: return ".";
        default: return "?";
    }
}

} // namespace nesove
