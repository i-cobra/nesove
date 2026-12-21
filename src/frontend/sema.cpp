#include "sema.hpp"
#include <unordered_map>

namespace nesove {

namespace {

struct VarInfo {
    Type type;
    bool is_mutable = false;
};

bool types_compatible(const Type& expected, const Type& actual) {
    if (expected.kind == TypeKind::Unknown || actual.kind == TypeKind::Unknown) return true;
    if (expected == actual) return true;
    // Allow integer literals / integer widening and int -> float promotion
    if (expected.is_int() && actual.is_int()) return true;
    if (expected.is_float() && actual.is_numeric()) return true;
    return false;
}

class Sema {
public:
    explicit Sema(Program& prog) : prog_(prog) {}

    SemaResult run() {
        for (auto& rec : prog_.records) {
            if (records_.count(rec.name)) {
                error(rec.loc, "duplicate data/class declaration '" + rec.name + "'");
            }
            records_[rec.name] = &rec;
        }
        // Flatten inherited fields from base classes (prefix-compatible layout)
        std::unordered_map<std::string, bool> flattened;
        auto flatten = [&](auto& self_fn, DataDecl& rec, int depth) -> void {
            if (flattened[rec.name]) return;
            if (depth > 32) {
                error(rec.loc, "cyclic inheritance detected on class '" + rec.name + "'");
                flattened[rec.name] = true;
                return;
            }
            if (!rec.base_name.empty()) {
                auto bit = records_.find(rec.base_name);
                if (bit == records_.end()) {
                    error(rec.loc, "unknown base class '" + rec.base_name + "'");
                } else {
                    self_fn(self_fn, *const_cast<DataDecl*>(bit->second), depth + 1);
                    const auto& base_fields = bit->second->fields;
                    rec.own_field_offset = base_fields.size();
                    rec.fields.insert(rec.fields.begin(), base_fields.begin(), base_fields.end());
                }
            }
            flattened[rec.name] = true;
        };
        for (auto& rec : prog_.records) {
            flatten(flatten, rec, 0);
        }
        for (const auto& fn : prog_.functions) {
            if (funcs_.count(fn.name)) {
                error(fn.loc, "duplicate function '" + fn.name + "'");
            }
            funcs_[fn.name] = &fn;
        }
        for (auto& fn : prog_.functions) {
            check_func(fn);
        }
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
    int loop_depth_ = 0;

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

    bool is_subtype(const Type& expected, const Type& actual) const {
        if (types_compatible(expected, actual)) return true;
        if (expected.kind == TypeKind::Record && actual.kind == TypeKind::Record) {
            std::string cur = actual.record_name;
            int guard = 0;
            while (!cur.empty() && guard++ < 32) {
                if (cur == expected.record_name) return true;
                auto it = records_.find(cur);
                if (it == records_.end()) break;
                cur = it->second->base_name;
            }
        }
        return false;
    }

    void check_func(FuncDecl& fn) {
        if (fn.is_extern) return;
        in_portable_ = fn.is_portable;
        current_return_type_ = fn.return_type;
        push_scope();
        for (const auto& p : fn.params) {
            bool is_mut = (fn.is_method && p.name == "self");
            scopes_.back()[p.name] = {p.type, is_mut};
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
                if (!types_compatible(vd->resolved_type, init_t)) {
                    error(vd->loc, "cannot initialize '" + vd->name + "' of type " +
                          vd->resolved_type.to_string() + " with " + init_t.to_string());
                }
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
            Type vt = check_expr(*as->value);
            if (!types_compatible(vi->type, vt)) {
                error(as->loc, "cannot assign " + vt.to_string() + " to '" + as->target +
                      "' of type " + vi->type.to_string());
            }
            return;
        }
        if (auto* fa = dynamic_cast<FieldAssignStmt*>(&stmt)) {
            Type obj_t = check_expr(*fa->object);
            Type ft = Type::make(TypeKind::Unknown);
            if (obj_t.kind == TypeKind::Record) {
                auto it = records_.find(obj_t.record_name);
                if (it != records_.end()) {
                    bool found = false;
                    for (const auto& f : it->second->fields) {
                        if (f.name == fa->field) { ft = f.type; found = true; break; }
                    }
                    if (!found) error(fa->loc, "record '" + obj_t.record_name + "' has no field '" + fa->field + "'");
                }
            } else if (obj_t.kind != TypeKind::Unknown) {
                error(fa->loc, "cannot assign field '" + fa->field + "' on type " + obj_t.to_string());
            }
            fa->field_type = ft;
            Type vt = check_expr(*fa->value);
            if (!types_compatible(ft, vt)) {
                error(fa->loc, "cannot assign " + vt.to_string() + " to field '" + fa->field + "' of type " + ft.to_string());
            }
            return;
        }
        if (auto* ia = dynamic_cast<IndexAssignStmt*>(&stmt)) {
            Type obj_t = check_expr(*ia->object);
            Type idx_t = check_expr(*ia->index);
            if (!idx_t.is_int() && idx_t.kind != TypeKind::Unknown) {
                error(ia->loc, "array index must be an integer, got " + idx_t.to_string());
            }
            Type et = Type::make(TypeKind::Unknown);
            if (obj_t.kind == TypeKind::Array && obj_t.elem_type) {
                et = *obj_t.elem_type;
            } else if (obj_t.kind != TypeKind::Unknown) {
                error(ia->loc, "cannot index into type " + obj_t.to_string());
            }
            ia->elem_type = et;
            Type vt = check_expr(*ia->value);
            if (!types_compatible(et, vt)) {
                error(ia->loc, "cannot assign " + vt.to_string() + " to array element of type " + et.to_string());
            }
            return;
        }
        if (dynamic_cast<BreakStmt*>(&stmt)) {
            if (loop_depth_ <= 0) error(stmt.loc, "'break' used outside of a loop");
            return;
        }
        if (dynamic_cast<ContinueStmt*>(&stmt)) {
            if (loop_depth_ <= 0) error(stmt.loc, "'continue' used outside of a loop");
            return;
        }
        if (auto* ret = dynamic_cast<ReturnStmt*>(&stmt)) {
            if (ret->value) {
                Type rt = check_expr(*ret->value);
                if (current_return_type_.kind == TypeKind::Void) {
                    error(ret->loc, "void function cannot return a value");
                } else if (!types_compatible(current_return_type_, rt)) {
                    error(ret->loc, "return type mismatch: expected " +
                          current_return_type_.to_string() + ", got " + rt.to_string());
                }
            } else if (current_return_type_.kind != TypeKind::Void) {
                error(ret->loc, "non-void function must return a value of type " +
                      current_return_type_.to_string());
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
            loop_depth_++;
            for (auto& s : rep->body) check_stmt(*s);
            loop_depth_--;
            pop_scope();
            return;
        }
        if (auto* wh = dynamic_cast<WhileStmt*>(&stmt)) {
            Type ct = check_expr(*wh->condition);
            if (ct.kind != TypeKind::Bool && ct.kind != TypeKind::Unknown) {
                error(wh->loc, "while condition must be bool, got " + ct.to_string());
            }
            push_scope();
            loop_depth_++;
            for (auto& s : wh->body) check_stmt(*s);
            loop_depth_--;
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
                if (t.kind != TypeKind::Bool && t.kind != TypeKind::Unknown) {
                    error(e->loc, "'!' operand must be bool, got " + t.to_string());
                }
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
                case TokenKind::AmpAmp: case TokenKind::PipePipe:
                    if (lt.kind != TypeKind::Bool && lt.kind != TypeKind::Unknown) {
                        error(e->loc, "logical operator requires bool operands, got " + lt.to_string());
                    }
                    if (rt.kind != TypeKind::Bool && rt.kind != TypeKind::Unknown) {
                        error(e->loc, "logical operator requires bool operands, got " + rt.to_string());
                    }
                    e->inferred_type = Type::make(TypeKind::Bool);
                    break;
                case TokenKind::EqEq: case TokenKind::BangEq:
                case TokenKind::Lt: case TokenKind::Gt:
                case TokenKind::LtEq: case TokenKind::GtEq:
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
        if (auto* e = dynamic_cast<MethodCallExpr*>(&expr)) {
            Type obj_t = check_expr(*e->object);
            for (auto& arg : e->args) check_expr(*arg);
            if (obj_t.kind == TypeKind::Record) {
                e->receiver_class = obj_t.record_name;
                std::string cur = obj_t.record_name;
                const FuncDecl* found = nullptr;
                int guard = 0;
                while (!cur.empty() && guard++ < 32) {
                    auto fit = funcs_.find(cur + "__" + e->method);
                    if (fit != funcs_.end()) {
                        e->resolved_class = cur;
                        found = fit->second;
                        break;
                    }
                    auto rit = records_.find(cur);
                    if (rit == records_.end()) break;
                    cur = rit->second->base_name;
                }
                if (!found) {
                    error(e->loc, "class '" + obj_t.record_name + "' has no method '" + e->method + "'");
                    e->inferred_type = Type::make(TypeKind::Unknown);
                    return e->inferred_type;
                }
                size_t expected_args = found->params.size() > 0 ? found->params.size() - 1 : 0;
                if (e->args.size() != expected_args) {
                    error(e->loc, "method '" + e->resolved_class + "." + e->method + "' expects " +
                          std::to_string(expected_args) + " argument(s), got " + std::to_string(e->args.size()));
                } else {
                    for (size_t i = 0; i < e->args.size(); ++i) {
                        if (!is_subtype(found->params[i + 1].type, e->args[i]->inferred_type)) {
                            error(e->args[i]->loc, "argument " + std::to_string(i + 1) + " of '" +
                                  e->resolved_class + "." + e->method + "' expects " +
                                  found->params[i + 1].type.to_string() + ", got " +
                                  e->args[i]->inferred_type.to_string());
                        }
                    }
                }
                e->inferred_type = found->return_type;
                return e->inferred_type;
            }
            if (obj_t.kind != TypeKind::Unknown) {
                error(e->loc, "cannot call method '" + e->method + "' on non-class type " + obj_t.to_string());
            }
            e->inferred_type = Type::make(TypeKind::Unknown);
            return e->inferred_type;
        }
        if (auto* e = dynamic_cast<ArrayLitExpr*>(&expr)) {
            Type elem_t = Type::make(TypeKind::Int32);
            if (!e->elements.empty()) {
                elem_t = check_expr(*e->elements[0]);
                for (size_t i = 1; i < e->elements.size(); ++i) {
                    Type t = check_expr(*e->elements[i]);
                    if (!types_compatible(elem_t, t)) {
                        error(e->elements[i]->loc, "array element type mismatch: expected " +
                              elem_t.to_string() + ", got " + t.to_string());
                    }
                }
            }
            e->inferred_type = Type::make_array(elem_t, static_cast<int>(e->elements.size()));
            return e->inferred_type;
        }
        if (auto* e = dynamic_cast<IndexExpr*>(&expr)) {
            Type obj_t = check_expr(*e->object);
            Type idx_t = check_expr(*e->index);
            if (!idx_t.is_int() && idx_t.kind != TypeKind::Unknown) {
                error(e->loc, "array index must be an integer, got " + idx_t.to_string());
            }
            if (obj_t.kind == TypeKind::Array && obj_t.elem_type) {
                e->inferred_type = *obj_t.elem_type;
            } else {
                if (obj_t.kind != TypeKind::Unknown) {
                    error(e->loc, "cannot index into type " + obj_t.to_string());
                }
                e->inferred_type = Type::make(TypeKind::Unknown);
            }
            return e->inferred_type;
        }
        if (auto* e = dynamic_cast<CallExpr*>(&expr)) {
            for (auto& arg : e->args) check_expr(*arg);

            if (e->callee == "print") {
                e->inferred_type = Type::make(TypeKind::Void);
                return e->inferred_type;
            }
            if (e->callee == "assert") {
                if (e->args.size() != 1) {
                    error(e->loc, "assert() expects 1 argument (condition)");
                } else if (e->args[0]->inferred_type.kind != TypeKind::Bool &&
                           e->args[0]->inferred_type.kind != TypeKind::Unknown) {
                    error(e->loc, "assert() condition must be bool");
                }
                e->inferred_type = Type::make(TypeKind::Void);
                return e->inferred_type;
            }
            if (e->callee == "assert_eq") {
                if (e->args.size() != 2) {
                    error(e->loc, "assert_eq() expects 2 arguments (actual, expected)");
                } else if (!types_compatible(e->args[0]->inferred_type, e->args[1]->inferred_type)) {
                    error(e->loc, "assert_eq() arguments must have compatible types (got '" +
                          e->args[0]->inferred_type.to_string() + "' and '" +
                          e->args[1]->inferred_type.to_string() + "')");
                }
                e->inferred_type = Type::make(TypeKind::Void);
                return e->inferred_type;
            }
            if (e->callee == "len") {
                if (e->args.size() != 1) {
                    error(e->loc, "len() expects 1 argument");
                }
                e->inferred_type = Type::make(TypeKind::Int32);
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
            if (e->callee == "write_off") {
                if (!in_memory_block_) {
                    error(e->loc, "write_off() requires an explicit 'memory' block");
                }
                if (e->args.size() != 3) {
                    error(e->loc, "write_off() expects 3 arguments (address, byte_offset, value)");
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
            if (e->callee == "alloc") {
                uses_native_memory_ = true;
                if (!in_memory_block_) {
                    error(e->loc, "alloc() requires an explicit 'memory' block");
                }
                if (e->args.size() != 1) {
                    error(e->loc, "alloc() expects 1 argument (size in bytes)");
                }
                e->inferred_type = Type::make_ptr(Type::make(TypeKind::Int64));
                return e->inferred_type;
            }
            if (e->callee == "free") {
                uses_native_memory_ = true;
                if (!in_memory_block_) {
                    error(e->loc, "free() requires an explicit 'memory' block");
                }
                if (e->args.size() != 1) {
                    error(e->loc, "free() expects 1 argument (pointer)");
                }
                e->inferred_type = Type::make(TypeKind::Void);
                return e->inferred_type;
            }
            auto rec_it = records_.find(e->callee);
            if (rec_it != records_.end()) {
                e->is_record_ctor = true;
                if (e->args.size() != rec_it->second->fields.size()) {
                    error(e->loc, "record '" + e->callee + "' expects " +
                          std::to_string(rec_it->second->fields.size()) + " arguments");
                } else {
                    for (size_t i = 0; i < e->args.size(); ++i) {
                        if (!types_compatible(rec_it->second->fields[i].type, e->args[i]->inferred_type)) {
                            error(e->args[i]->loc, "field '" + rec_it->second->fields[i].name + "' expects " +
                                  rec_it->second->fields[i].type.to_string() + ", got " +
                                  e->args[i]->inferred_type.to_string());
                        }
                    }
                }
                e->inferred_type = Type::make_record(e->callee);
                return e->inferred_type;
            }
            auto fn_it = funcs_.find(e->callee);
            if (fn_it != funcs_.end()) {
                if (e->args.size() != fn_it->second->params.size()) {
                    error(e->loc, "function '" + e->callee + "' expects " +
                          std::to_string(fn_it->second->params.size()) + " arguments");
                } else {
                    for (size_t i = 0; i < e->args.size(); ++i) {
                        if (!types_compatible(fn_it->second->params[i].type, e->args[i]->inferred_type)) {
                            error(e->args[i]->loc, "argument '" + fn_it->second->params[i].name + "' expects " +
                                  fn_it->second->params[i].type.to_string() + ", got " +
                                  e->args[i]->inferred_type.to_string());
                        }
                    }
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
