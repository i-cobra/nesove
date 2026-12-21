#pragma once

#include "token.hpp"
#include <memory>
#include <string>
#include <vector>
#include <optional>
#include <cstdint>

namespace nesove {

enum class TypeKind {
    Unknown,
    Void,
    Int8, Int16, Int32, Int64,
    UInt8, UInt16, UInt32, UInt64,
    Float32, Float64,
    Bool,
    String,
    Record,
    Pointer,
    Array,
};

struct Type {
    TypeKind kind = TypeKind::Unknown;
    std::string record_name;            // when kind == Record
    std::shared_ptr<Type> elem_type;    // when kind == Pointer or Array
    int array_len = -1;                 // when kind == Array (-1 if dynamic)

    bool is_signed_int() const {
        return kind == TypeKind::Int8 || kind == TypeKind::Int16 ||
               kind == TypeKind::Int32 || kind == TypeKind::Int64;
    }
    bool is_unsigned_int() const {
        return kind == TypeKind::UInt8 || kind == TypeKind::UInt16 ||
               kind == TypeKind::UInt32 || kind == TypeKind::UInt64;
    }
    bool is_int() const { return is_signed_int() || is_unsigned_int(); }
    bool is_float() const { return kind == TypeKind::Float32 || kind == TypeKind::Float64; }
    bool is_numeric() const { return is_int() || is_float(); }
    bool is_64bit_int() const { return kind == TypeKind::Int64 || kind == TypeKind::UInt64; }

    int bit_width() const {
        switch (kind) {
            case TypeKind::Int8: case TypeKind::UInt8: return 8;
            case TypeKind::Int16: case TypeKind::UInt16: return 16;
            case TypeKind::Int32: case TypeKind::UInt32: case TypeKind::Float32: return 32;
            case TypeKind::Int64: case TypeKind::UInt64: case TypeKind::Float64: return 64;
            default: return 0;
        }
    }

    std::string to_string() const {
        switch (kind) {
            case TypeKind::Unknown: return "<unknown>";
            case TypeKind::Void: return "void";
            case TypeKind::Int8: return "int8";
            case TypeKind::Int16: return "int16";
            case TypeKind::Int32: return "int32";
            case TypeKind::Int64: return "int64";
            case TypeKind::UInt8: return "uint8";
            case TypeKind::UInt16: return "uint16";
            case TypeKind::UInt32: return "uint32";
            case TypeKind::UInt64: return "uint64";
            case TypeKind::Float32: return "float32";
            case TypeKind::Float64: return "float64";
            case TypeKind::Bool: return "bool";
            case TypeKind::String: return "string";
            case TypeKind::Record: return record_name;
            case TypeKind::Pointer: return "ref " + (elem_type ? elem_type->to_string() : "?");
            case TypeKind::Array: return "[" + (elem_type ? elem_type->to_string() : "?") + "]";
        }
        return "?";
    }

    bool operator==(const Type& o) const {
        if (kind != o.kind) return false;
        if (kind == TypeKind::Record) return record_name == o.record_name;
        if (kind == TypeKind::Pointer || kind == TypeKind::Array) {
            if (!elem_type || !o.elem_type) return elem_type == o.elem_type;
            return *elem_type == *o.elem_type;
        }
        return true;
    }
    bool operator!=(const Type& o) const { return !(*this == o); }

    static Type make(TypeKind k) { Type t; t.kind = k; return t; }
    static Type make_record(std::string name) { Type t; t.kind = TypeKind::Record; t.record_name = std::move(name); return t; }
    static Type make_ptr(Type elem) {
        Type t; t.kind = TypeKind::Pointer;
        t.elem_type = std::make_shared<Type>(std::move(elem));
        return t;
    }
    static Type make_array(Type elem, int len = -1) {
        Type t; t.kind = TypeKind::Array;
        t.elem_type = std::make_shared<Type>(std::move(elem));
        t.array_len = len;
        return t;
    }
};

// --- Expressions ---
struct Expr {
    SourceLoc loc;
    Type inferred_type;
    virtual ~Expr() = default;
};
using ExprPtr = std::unique_ptr<Expr>;

struct IntLitExpr : Expr {
    int64_t value = 0;
};

struct FloatLitExpr : Expr {
    double value = 0.0;
};

struct BoolLitExpr : Expr {
    bool value = false;
};

struct StringLitExpr : Expr {
    std::string value;
};

struct InterpPart {
    bool is_expr = false;
    std::string text;
    ExprPtr expr;
};

struct InterpStringExpr : Expr {
    std::vector<InterpPart> parts;
};

struct IdentExpr : Expr {
    std::string name;
};

struct UnaryExpr : Expr {
    TokenKind op;
    ExprPtr operand;
};

struct BinaryExpr : Expr {
    TokenKind op;
    ExprPtr lhs;
    ExprPtr rhs;
};

struct CallExpr : Expr {
    std::string callee;
    std::vector<ExprPtr> args;
    bool is_record_ctor = false;
};

struct FieldAccessExpr : Expr {
    ExprPtr object;
    std::string field;
};

struct MethodCallExpr : Expr {
    ExprPtr object;
    std::string method;
    std::vector<ExprPtr> args;
    std::string receiver_class;
    std::string resolved_class;
};

struct RefExpr : Expr {
    std::string target_name;
};

struct ArrayLitExpr : Expr {
    std::vector<ExprPtr> elements;
};

struct IndexExpr : Expr {
    ExprPtr object;
    ExprPtr index;
};

// --- Statements ---
struct Stmt {
    SourceLoc loc;
    virtual ~Stmt() = default;
};
using StmtPtr = std::unique_ptr<Stmt>;

struct VarDeclStmt : Stmt {
    std::string name;
    bool is_mutable = false;
    std::optional<Type> declared_type;
    Type resolved_type;
    ExprPtr init;
};

struct AssignStmt : Stmt {
    std::string target;
    TokenKind op; // =, +=, -=, *=, /=, %=
    ExprPtr value;
    Type target_type;
};

struct FieldAssignStmt : Stmt {
    ExprPtr object;
    std::string field;
    TokenKind op;
    ExprPtr value;
    Type field_type;
};

struct IndexAssignStmt : Stmt {
    ExprPtr object;
    ExprPtr index;
    TokenKind op;
    ExprPtr value;
    Type elem_type;
};

struct BreakStmt : Stmt {};
struct ContinueStmt : Stmt {};

struct ReturnStmt : Stmt {
    ExprPtr value; // nullable for void
};

struct IfStmt : Stmt {
    ExprPtr condition;
    std::vector<StmtPtr> then_body;
    std::vector<StmtPtr> else_body;
};

struct RepeatStmt : Stmt {
    ExprPtr count;
    std::string iter_var;
    std::vector<StmtPtr> body;
};

struct WhileStmt : Stmt {
    ExprPtr condition;
    std::vector<StmtPtr> body;
};

struct MemoryBlockStmt : Stmt {
    std::vector<StmtPtr> body;
};

struct ExprStmt : Stmt {
    ExprPtr expr;
};

// --- Top-level declarations ---
struct UseDecl {
    std::vector<std::string> path;
    SourceLoc loc;
};

struct FieldDecl {
    Type type;
    std::string name;
    SourceLoc loc;
};

struct DataDecl {
    std::string name;
    bool is_class = false;
    std::string base_name;
    size_t own_field_offset = 0;
    std::vector<FieldDecl> fields;
    SourceLoc loc;
};

struct ParamDecl {
    Type type;
    std::string name;
    SourceLoc loc;
};

struct FuncDecl {
    bool is_portable = false;
    bool is_extern = false;
    bool is_method = false;
    std::string owner_class;
    std::string method_name;
    std::string extern_lib;
    std::string name;
    std::vector<ParamDecl> params;
    Type return_type = Type::make(TypeKind::Void);
    std::vector<StmtPtr> body;
    SourceLoc loc;
};

struct EntryDecl {
    std::vector<StmtPtr> body;
    SourceLoc loc;
};

struct Program {
    std::vector<UseDecl> uses;
    std::vector<DataDecl> records;
    std::vector<FuncDecl> functions;
    std::optional<EntryDecl> entry;
};

} // namespace nesove
