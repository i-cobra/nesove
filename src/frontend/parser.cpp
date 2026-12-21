#include "parser.hpp"
#include "lexer.hpp"
#include <cstdlib>

namespace nesove {

namespace {

Type parse_type_name(const std::string& name) {
    if (name == "void")    return Type::make(TypeKind::Void);
    if (name == "int8")    return Type::make(TypeKind::Int8);
    if (name == "int16")   return Type::make(TypeKind::Int16);
    if (name == "int32")   return Type::make(TypeKind::Int32);
    if (name == "int64")   return Type::make(TypeKind::Int64);
    if (name == "uint8")   return Type::make(TypeKind::UInt8);
    if (name == "uint16")  return Type::make(TypeKind::UInt16);
    if (name == "uint32")  return Type::make(TypeKind::UInt32);
    if (name == "uint64")  return Type::make(TypeKind::UInt64);
    if (name == "float32") return Type::make(TypeKind::Float32);
    if (name == "float64") return Type::make(TypeKind::Float64);
    if (name == "bool")    return Type::make(TypeKind::Bool);
    if (name == "string")  return Type::make(TypeKind::String);
    return Type::make_record(name);
}

class Parser {
public:
    explicit Parser(const std::vector<Token>& tokens) : tokens_(tokens) {}

    ParseResult parse_program() {
        ParseResult res;
        skip_separators();
        while (!at_end()) {
            if (check(TokenKind::KwUse)) {
                res.program.uses.push_back(parse_use());
            } else if (check(TokenKind::KwData)) {
                res.program.records.push_back(parse_data());
            } else if (check(TokenKind::KwClass)) {
                parse_class(res.program);
            } else if (check(TokenKind::KwPortable) || check(TokenKind::KwExtern) || check(TokenKind::KwFunc)) {
                res.program.functions.push_back(parse_func());
            } else if (check(TokenKind::KwEntry)) {
                if (res.program.entry.has_value()) {
                    error(peek().loc, "duplicate entry block");
                }
                res.program.entry = parse_entry();
            } else {
                error(peek().loc, "unexpected token '" + peek().text + "' at top level");
                advance();
            }
            skip_separators();
        }
        res.errors = std::move(errors_);
        return res;
    }

    ExprPtr parse_single_expr() {
        return parse_expr();
    }

    const std::vector<std::string>& errors() const { return errors_; }

private:
    const std::vector<Token>& tokens_;
    size_t pos_ = 0;
    std::vector<std::string> errors_;

    const Token& peek(size_t offset = 0) const {
        if (pos_ + offset >= tokens_.size()) return tokens_.back();
        return tokens_[pos_ + offset];
    }
    const Token& advance() {
        const Token& t = peek();
        if (pos_ < tokens_.size() - 1) pos_++;
        return t;
    }
    bool at_end() const { return peek().kind == TokenKind::Eof; }
    bool check(TokenKind k) const { return peek().kind == k; }
    bool match(TokenKind k) {
        if (check(k)) { advance(); return true; }
        return false;
    }
    void skip_newlines() {
        while (check(TokenKind::Newline)) advance();
    }
    void skip_separators() {
        while (check(TokenKind::Newline) || check(TokenKind::Semicolon)) advance();
    }
    void error(SourceLoc loc, const std::string& msg) {
        errors_.push_back("Line " + std::to_string(loc.line) + ":" + std::to_string(loc.col) + ": " + msg);
    }
    Token expect(TokenKind k, const std::string& what) {
        if (check(k)) return advance();
        error(peek().loc, "expected " + what + ", got '" + peek().text + "'");
        return peek();
    }

    Type parse_type() {
        if (check(TokenKind::KwVoid)) {
            advance();
            return Type::make(TypeKind::Void);
        }
        if (match(TokenKind::KwRef)) {
            return Type::make_ptr(parse_type());
        }
        if (match(TokenKind::LBracket)) {
            Type elem = parse_type();
            expect(TokenKind::RBracket, "']'");
            return Type::make_array(std::move(elem));
        }
        Token t = expect(TokenKind::Ident, "type name");
        return parse_type_name(t.text);
    }

    UseDecl parse_use() {
        UseDecl u;
        u.loc = advance().loc; // 'use'
        Token first = expect(TokenKind::Ident, "module name");
        u.path.push_back(first.text);
        while (match(TokenKind::Dot)) {
            Token part = expect(TokenKind::Ident, "module path segment");
            u.path.push_back(part.text);
        }
        return u;
    }

    DataDecl parse_data() {
        DataDecl d;
        d.loc = advance().loc; // 'data'
        d.name = expect(TokenKind::Ident, "record name").text;
        skip_newlines();
        expect(TokenKind::LBrace, "'{'");
        skip_separators();
        while (!at_end() && !check(TokenKind::RBrace)) {
            size_t start_pos = pos_;
            FieldDecl f;
            f.loc = peek().loc;
            f.type = parse_type();
            f.name = expect(TokenKind::Ident, "field name").text;
            d.fields.push_back(std::move(f));
            if (pos_ == start_pos) advance();
            skip_separators();
        }
        expect(TokenKind::RBrace, "'}'");
        return d;
    }

    void parse_class(Program& prog) {
        DataDecl d;
        d.is_class = true;
        d.loc = advance().loc; // 'class'
        d.name = expect(TokenKind::Ident, "class name").text;
        if (match(TokenKind::Colon)) {
            d.base_name = expect(TokenKind::Ident, "base class name").text;
        }
        skip_newlines();
        expect(TokenKind::LBrace, "'{'");
        skip_separators();
        while (!at_end() && !check(TokenKind::RBrace)) {
            size_t start_pos = pos_;
            if (check(TokenKind::KwPortable) || check(TokenKind::KwFunc)) {
                FuncDecl fn = parse_func();
                fn.is_method = true;
                fn.owner_class = d.name;
                fn.method_name = fn.name;
                fn.name = d.name + "__" + fn.method_name;
                ParamDecl self_param;
                self_param.type = Type::make_record(d.name);
                self_param.name = "self";
                self_param.loc = fn.loc;
                fn.params.insert(fn.params.begin(), std::move(self_param));
                prog.functions.push_back(std::move(fn));
            } else {
                FieldDecl f;
                f.loc = peek().loc;
                f.type = parse_type();
                f.name = expect(TokenKind::Ident, "field name").text;
                d.fields.push_back(std::move(f));
            }
            if (pos_ == start_pos) advance();
            skip_separators();
        }
        expect(TokenKind::RBrace, "'}'");
        prog.records.push_back(std::move(d));
    }

    FuncDecl parse_func() {
        FuncDecl fn;
        fn.loc = peek().loc;
        if (match(TokenKind::KwPortable)) {
            fn.is_portable = true;
        } else if (match(TokenKind::KwExtern)) {
            fn.is_extern = true;
            if (check(TokenKind::StringLit)) {
                fn.extern_lib = advance().text;
            } else {
                fn.extern_lib = "KERNEL32.dll";
            }
        }
        expect(TokenKind::KwFunc, "'func'");
        fn.name = expect(TokenKind::Ident, "function name").text;
        expect(TokenKind::LParen, "'('");
        if (!check(TokenKind::RParen)) {
            do {
                skip_newlines();
                ParamDecl p;
                p.loc = peek().loc;
                p.type = parse_type();
                p.name = expect(TokenKind::Ident, "parameter name").text;
                fn.params.push_back(std::move(p));
                skip_newlines();
            } while (match(TokenKind::Comma));
        }
        expect(TokenKind::RParen, "')'");
        if (match(TokenKind::Colon)) {
            fn.return_type = parse_type();
        } else {
            fn.return_type = Type::make(TypeKind::Void);
        }
        if (!fn.is_extern) {
            skip_newlines();
            fn.body = parse_block();
        }
        return fn;
    }

    EntryDecl parse_entry() {
        EntryDecl e;
        e.loc = advance().loc; // 'entry'
        skip_newlines();
        e.body = parse_block();
        return e;
    }

    std::vector<StmtPtr> parse_block() {
        std::vector<StmtPtr> stmts;
        expect(TokenKind::LBrace, "'{'");
        skip_separators();
        while (!at_end() && !check(TokenKind::RBrace)) {
            auto s = parse_stmt();
            if (s) stmts.push_back(std::move(s));
            skip_separators();
        }
        expect(TokenKind::RBrace, "'}'");
        return stmts;
    }

    StmtPtr parse_stmt() {
        SourceLoc loc = peek().loc;

        if (check(TokenKind::KwVal) || check(TokenKind::KwVar)) {
            bool is_mut = check(TokenKind::KwVar);
            advance();
            auto s = std::make_unique<VarDeclStmt>();
            s->loc = loc;
            s->is_mutable = is_mut;
            s->name = expect(TokenKind::Ident, "variable name").text;
            if (match(TokenKind::Colon)) {
                s->declared_type = parse_type();
            }
            expect(TokenKind::Eq, "'='");
            s->init = parse_expr();
            return s;
        }

        if (check(TokenKind::KwReturn)) {
            advance();
            auto s = std::make_unique<ReturnStmt>();
            s->loc = loc;
            if (!check(TokenKind::Newline) && !check(TokenKind::Semicolon) && !check(TokenKind::RBrace) && !at_end()) {
                s->value = parse_expr();
            }
            return s;
        }

        if (check(TokenKind::KwIf)) {
            return parse_if();
        }

        if (check(TokenKind::KwRepeat)) {
            advance();
            auto s = std::make_unique<RepeatStmt>();
            s->loc = loc;
            s->count = parse_expr();
            if (match(TokenKind::KwAs)) {
                s->iter_var = expect(TokenKind::Ident, "loop variable name").text;
            }
            skip_newlines();
            s->body = parse_block();
            return s;
        }

        if (check(TokenKind::KwWhile)) {
            advance();
            auto s = std::make_unique<WhileStmt>();
            s->loc = loc;
            s->condition = parse_expr();
            skip_newlines();
            s->body = parse_block();
            return s;
        }

        if (check(TokenKind::KwBreak)) {
            advance();
            auto s = std::make_unique<BreakStmt>();
            s->loc = loc;
            return s;
        }

        if (check(TokenKind::KwContinue)) {
            advance();
            auto s = std::make_unique<ContinueStmt>();
            s->loc = loc;
            return s;
        }

        if (check(TokenKind::KwMemory)) {
            advance();
            auto s = std::make_unique<MemoryBlockStmt>();
            s->loc = loc;
            skip_newlines();
            s->body = parse_block();
            return s;
        }

        // Check for `ident := expr`
        if (check(TokenKind::Ident) && peek(1).kind == TokenKind::ColonEq) {
            std::string name = advance().text;
            advance(); // :=
            auto s = std::make_unique<VarDeclStmt>();
            s->loc = loc;
            s->name = std::move(name);
            s->is_mutable = false;
            s->init = parse_expr();
            return s;
        }

        auto lhs = parse_expr();
        if (check(TokenKind::Eq) || check(TokenKind::PlusEq) || check(TokenKind::MinusEq) ||
            check(TokenKind::StarEq) || check(TokenKind::SlashEq) || check(TokenKind::PercentEq)) {
            TokenKind op = advance().kind;
            auto rhs = parse_expr();
            if (auto* id = dynamic_cast<IdentExpr*>(lhs.get())) {
                auto s = std::make_unique<AssignStmt>();
                s->loc = loc;
                s->target = id->name;
                s->op = op;
                s->value = std::move(rhs);
                return s;
            }
            if (auto* fa = dynamic_cast<FieldAccessExpr*>(lhs.get())) {
                auto s = std::make_unique<FieldAssignStmt>();
                s->loc = loc;
                s->object = std::move(fa->object);
                s->field = fa->field;
                s->op = op;
                s->value = std::move(rhs);
                return s;
            }
            if (auto* ix = dynamic_cast<IndexExpr*>(lhs.get())) {
                auto s = std::make_unique<IndexAssignStmt>();
                s->loc = loc;
                s->object = std::move(ix->object);
                s->index = std::move(ix->index);
                s->op = op;
                s->value = std::move(rhs);
                return s;
            }
            error(loc, "invalid assignment target");
        }

        auto s = std::make_unique<ExprStmt>();
        s->loc = loc;
        s->expr = std::move(lhs);
        return s;
    }

    StmtPtr parse_if() {
        auto s = std::make_unique<IfStmt>();
        s->loc = advance().loc; // 'if'
        s->condition = parse_expr();
        skip_newlines();
        s->then_body = parse_block();
        skip_newlines();
        if (match(TokenKind::KwElse)) {
            skip_newlines();
            if (check(TokenKind::KwIf)) {
                s->else_body.push_back(parse_if());
            } else {
                s->else_body = parse_block();
            }
        }
        return s;
    }

    // Expressions with precedence
    ExprPtr parse_expr() { return parse_or(); }

    ExprPtr parse_or() {
        auto lhs = parse_and();
        while (check(TokenKind::PipePipe)) {
            Token op = advance();
            auto rhs = parse_and();
            auto b = std::make_unique<BinaryExpr>();
            b->loc = op.loc; b->op = op.kind; b->lhs = std::move(lhs); b->rhs = std::move(rhs);
            lhs = std::move(b);
        }
        return lhs;
    }

    ExprPtr parse_and() {
        auto lhs = parse_equality();
        while (check(TokenKind::AmpAmp)) {
            Token op = advance();
            auto rhs = parse_equality();
            auto b = std::make_unique<BinaryExpr>();
            b->loc = op.loc; b->op = op.kind; b->lhs = std::move(lhs); b->rhs = std::move(rhs);
            lhs = std::move(b);
        }
        return lhs;
    }

    ExprPtr parse_equality() {
        auto lhs = parse_comparison();
        while (check(TokenKind::EqEq) || check(TokenKind::BangEq)) {
            Token op = advance();
            auto rhs = parse_comparison();
            auto b = std::make_unique<BinaryExpr>();
            b->loc = op.loc; b->op = op.kind; b->lhs = std::move(lhs); b->rhs = std::move(rhs);
            lhs = std::move(b);
        }
        return lhs;
    }

    ExprPtr parse_comparison() {
        auto lhs = parse_additive();
        while (check(TokenKind::Lt) || check(TokenKind::Gt) ||
               check(TokenKind::LtEq) || check(TokenKind::GtEq)) {
            Token op = advance();
            auto rhs = parse_additive();
            auto b = std::make_unique<BinaryExpr>();
            b->loc = op.loc; b->op = op.kind; b->lhs = std::move(lhs); b->rhs = std::move(rhs);
            lhs = std::move(b);
        }
        return lhs;
    }

    ExprPtr parse_additive() {
        auto lhs = parse_multiplicative();
        while (check(TokenKind::Plus) || check(TokenKind::Minus)) {
            Token op = advance();
            auto rhs = parse_multiplicative();
            auto b = std::make_unique<BinaryExpr>();
            b->loc = op.loc; b->op = op.kind; b->lhs = std::move(lhs); b->rhs = std::move(rhs);
            lhs = std::move(b);
        }
        return lhs;
    }

    ExprPtr parse_multiplicative() {
        auto lhs = parse_unary();
        while (check(TokenKind::Star) || check(TokenKind::Slash) || check(TokenKind::Percent)) {
            Token op = advance();
            auto rhs = parse_unary();
            auto b = std::make_unique<BinaryExpr>();
            b->loc = op.loc; b->op = op.kind; b->lhs = std::move(lhs); b->rhs = std::move(rhs);
            lhs = std::move(b);
        }
        return lhs;
    }

    ExprPtr parse_unary() {
        if (check(TokenKind::Minus) || check(TokenKind::Bang)) {
            Token op = advance();
            auto u = std::make_unique<UnaryExpr>();
            u->loc = op.loc;
            u->op = op.kind;
            u->operand = parse_unary();
            return u;
        }
        if (check(TokenKind::KwRef)) {
            Token t = advance();
            auto r = std::make_unique<RefExpr>();
            r->loc = t.loc;
            r->target_name = expect(TokenKind::Ident, "variable name after 'ref'").text;
            return r;
        }
        return parse_postfix();
    }

    ExprPtr parse_postfix() {
        auto expr = parse_primary();
        while (check(TokenKind::Dot) || check(TokenKind::LBracket)) {
            if (check(TokenKind::Dot)) {
                Token dot = advance();
                Token field = expect(TokenKind::Ident, "field name");
                if (match(TokenKind::LParen)) {
                    auto mc = std::make_unique<MethodCallExpr>();
                    mc->loc = dot.loc;
                    mc->object = std::move(expr);
                    mc->method = field.text;
                    if (!check(TokenKind::RParen)) {
                        do {
                            skip_newlines();
                            mc->args.push_back(parse_expr());
                        } while (match(TokenKind::Comma));
                    }
                    expect(TokenKind::RParen, "')'");
                    expr = std::move(mc);
                } else {
                    auto fa = std::make_unique<FieldAccessExpr>();
                    fa->loc = dot.loc;
                    fa->object = std::move(expr);
                    fa->field = field.text;
                    expr = std::move(fa);
                }
            } else {
                Token lb = advance();
                auto idx = parse_expr();
                expect(TokenKind::RBracket, "']'");
                auto ix = std::make_unique<IndexExpr>();
                ix->loc = lb.loc;
                ix->object = std::move(expr);
                ix->index = std::move(idx);
                expr = std::move(ix);
            }
        }
        return expr;
    }

    ExprPtr parse_string_or_interp(const Token& tok) {
        const std::string& raw = tok.text;
        // Check if there is an unescaped '{'
        if (raw.find('{') == std::string::npos) {
            auto s = std::make_unique<StringLitExpr>();
            s->loc = tok.loc;
            s->value = raw;
            return s;
        }
        auto interp = std::make_unique<InterpStringExpr>();
        interp->loc = tok.loc;
        size_t i = 0;
        std::string chunk;
        while (i < raw.size()) {
            if (raw[i] == '{') {
                if (!chunk.empty()) {
                    InterpPart p;
                    p.is_expr = false;
                    p.text = std::move(chunk);
                    interp->parts.push_back(std::move(p));
                    chunk.clear();
                }
                i++; // skip '{'
                int depth = 1;
                std::string expr_src;
                while (i < raw.size() && depth > 0) {
                    if (raw[i] == '{') depth++;
                    else if (raw[i] == '}') {
                        depth--;
                        if (depth == 0) { i++; break; }
                    }
                    expr_src.push_back(raw[i++]);
                }
                auto sub_lex = lex(expr_src);
                for (auto& e : sub_lex.errors) errors_.push_back(e);
                Parser sub_parser(sub_lex.tokens);
                auto sub_expr = sub_parser.parse_single_expr();
                for (auto& e : sub_parser.errors()) errors_.push_back(e);
                InterpPart p;
                p.is_expr = true;
                p.expr = std::move(sub_expr);
                interp->parts.push_back(std::move(p));
            } else {
                chunk.push_back(raw[i++]);
            }
        }
        if (!chunk.empty()) {
            InterpPart p;
            p.is_expr = false;
            p.text = std::move(chunk);
            interp->parts.push_back(std::move(p));
        }
        return interp;
    }

    ExprPtr parse_primary() {
        const Token& tok = peek();
        if (tok.kind == TokenKind::IntLit) {
            advance();
            auto e = std::make_unique<IntLitExpr>();
            e->loc = tok.loc;
            e->value = std::strtoll(tok.text.c_str(), nullptr, 10);
            return e;
        }
        if (tok.kind == TokenKind::FloatLit) {
            advance();
            auto e = std::make_unique<FloatLitExpr>();
            e->loc = tok.loc;
            e->value = std::strtod(tok.text.c_str(), nullptr);
            return e;
        }
        if (tok.kind == TokenKind::KwTrue || tok.kind == TokenKind::KwFalse) {
            advance();
            auto e = std::make_unique<BoolLitExpr>();
            e->loc = tok.loc;
            e->value = (tok.kind == TokenKind::KwTrue);
            return e;
        }
        if (tok.kind == TokenKind::StringLit) {
            advance();
            return parse_string_or_interp(tok);
        }
        if (tok.kind == TokenKind::Ident) {
            advance();
            if (match(TokenKind::LParen)) {
                auto call = std::make_unique<CallExpr>();
                call->loc = tok.loc;
                call->callee = tok.text;
                if (!check(TokenKind::RParen)) {
                    do {
                        call->args.push_back(parse_expr());
                    } while (match(TokenKind::Comma));
                }
                expect(TokenKind::RParen, "')'");
                return call;
            }
            auto id = std::make_unique<IdentExpr>();
            id->loc = tok.loc;
            id->name = tok.text;
            return id;
        }
        if (match(TokenKind::LBracket)) {
            auto arr = std::make_unique<ArrayLitExpr>();
            arr->loc = tok.loc;
            if (!check(TokenKind::RBracket)) {
                do {
                    arr->elements.push_back(parse_expr());
                } while (match(TokenKind::Comma));
            }
            expect(TokenKind::RBracket, "']'");
            return arr;
        }
        if (match(TokenKind::LParen)) {
            auto e = parse_expr();
            expect(TokenKind::RParen, "')'");
            return e;
        }
        error(tok.loc, "expected expression, got '" + tok.text + "'");
        advance();
        auto fallback = std::make_unique<IntLitExpr>();
        fallback->loc = tok.loc;
        return fallback;
    }
};

} // namespace

ParseResult parse(const std::vector<Token>& tokens) {
    Parser p(tokens);
    return p.parse_program();
}

} // namespace nesove
