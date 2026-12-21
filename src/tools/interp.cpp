#include "interp.hpp"
#include "../frontend/lexer.hpp"
#include "../frontend/parser.hpp"
#include "../frontend/sema.hpp"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

namespace nesove {
namespace {

struct Value;

struct RecordVal {
    std::string type_name;
    std::unordered_map<std::string, Value> fields;
};

struct Value {
    enum class Kind { Void, Int, Float, Bool, String, Record, Array, Pointer };
    Kind kind = Kind::Void;
    int64_t i = 0;
    double f = 0.0;
    bool b = false;
    std::string s;
    std::shared_ptr<RecordVal> rec;
    std::shared_ptr<std::vector<Value>> arr;
    uint64_t ptr = 0;
    Value* ref_target = nullptr;

    static Value make_void() { return Value{}; }
    static Value make_int(int64_t v) { Value x; x.kind = Kind::Int; x.i = v; return x; }
    static Value make_float(double v) { Value x; x.kind = Kind::Float; x.f = v; return x; }
    static Value make_bool(bool v) { Value x; x.kind = Kind::Bool; x.b = v; return x; }
    static Value make_string(std::string v) { Value x; x.kind = Kind::String; x.s = std::move(v); return x; }
    static Value make_ptr(uint64_t p) { Value x; x.kind = Kind::Pointer; x.ptr = p; return x; }
    static Value make_ref(Value* target) { Value x; x.kind = Kind::Pointer; x.ref_target = target; return x; }
    static Value make_record(std::string name) {
        Value x;
        x.kind = Kind::Record;
        x.rec = std::make_shared<RecordVal>();
        x.rec->type_name = std::move(name);
        return x;
    }
    static Value make_array(std::vector<Value> elems) {
        Value x;
        x.kind = Kind::Array;
        x.arr = std::make_shared<std::vector<Value>>(std::move(elems));
        return x;
    }

    std::string to_string() const {
        switch (kind) {
            case Kind::Void: return "void";
            case Kind::Int: return std::to_string(i);
            case Kind::Float: {
                std::ostringstream os;
                os << f;
                return os.str();
            }
            case Kind::Bool: return b ? "true" : "false";
            case Kind::String: return s;
            case Kind::Pointer: {
                std::ostringstream os;
                os << "0x" << std::hex << ptr;
                return os.str();
            }
            case Kind::Record: {
                std::ostringstream os;
                os << (rec ? rec->type_name : "record") << "{...}";
                return os.str();
            }
            case Kind::Array: {
                std::ostringstream os;
                os << "[";
                if (arr) {
                    for (size_t idx = 0; idx < arr->size(); ++idx) {
                        if (idx > 0) os << ", ";
                        os << (*arr)[idx].to_string();
                    }
                }
                os << "]";
                return os.str();
            }
        }
        return "";
    }
};

struct ReturnSignal { Value value; };
struct BreakSignal {};
struct ContinueSignal {};

class Env {
public:
    std::vector<std::unordered_map<std::string, Value>> scopes;

    Env() { scopes.emplace_back(); }
    void push() { scopes.emplace_back(); }
    void pop() { if (scopes.size() > 1) scopes.pop_back(); }

    void define(const std::string& name, Value v) {
        scopes.back()[name] = std::move(v);
    }

    Value* lookup(const std::string& name) {
        for (auto it = scopes.rbegin(); it != scopes.rend(); ++it) {
            auto f = it->find(name);
            if (f != it->end()) return &f->second;
        }
        return nullptr;
    }
};

class Interpreter {
    std::unordered_map<std::string, const FuncDecl*> funcs_;
    std::unordered_map<std::string, const DataDecl*> records_;
    std::unordered_map<uint64_t, std::vector<uint8_t>> heap_;
    uint64_t next_addr_ = 0x10000;

    static int64_t wrap_int(int64_t v, const Type& t) {
        switch (t.kind) {
            case TypeKind::Int8:   return static_cast<int8_t>(v);
            case TypeKind::Int16:  return static_cast<int16_t>(v);
            case TypeKind::Int32:  return static_cast<int32_t>(v);
            case TypeKind::UInt8:  return static_cast<uint8_t>(v);
            case TypeKind::UInt16: return static_cast<uint16_t>(v);
            case TypeKind::UInt32: return static_cast<uint32_t>(v);
            default: return v;
        }
    }

    static Value apply_compound(TokenKind op, const Value& cur, const Value& rhs, const Type& t) {
        if (op == TokenKind::Eq) {
            if (cur.kind == Value::Kind::Int && rhs.kind == Value::Kind::Int) {
                return Value::make_int(wrap_int(rhs.i, t));
            }
            return rhs;
        }
        if (cur.kind == Value::Kind::Float || rhs.kind == Value::Kind::Float) {
            double a = (cur.kind == Value::Kind::Float) ? cur.f : static_cast<double>(cur.i);
            double b = (rhs.kind == Value::Kind::Float) ? rhs.f : static_cast<double>(rhs.i);
            switch (op) {
                case TokenKind::PlusEq:  return Value::make_float(a + b);
                case TokenKind::MinusEq: return Value::make_float(a - b);
                case TokenKind::StarEq:  return Value::make_float(a * b);
                case TokenKind::SlashEq:
                    if (b == 0.0) throw std::runtime_error("division by zero");
                    return Value::make_float(a / b);
                default: break;
            }
        }
        int64_t a = cur.i, b = rhs.i;
        switch (op) {
            case TokenKind::PlusEq:  return Value::make_int(wrap_int(static_cast<int64_t>(static_cast<uint64_t>(a) + static_cast<uint64_t>(b)), t));
            case TokenKind::MinusEq: return Value::make_int(wrap_int(static_cast<int64_t>(static_cast<uint64_t>(a) - static_cast<uint64_t>(b)), t));
            case TokenKind::StarEq:  return Value::make_int(wrap_int(static_cast<int64_t>(static_cast<uint64_t>(a) * static_cast<uint64_t>(b)), t));
            case TokenKind::SlashEq:
                if (b == 0) throw std::runtime_error("integer division by zero");
                return Value::make_int(wrap_int(a / b, t));
            case TokenKind::PercentEq:
                if (b == 0) throw std::runtime_error("integer modulo by zero");
                return Value::make_int(wrap_int(a % b, t));
            default: break;
        }
        return rhs;
    }

public:
    explicit Interpreter(const Program& prog) {
        for (const auto& r : prog.records) records_[r.name] = &r;
        for (const auto& f : prog.functions) funcs_[f.name] = &f;
    }

    Value eval_expr(const Expr& expr, Env& env) {
        if (auto* e = dynamic_cast<const IntLitExpr*>(&expr)) {
            return Value::make_int(e->value);
        }
        if (auto* e = dynamic_cast<const FloatLitExpr*>(&expr)) {
            return Value::make_float(e->value);
        }
        if (auto* e = dynamic_cast<const BoolLitExpr*>(&expr)) {
            return Value::make_bool(e->value);
        }
        if (auto* e = dynamic_cast<const StringLitExpr*>(&expr)) {
            return Value::make_string(e->value);
        }
        if (auto* e = dynamic_cast<const InterpStringExpr*>(&expr)) {
            std::string out;
            for (const auto& p : e->parts) {
                if (p.is_expr) out += eval_expr(*p.expr, env).to_string();
                else out += p.text;
            }
            return Value::make_string(std::move(out));
        }
        if (auto* e = dynamic_cast<const IdentExpr*>(&expr)) {
            Value* v = env.lookup(e->name);
            if (!v) throw std::runtime_error("undefined variable '" + e->name + "'");
            return *v;
        }
        if (auto* e = dynamic_cast<const RefExpr*>(&expr)) {
            Value* v = env.lookup(e->target_name);
            if (!v) throw std::runtime_error("undefined ref target '" + e->target_name + "'");
            return Value::make_ref(v);
        }
        if (auto* e = dynamic_cast<const UnaryExpr*>(&expr)) {
            Value v = eval_expr(*e->operand, env);
            if (e->op == TokenKind::Minus) {
                if (v.kind == Value::Kind::Float) return Value::make_float(-v.f);
                return Value::make_int(wrap_int(-v.i, e->inferred_type));
            }
            if (e->op == TokenKind::Bang) {
                return Value::make_bool(!v.b);
            }
        }
        if (auto* e = dynamic_cast<const BinaryExpr*>(&expr)) {
            if (e->op == TokenKind::AmpAmp) {
                Value l = eval_expr(*e->lhs, env);
                if (!l.b) return Value::make_bool(false);
                return Value::make_bool(eval_expr(*e->rhs, env).b);
            }
            if (e->op == TokenKind::PipePipe) {
                Value l = eval_expr(*e->lhs, env);
                if (l.b) return Value::make_bool(true);
                return Value::make_bool(eval_expr(*e->rhs, env).b);
            }
            Value l = eval_expr(*e->lhs, env);
            Value r = eval_expr(*e->rhs, env);

            if (l.kind == Value::Kind::String && r.kind == Value::Kind::String) {
                if (e->op == TokenKind::Plus) return Value::make_string(l.s + r.s);
                if (e->op == TokenKind::EqEq) return Value::make_bool(l.s == r.s);
                if (e->op == TokenKind::BangEq) return Value::make_bool(l.s != r.s);
            }
            if (l.kind == Value::Kind::Bool && r.kind == Value::Kind::Bool) {
                if (e->op == TokenKind::EqEq) return Value::make_bool(l.b == r.b);
                if (e->op == TokenKind::BangEq) return Value::make_bool(l.b != r.b);
            }
            if (l.kind == Value::Kind::Float || r.kind == Value::Kind::Float) {
                double a = (l.kind == Value::Kind::Float) ? l.f : static_cast<double>(l.i);
                double b = (r.kind == Value::Kind::Float) ? r.f : static_cast<double>(r.i);
                switch (e->op) {
                    case TokenKind::Plus:   return Value::make_float(a + b);
                    case TokenKind::Minus:  return Value::make_float(a - b);
                    case TokenKind::Star:   return Value::make_float(a * b);
                    case TokenKind::Slash:
                        if (b == 0.0) throw std::runtime_error("division by zero");
                        return Value::make_float(a / b);
                    case TokenKind::EqEq:   return Value::make_bool(a == b);
                    case TokenKind::BangEq: return Value::make_bool(a != b);
                    case TokenKind::Lt:     return Value::make_bool(a < b);
                    case TokenKind::LtEq:   return Value::make_bool(a <= b);
                    case TokenKind::Gt:     return Value::make_bool(a > b);
                    case TokenKind::GtEq:   return Value::make_bool(a >= b);
                    default: break;
                }
            }
            int64_t a = l.i, b = r.i;
            switch (e->op) {
                case TokenKind::Plus:
                    return Value::make_int(wrap_int(static_cast<int64_t>(static_cast<uint64_t>(a) + static_cast<uint64_t>(b)), e->inferred_type));
                case TokenKind::Minus:
                    return Value::make_int(wrap_int(static_cast<int64_t>(static_cast<uint64_t>(a) - static_cast<uint64_t>(b)), e->inferred_type));
                case TokenKind::Star:
                    return Value::make_int(wrap_int(static_cast<int64_t>(static_cast<uint64_t>(a) * static_cast<uint64_t>(b)), e->inferred_type));
                case TokenKind::Slash:
                    if (b == 0) throw std::runtime_error("integer division by zero");
                    return Value::make_int(wrap_int(a / b, e->inferred_type));
                case TokenKind::Percent:
                    if (b == 0) throw std::runtime_error("integer modulo by zero");
                    return Value::make_int(wrap_int(a % b, e->inferred_type));
                case TokenKind::EqEq:   return Value::make_bool(a == b);
                case TokenKind::BangEq: return Value::make_bool(a != b);
                case TokenKind::Lt:     return Value::make_bool(a < b);
                case TokenKind::LtEq:   return Value::make_bool(a <= b);
                case TokenKind::Gt:     return Value::make_bool(a > b);
                case TokenKind::GtEq:   return Value::make_bool(a >= b);
                default: break;
            }
        }
        if (auto* e = dynamic_cast<const ArrayLitExpr*>(&expr)) {
            std::vector<Value> elems;
            elems.reserve(e->elements.size());
            for (const auto& el : e->elements) elems.push_back(eval_expr(*el, env));
            return Value::make_array(std::move(elems));
        }
        if (auto* e = dynamic_cast<const IndexExpr*>(&expr)) {
            Value arr = eval_expr(*e->object, env);
            Value idx = eval_expr(*e->index, env);
            if (arr.kind != Value::Kind::Array || !arr.arr) {
                throw std::runtime_error("cannot index non-array value");
            }
            if (idx.i < 0 || static_cast<size_t>(idx.i) >= arr.arr->size()) {
                throw std::runtime_error("array index out of bounds: " + std::to_string(idx.i));
            }
            return (*arr.arr)[static_cast<size_t>(idx.i)];
        }
        if (auto* e = dynamic_cast<const FieldAccessExpr*>(&expr)) {
            Value obj = eval_expr(*e->object, env);
            if (e->field == "len") {
                if (obj.kind == Value::Kind::Array && obj.arr) {
                    return Value::make_int(static_cast<int64_t>(obj.arr->size()));
                }
                if (obj.kind == Value::Kind::String) {
                    return Value::make_int(static_cast<int64_t>(obj.s.size()));
                }
            }
            if (obj.kind == Value::Kind::Record && obj.rec) {
                auto it = obj.rec->fields.find(e->field);
                if (it != obj.rec->fields.end()) return it->second;
            }
            throw std::runtime_error("unknown field '" + e->field + "'");
        }
        if (auto* e = dynamic_cast<const MethodCallExpr*>(&expr)) {
            std::string fn_key = e->resolved_class + "__" + e->method;
            auto fit = funcs_.find(fn_key);
            if (fit == funcs_.end()) {
                throw std::runtime_error("unknown method '" + fn_key + "'");
            }
            const FuncDecl* fn = fit->second;
            std::vector<Value> arg_vals;
            arg_vals.reserve(e->args.size() + 1);
            arg_vals.push_back(eval_expr(*e->object, env));
            for (const auto& a : e->args) arg_vals.push_back(eval_expr(*a, env));
            Env fn_env;
            for (size_t i = 0; i < fn->params.size() && i < arg_vals.size(); ++i) {
                fn_env.define(fn->params[i].name, std::move(arg_vals[i]));
            }
            try {
                exec_block(fn->body, fn_env);
            } catch (ReturnSignal& ret) {
                return ret.value;
            }
            return Value::make_void();
        }
        if (auto* e = dynamic_cast<const CallExpr*>(&expr)) {
            if (e->callee == "print") {
                for (size_t i = 0; i < e->args.size(); ++i) {
                    if (i > 0) std::cout << " ";
                    std::cout << eval_expr(*e->args[i], env).to_string();
                }
                std::cout << "\n";
                return Value::make_void();
            }
            if (e->callee == "assert") {
                Value cond = eval_expr(*e->args[0], env);
                if (!cond.b) {
                    throw std::runtime_error("assertion failed at line " + std::to_string(e->loc.line));
                }
                return Value::make_void();
            }
            if (e->callee == "assert_eq") {
                Value a = eval_expr(*e->args[0], env);
                Value b = eval_expr(*e->args[1], env);
                bool eq = false;
                if (a.kind == b.kind) {
                    switch (a.kind) {
                        case Value::Kind::Int:    eq = (a.i == b.i); break;
                        case Value::Kind::Float:  eq = (std::fabs(a.f - b.f) <= 1e-9); break;
                        case Value::Kind::Bool:   eq = (a.b == b.b); break;
                        case Value::Kind::String: eq = (a.s == b.s); break;
                        default:                  eq = (a.to_string() == b.to_string()); break;
                    }
                } else if ((a.kind == Value::Kind::Int || a.kind == Value::Kind::Float) &&
                           (b.kind == Value::Kind::Int || b.kind == Value::Kind::Float)) {
                    double da = (a.kind == Value::Kind::Float) ? a.f : static_cast<double>(a.i);
                    double db = (b.kind == Value::Kind::Float) ? b.f : static_cast<double>(b.i);
                    eq = (std::fabs(da - db) <= 1e-9);
                }
                if (!eq) {
                    throw std::runtime_error("assert_eq failed at line " + std::to_string(e->loc.line) +
                                             ": got " + a.to_string() + ", expected " + b.to_string());
                }
                return Value::make_void();
            }
            if (e->callee == "len") {
                Value arg = eval_expr(*e->args[0], env);
                if (arg.kind == Value::Kind::Array && arg.arr) {
                    return Value::make_int(static_cast<int64_t>(arg.arr->size()));
                }
                if (arg.kind == Value::Kind::String) {
                    return Value::make_int(static_cast<int64_t>(arg.s.size()));
                }
                throw std::runtime_error("len() expects an array or string");
            }
            if (e->callee == "alloc") {
                int64_t bytes = e->args.empty() ? 8 : eval_expr(*e->args[0], env).i;
                if (bytes < 0) bytes = 0;
                uint64_t addr = next_addr_;
                next_addr_ += static_cast<uint64_t>((bytes + 15) & ~15LL) + 16;
                heap_[addr] = std::vector<uint8_t>(static_cast<size_t>(bytes), 0);
                return Value::make_ptr(addr);
            }
            if (e->callee == "free") {
                uint64_t addr = eval_expr(*e->args[0], env).ptr;
                heap_.erase(addr);
                return Value::make_void();
            }
            if (e->callee == "write") {
                Value p = eval_expr(*e->args[0], env);
                Value val = eval_expr(*e->args[1], env);
                if (p.ref_target) {
                    *p.ref_target = val;
                    return Value::make_void();
                }
                auto it = heap_.find(p.ptr);
                if (it == heap_.end() || it->second.size() < 4) {
                    throw std::runtime_error("invalid memory write");
                }
                if (it->second.size() >= 8) {
                    std::memcpy(it->second.data(), &val.i, sizeof(int64_t));
                } else {
                    int32_t v32 = static_cast<int32_t>(val.i);
                    std::memcpy(it->second.data(), &v32, sizeof(int32_t));
                }
                return Value::make_void();
            }
            if (e->callee == "read") {
                Value p = eval_expr(*e->args[0], env);
                if (p.ref_target) {
                    return *p.ref_target;
                }
                auto it = heap_.find(p.ptr);
                if (it == heap_.end() || it->second.size() < 4) {
                    throw std::runtime_error("invalid memory read");
                }
                if (it->second.size() >= 8) {
                    int64_t val = 0;
                    std::memcpy(&val, it->second.data(), sizeof(int64_t));
                    return Value::make_int(val);
                } else {
                    int32_t v32 = 0;
                    std::memcpy(&v32, it->second.data(), sizeof(int32_t));
                    return Value::make_int(v32);
                }
            }
            if (e->is_record_ctor || records_.count(e->callee)) {
                const DataDecl* rec = records_.at(e->callee);
                Value rv = Value::make_record(rec->name);
                for (size_t i = 0; i < rec->fields.size() && i < e->args.size(); ++i) {
                    rv.rec->fields[rec->fields[i].name] = eval_expr(*e->args[i], env);
                }
                return rv;
            }
            auto fit = funcs_.find(e->callee);
            if (fit == funcs_.end()) {
                throw std::runtime_error("unknown function '" + e->callee + "'");
            }
            const FuncDecl* fn = fit->second;
            if (fn->is_extern) {
                throw std::runtime_error("cannot invoke extern DLL function '" + fn->name + "' in interpreter");
            }
            std::vector<Value> arg_vals;
            arg_vals.reserve(e->args.size());
            for (const auto& a : e->args) arg_vals.push_back(eval_expr(*a, env));

            Env fn_env;
            for (size_t i = 0; i < fn->params.size() && i < arg_vals.size(); ++i) {
                fn_env.define(fn->params[i].name, std::move(arg_vals[i]));
            }
            try {
                exec_block(fn->body, fn_env);
            } catch (ReturnSignal& ret) {
                return ret.value;
            }
            return Value::make_void();
        }
        return Value::make_void();
    }

    void exec_stmt(const Stmt& stmt, Env& env) {
        if (auto* s = dynamic_cast<const VarDeclStmt*>(&stmt)) {
            Value v = eval_expr(*s->init, env);
            if (v.kind == Value::Kind::Int) v.i = wrap_int(v.i, s->resolved_type);
            env.define(s->name, std::move(v));
            return;
        }
        if (auto* s = dynamic_cast<const AssignStmt*>(&stmt)) {
            Value* cur = env.lookup(s->target);
            if (!cur) throw std::runtime_error("undefined variable '" + s->target + "'");
            Value rhs = eval_expr(*s->value, env);
            *cur = apply_compound(s->op, *cur, rhs, s->target_type);
            return;
        }
        if (auto* s = dynamic_cast<const FieldAssignStmt*>(&stmt)) {
            Value obj = eval_expr(*s->object, env);
            if (obj.kind != Value::Kind::Record || !obj.rec) {
                throw std::runtime_error("field assignment on non-record");
            }
            Value rhs = eval_expr(*s->value, env);
            Value& cur = obj.rec->fields[s->field];
            cur = apply_compound(s->op, cur, rhs, s->field_type);
            return;
        }
        if (auto* s = dynamic_cast<const IndexAssignStmt*>(&stmt)) {
            Value arr = eval_expr(*s->object, env);
            Value idx = eval_expr(*s->index, env);
            if (arr.kind != Value::Kind::Array || !arr.arr) {
                throw std::runtime_error("index assignment on non-array");
            }
            if (idx.i < 0 || static_cast<size_t>(idx.i) >= arr.arr->size()) {
                throw std::runtime_error("array index out of bounds: " + std::to_string(idx.i));
            }
            Value rhs = eval_expr(*s->value, env);
            Value& cur = (*arr.arr)[static_cast<size_t>(idx.i)];
            cur = apply_compound(s->op, cur, rhs, s->elem_type);
            return;
        }
        if (dynamic_cast<const BreakStmt*>(&stmt)) {
            throw BreakSignal{};
        }
        if (dynamic_cast<const ContinueStmt*>(&stmt)) {
            throw ContinueSignal{};
        }
        if (auto* s = dynamic_cast<const ReturnStmt*>(&stmt)) {
            Value v = s->value ? eval_expr(*s->value, env) : Value::make_void();
            throw ReturnSignal{std::move(v)};
        }
        if (auto* s = dynamic_cast<const IfStmt*>(&stmt)) {
            Value c = eval_expr(*s->condition, env);
            if (c.b) {
                env.push();
                exec_block(s->then_body, env);
                env.pop();
            } else if (!s->else_body.empty()) {
                env.push();
                exec_block(s->else_body, env);
                env.pop();
            }
            return;
        }
        if (auto* s = dynamic_cast<const RepeatStmt*>(&stmt)) {
            int64_t n = eval_expr(*s->count, env).i;
            for (int64_t i = 0; i < n; ++i) {
                env.push();
                if (!s->iter_var.empty()) env.define(s->iter_var, Value::make_int(i));
                try {
                    exec_block(s->body, env);
                } catch (BreakSignal&) {
                    env.pop();
                    break;
                } catch (ContinueSignal&) {
                    env.pop();
                    continue;
                }
                env.pop();
            }
            return;
        }
        if (auto* s = dynamic_cast<const WhileStmt*>(&stmt)) {
            while (eval_expr(*s->condition, env).b) {
                env.push();
                try {
                    exec_block(s->body, env);
                } catch (BreakSignal&) {
                    env.pop();
                    break;
                } catch (ContinueSignal&) {
                    env.pop();
                    continue;
                }
                env.pop();
            }
            return;
        }
        if (auto* s = dynamic_cast<const MemoryBlockStmt*>(&stmt)) {
            env.push();
            exec_block(s->body, env);
            env.pop();
            return;
        }
        if (auto* s = dynamic_cast<const ExprStmt*>(&stmt)) {
            eval_expr(*s->expr, env);
            return;
        }
    }

    void exec_block(const std::vector<StmtPtr>& stmts, Env& env) {
        for (const auto& s : stmts) exec_stmt(*s, env);
    }
};

} // namespace

RunResult run_program(const Program& prog) {
    RunResult res;
    if (!prog.entry) {
        res.exit_code = 1;
        res.error = "program has no entry block";
        return res;
    }
    try {
        Interpreter interp(prog);
        Env env;
        interp.exec_block(prog.entry->body, env);
    } catch (const ReturnSignal&) {
        // clean exit from entry
    } catch (const std::exception& e) {
        res.exit_code = 1;
        res.error = e.what();
    }
    return res;
}

TestReport run_tests(const Program& prog, const std::string& file_label) {
    TestReport report;
    bool found_any = false;
    for (const auto& fn : prog.functions) {
        if (fn.name.rfind("test_", 0) != 0) continue;
        if (!fn.params.empty()) continue;
        found_any = true;
        try {
            Interpreter interp(prog);
            Env env;
            try {
                interp.exec_block(fn.body, env);
            } catch (const ReturnSignal&) {}
            std::cout << "  [PASS] " << file_label << " :: " << fn.name << "\n";
            ++report.passed;
        } catch (const std::exception& e) {
            std::cout << "  [FAIL] " << file_label << " :: " << fn.name << " (" << e.what() << ")\n";
            ++report.failed;
        }
    }
    if (!found_any && prog.entry) {
        auto rr = run_program(prog);
        if (rr.exit_code == 0 && rr.error.empty()) {
            std::cout << "  [PASS] " << file_label << " :: entry\n";
            ++report.passed;
        } else {
            std::cout << "  [FAIL] " << file_label << " :: entry (" << rr.error << ")\n";
            ++report.failed;
        }
    }
    return report;
}

int run_repl() {
    std::cout << "Nesove REPL v0.2  (type :quit or :exit to leave, :clear to reset)\n";
    std::string decls_buf;
    std::string stmts_buf;
    std::string line;

    while (true) {
        std::cout << "ns> " << std::flush;
        if (!std::getline(std::cin, line)) break;
        if (!line.empty() && line.back() == '\r') line.pop_back();

        size_t first = line.find_first_not_of(" \t");
        if (first == std::string::npos) continue;
        std::string trimmed = line.substr(first);

        if (trimmed == ":quit" || trimmed == ":exit") break;
        if (trimmed == ":clear") {
            decls_buf.clear();
            stmts_buf.clear();
            std::cout << "(state cleared)\n";
            continue;
        }

        // Accumulate multi-line blocks when braces are open
        int depth = 0;
        for (char c : trimmed) {
            if (c == '{') ++depth;
            else if (c == '}') --depth;
        }
        std::string input = trimmed;
        while (depth > 0) {
            std::cout << "..> " << std::flush;
            std::string more;
            if (!std::getline(std::cin, more)) break;
            if (!more.empty() && more.back() == '\r') more.pop_back();
            for (char c : more) {
                if (c == '{') ++depth;
                else if (c == '}') --depth;
            }
            input += "\n" + more;
        }

        bool is_top_decl = (input.rfind("func ", 0) == 0 ||
                            input.rfind("portable ", 0) == 0 ||
                            input.rfind("data ", 0) == 0);

        std::string candidate_decls = is_top_decl ? (decls_buf + input + "\n") : decls_buf;
        std::string candidate_stmts = stmts_buf;
        std::string run_stmt;

        if (!is_top_decl) {
            bool is_stmt = (input.rfind("var ", 0) == 0 ||
                            input.rfind("val ", 0) == 0 ||
                            input.rfind("if ", 0) == 0 ||
                            input.rfind("while ", 0) == 0 ||
                            input.rfind("repeat ", 0) == 0 ||
                            input.rfind("memory ", 0) == 0 ||
                            input.rfind("print(", 0) == 0 ||
                            input.find(":=") != std::string::npos ||
                            input.find('=') != std::string::npos);
            if (is_stmt) {
                run_stmt = input;
            } else {
                run_stmt = "print(" + input + ")";
            }
        }

        std::string full_src = candidate_decls + "entry {\n" + candidate_stmts;
        if (!run_stmt.empty()) full_src += "    " + run_stmt + "\n";
        full_src += "}\n";

        auto lr = lex(full_src);
        if (!lr.errors.empty()) {
            for (const auto& e : lr.errors) std::cerr << "lex error: " << e << "\n";
            continue;
        }
        auto pr = parse(lr.tokens);
        if (!pr.errors.empty()) {
            for (const auto& e : pr.errors) std::cerr << "parse error: " << e << "\n";
            continue;
        }
        auto sr = analyze(pr.program);
        if (!sr.errors.empty()) {
            for (const auto& e : sr.errors) std::cerr << "type error: " << e << "\n";
            continue;
        }

        if (is_top_decl) {
            decls_buf = candidate_decls;
        } else {
            // Execute only the newly added statement on top of persisted state by re-running silently?
            // Simpler: execute full program, suppressing prints from earlier stmts_buf only if needed.
            // To avoid re-printing old print() statements, we only persist non-print state statements!
            auto rr = run_program(pr.program);
            if (!rr.error.empty()) {
                std::cerr << "runtime error: " << rr.error << "\n";
            } else if (run_stmt.rfind("print(", 0) != 0) {
                stmts_buf += "    " + run_stmt + "\n";
            }
        }
    }
    return 0;
}

} // namespace nesove
