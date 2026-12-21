#include "sema.hpp"
#include <unordered_map>

namespace nesove {

namespace {

struct VarInfo {
    Type type;
    bool is_mutable = false;
};

class Sema {
public:
    explicit Sema(Program& prog) : prog_(prog) {}

    SemaResult run() {
        // 1. Register records
        for (const auto& rec : prog_.records) {
            if (records_.count(rec.name)) {
                error(rec.loc, "duplicate data declaration '" + rec.name + "'");
            }
            records_[rec.name] = &rec;
        }
        // 2. Register functions
        for (const auto& fn : prog_.functions) {
            if (funcs_.count(fn.name)) {
                error(fn.loc, "duplicate function '" + fn.name + "'");
            }
            funcs_[fn.name] = &fn;
        }
        // 3. Check functions
        for (auto& fn : prog_.functions) {
            check_func(fn);
        }
        // 4. Check entry
        if (prog_.entry.has_value()) {
            in_portable_ = false;
            current_return_type_ = Type::make(TypeKind::Void);
            push_scope();
            for (auto& stmt : prog_.entry->body) {
                check_stmt(*stmt);
            }
            pop_scope();
        }
        return {std::move(errors_), uses_native_memory_};
    }

private:
    Program& prog_;
    std::unordered_map<std::string, const DataDecl*> records_;
    std::unordered_map<std::string, const FuncDecl*> funcs_;
    std::vector<std::unordered_map<std::string, VarInfo>> scopes_;
    std::vector<std::string> errors_;
    Type current_return_type_ = Type::make(TypeKind::Void);
    bool in_portable_ = false;
    bool in_memory_block_ = false;
    bool uses_native_memory_ = false;

    void push_scope() { scopes_.emplace_back(); }
    void pop_scope() { scopes_.pop_back(); }

    void error(SourceLoc loc, const std::string& msg) {
        errors_.push_back("Line " + std::to_string(loc.line) + ":" + std::to_string(loc.col) + ": " + msg);
    }

    VarInfo* lookup_var(const std::string& name) {
        for (auto it = scopes_.rbegin(); it != scopes_.rend(); ++it) {
            auto found = it->find(name);
            if (found != it->end()) return &found->second;
        }
        return nullptr;
    }

    void check_func(FuncDecl& fn) {
        in_portable_ = fn.is_portable;
        current_return_type_ = fn.return_type;
        push_scope();
        for (const auto& p : fn.params) {
            scopes_.back()[p.name] = {p.type, false};
        }
        for (auto& stmt : fn.body) {
            check_stmt(*stmt);
        }
        pop_scope();
        in_portable_ = false;
    }

    void check_stmt(Stmt& stmt) {
        if (auto* vd = dynamic_cast<VarDeclStmt*>(&stmt)) {
            Type init_t = check_expr(*vd->init);
            if (vd->declared_type.has_value()) {
                vd->resolved_type = *vd->declared_type;
            } else {
                vd->resolved_type = init_t;
            }
            scopes_.back()[vd->name] = {vd->resolved_type, vd->is_mutable};
            return;
        }
        if (auto* as = dynamic_cast<AssignStmt*>(&stmt)) {
            VarInfo* vi = lookup_var(as->target);
            if (!vi) {
                error(as->loc, "undefined variable '" + as->target + "'");
                return;
            }
            if (!vi->is_mutable) {
                error(as->loc, "cannot assign to immutable variable '" + as->target + "'");
            }
            as->target_type = vi->type;
            check_expr(*as->value);
            return;
        }
        if (auto* ret = dynamic_cast<ReturnStmt*>(&stmt)) {
            if (ret->value) {
                check_expr(*ret->value);
            } else if (current_return_type_.kind != TypeKind::Void) {
                error(ret->loc, "non-void function must return a value");
            }
            return;
        }
        if (auto* ifs = dynamic_cast<IfStmt*>(&stmt)) {
            Type ct = check_expr(*ifs->condition);
            if (ct.kind != TypeKind::Bool && ct.kind != TypeKind::Unknown) {
                error(ifs->loc, "if condition must be bool, got " + ct.to_string());
            }
            push_scope();
            for (auto& s : ifs->then_body) check_stmt(*s);
            pop_scope();
            if (!ifs->else_body.empty()) {
                push_scope();
                for (auto& s : ifs->else_body) check_stmt(*s);
                pop_scope();
            }
            return;
        }
        if (auto* rep = dynamic_cast<RepeatStmt*>(&stmt)) {
            Type ct = check_expr(*rep->count);
            if (!ct.is_int() && ct.kind != TypeKind::Unknown) {
                error(rep->loc, "repeat count must be an integer, got " + ct.to_string());
            }
            push_scope();
            if (!rep->iter_var.empty()) {
                scopes_.back()[rep->iter_var] = {Type::make(TypeKind::Int32), false};
            }
            for (auto& s : rep->body) check_stmt(*s);
            pop_scope();
            return;
        }
        if (auto* wh = dynamic_cast<WhileStmt*>(&stmt)) {
            Type ct = check_expr(*wh->condition);
            if (ct.kind != TypeKind::Bool && ct.kind != TypeKind::Unknown) {
                error(wh->loc, "while condition must be bool, got " + ct.to_string());
            }
            push_scope();
            for (auto& s : wh->body) check_stmt(*s);
            pop_scope();
            return;
        }
        if (auto* mb = dynamic_cast<MemoryBlockStmt*>(&stmt)) {
            uses_native_memory_ = true;
            if (in_portable_) {
                error(mb->loc, "'memory' block is not allowed inside a portable function");
            }
            bool prev = in_memory_block_;
            in_memory_block_ = true;
            push_scope();
            for (auto& s : mb->body) check_stmt(*s);
            pop_scope();
            in_memory_block_ = prev;
            return;
        }
        if (auto* es = dynamic_cast<ExprStmt*>(&stmt)) {
            check_expr(*es->expr);
            return;
        }
    }

    Type check_expr(Expr& expr) {
        if (auto* e = dynamic_cast<IntLitExpr*>(&expr)) {
            e->inferred_type = Type::make(TypeKind::Int32);
            return e->inferred_type;
        }
        if (auto* e = dynamic_cast<FloatLitExpr*>(&expr)) {
            e->inferred_type = Type::make(TypeKind::Float64);
            return e->inferred_type;
        }
        if (auto* e = dynamic_cast<BoolLitExpr*>(&expr)) {
            e->inferred_type = Type::make(TypeKind::Bool);
            return e->inferred_type;
        }
        if (auto* e = dynamic_cast<StringLitExpr*>(&expr)) {
            e->inferred_type = Type::make(TypeKind::String);
            return e->inferred_type;
        }
        if (auto* e = dynamic_cast<InterpStringExpr*>(&expr)) {
            for (auto& p : e->parts) {
                if (p.is_expr && p.expr) check_expr(*p.expr);
            }
            e->inferred_type = Type::make(TypeKind::String);
            return e->inferred_type;
        }
        if (auto* e = dynamic_cast<IdentExpr*>(&expr)) {
            VarInfo* vi = lookup_var(e->name);
            if (!vi) {
                error(e->loc, "undefined identifier '" + e->name + "'");
                e->inferred_type = Type::make(TypeKind::Unknown);
            } else {
                e->inferred_type = vi->type;
            }
            return e->inferred_type;
        }
        if (auto* e = dynamic_cast<RefExpr*>(&expr)) {
            uses_native_memory_ = true;
            if (in_portable_) {
                error(e->loc, "'ref' is not allowed inside a portable function");
            }
            VarInfo* vi = lookup_var(e->target_name);
            if (!vi) {
                error(e->loc, "undefined variable '" + e->target_name + "' in ref");
                e->inferred_type = Type::make(TypeKind::Unknown);
            } else {
                e->inferred_type = Type::make_ptr(vi->type);
            }
            return e->inferred_type;
        }
        if (auto* e = dynamic_cast<UnaryExpr*>(&expr)) {
            Type t = check_expr(*e->operand);
            if (e->op == TokenKind::Bang) {
                e->inferred_type = Type::make(TypeKind::Bool);
            } else {
                e->inferred_type = t;
            }
            return e->inferred_type;
        }
        if (auto* e = dynamic_cast<BinaryExpr*>(&expr)) {
            Type lt = check_expr(*e->lhs);
            Type rt = check_expr(*e->rhs);
            switch (e->op) {
                case TokenKind::EqEq: case TokenKind::BangEq:
                case TokenKind::Lt: case TokenKind::Gt:
                case TokenKind::LtEq: case TokenKind::GtEq:
                case TokenKind::AmpAmp: case TokenKind::PipePipe:
                    e->inferred_type = Type::make(TypeKind::Bool);
                    break;
                default:
                    if (lt.is_float() || rt.is_float()) {
                        e->inferred_type = (lt.kind == TypeKind::Float64 || rt.kind == TypeKind::Float64)
                            ? Type::make(TypeKind::Float64) : Type::make(TypeKind::Float32);
                    } else if (lt.kind == TypeKind::String || rt.kind == TypeKind::String) {
                        e->inferred_type = Type::make(TypeKind::String);
                    } else {
                        e->inferred_type = (lt.kind != TypeKind::Unknown) ? lt : rt;
                    }
                    break;
            }
            return e->inferred_type;
        }
        if (auto* e = dynamic_cast<FieldAccessExpr*>(&expr)) {
            Type obj_t = check_expr(*e->object);
            if (obj_t.kind == TypeKind::Record) {
                auto it = records_.find(obj_t.record_name);
                if (it != records_.end()) {
                    for (const auto& f : it->second->fields) {
                        if (f.name == e->field) {
                            e->inferred_type = f.type;
                            return e->inferred_type;
                        }
                    }
                    error(e->loc, "record '" + obj_t.record_name + "' has no field '" + e->field + "'");
                }
            } else if (obj_t.kind != TypeKind::Unknown) {
                error(e->loc, "cannot access field '" + e->field + "' on type " + obj_t.to_string());
            }
            e->inferred_type = Type::make(TypeKind::Unknown);
            return e->inferred_type;
        }
        if (auto* e = dynamic_cast<CallExpr*>(&expr)) {
            for (auto& arg : e->args) check_expr(*arg);

            if (e->callee == "print") {
                e->inferred_type = Type::make(TypeKind::Void);
                return e->inferred_type;
            }
            if (e->callee == "write") {
                if (!in_memory_block_) {
                    error(e->loc, "write() requires an explicit 'memory' block");
                }
                if (e->args.size() != 2) {
                    error(e->loc, "write() expects 2 arguments (address, value)");
                }
                e->inferred_type = Type::make(TypeKind::Void);
                return e->inferred_type;
            }
            if (e->callee == "read") {
                if (!in_memory_block_) {
                    error(e->loc, "read() requires an explicit 'memory' block");
                }
                if (e->args.size() == 1 && e->args[0]->inferred_type.kind == TypeKind::Pointer &&
                    e->args[0]->inferred_type.elem_type) {
                    e->inferred_type = *e->args[0]->inferred_type.elem_type;
                } else {
                    e->inferred_type = Type::make(TypeKind::Int32);
                }
                return e->inferred_type;
            }
            auto rec_it = records_.find(e->callee);
            if (rec_it != records_.end()) {
                e->is_record_ctor = true;
                if (e->args.size() != rec_it->second->fields.size()) {
                    error(e->loc, "record '" + e->callee + "' expects " +
                          std::to_string(rec_it->second->fields.size()) + " arguments");
                }
                e->inferred_type = Type::make_record(e->callee);
                return e->inferred_type;
            }
            auto fn_it = funcs_.find(e->callee);
            if (fn_it != funcs_.end()) {
                if (e->args.size() != fn_it->second->params.size()) {
                    error(e->loc, "function '" + e->callee + "' expects " +
                          std::to_string(fn_it->second->params.size()) + " arguments");
                }
                e->inferred_type = fn_it->second->return_type;
                return e->inferred_type;
            }
            error(e->loc, "undefined function or record '" + e->callee + "'");
            e->inferred_type = Type::make(TypeKind::Unknown);
            return e->inferred_type;
        }
        return Type::make(TypeKind::Unknown);
    }
};

} // namespace

SemaResult analyze(Program& program) {
    Sema s(program);
    return s.run();
}

} // namespace nesove
