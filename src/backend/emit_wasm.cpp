#include "emit_wasm.hpp"
#include <cstring>
#include <unordered_map>

namespace nesove {

namespace {

// WebAssembly binary value types
constexpr uint8_t kWasmI32 = 0x7F;
constexpr uint8_t kWasmI64 = 0x7E;
constexpr uint8_t kWasmF64 = 0x7C;

void put_uleb(std::vector<uint8_t>& out, uint64_t v) {
    do {
        uint8_t b = static_cast<uint8_t>(v & 0x7F);
        v >>= 7;
        if (v != 0) b |= 0x80;
        out.push_back(b);
    } while (v != 0);
}

void put_sleb(std::vector<uint8_t>& out, int64_t v) {
    bool more = true;
    while (more) {
        uint8_t b = static_cast<uint8_t>(v & 0x7F);
        v >>= 7;
        bool sign_bit = (b & 0x40) != 0;
        if ((v == 0 && !sign_bit) || (v == -1 && sign_bit)) {
            more = false;
        } else {
            b |= 0x80;
        }
        out.push_back(b);
    }
}

void put_str(std::vector<uint8_t>& out, const std::string& s) {
    put_uleb(out, s.size());
    for (char c : s) out.push_back(static_cast<uint8_t>(c));
}

void put_section(std::vector<uint8_t>& mod, uint8_t id, const std::vector<uint8_t>& payload) {
    mod.push_back(id);
    put_uleb(mod, payload.size());
    mod.insert(mod.end(), payload.begin(), payload.end());
}

uint8_t wasm_val_type(const Type& t) {
    if (t.is_float()) return kWasmF64;
    if (t.is_64bit_int()) return kWasmI64;
    return kWasmI32;
}

class WasmEmitter {
public:
    WasmEmitResult emit(const Program& prog) {
        // Reserve import indices: 0 = env.print_i32, 1 = env.print_f64
        func_indices_["__print_i32"] = 0;
        func_indices_["__print_f64"] = 1;

        uint32_t next_fn_idx = 2;
        for (const auto& fn : prog.functions) {
            if (fn.is_extern) {
                return {{}, "WebAssembly target rejects native-only 'extern func' (" + fn.name + ")"};
            }
            func_indices_[fn.name] = next_fn_idx++;
        }
        bool has_entry = prog.entry.has_value();
        uint32_t entry_idx = next_fn_idx;
        if (has_entry) func_indices_["entry"] = entry_idx;

        // 1. Type Section
        // Type 0: (i32) -> ()
        // Type 1: (f64) -> ()
        std::vector<std::vector<uint8_t>> types;
        auto add_func_type = [&](const std::vector<uint8_t>& params, const std::vector<uint8_t>& results) -> uint32_t {
            std::vector<uint8_t> sig;
            sig.push_back(0x60);
            put_uleb(sig, params.size());
            for (uint8_t p : params) sig.push_back(p);
            put_uleb(sig, results.size());
            for (uint8_t r : results) sig.push_back(r);
            types.push_back(std::move(sig));
            return static_cast<uint32_t>(types.size() - 1);
        };

        uint32_t t_print_i32 = add_func_type({kWasmI32}, {});
        uint32_t t_print_f64 = add_func_type({kWasmF64}, {});

        std::vector<uint32_t> fn_type_indices;
        for (const auto& fn : prog.functions) {
            std::vector<uint8_t> ps;
            for (const auto& p : fn.params) ps.push_back(wasm_val_type(p.type));
            std::vector<uint8_t> rs;
            if (fn.return_type.kind != TypeKind::Void) rs.push_back(wasm_val_type(fn.return_type));
            fn_type_indices.push_back(add_func_type(ps, rs));
        }
        if (has_entry) {
            fn_type_indices.push_back(add_func_type({}, {}));
        }

        // 2. Compile function bodies
        std::vector<std::vector<uint8_t>> bodies;
        for (const auto& fn : prog.functions) {
            bodies.push_back(emit_func_body(fn.params, fn.body));
            if (!error_.empty()) return {{}, error_};
        }
        if (has_entry) {
            bodies.push_back(emit_func_body({}, prog.entry->body));
            if (!error_.empty()) return {{}, error_};
        }

        // Assemble module
        std::vector<uint8_t> mod = {0x00, 0x61, 0x73, 0x6D, 0x01, 0x00, 0x00, 0x00};

        // Type section (id 1)
        {
            std::vector<uint8_t> sec;
            put_uleb(sec, types.size());
            for (const auto& t : types) sec.insert(sec.end(), t.begin(), t.end());
            put_section(mod, 1, sec);
        }

        // Import section (id 2)
        {
            std::vector<uint8_t> sec;
            put_uleb(sec, 2);
            put_str(sec, "env"); put_str(sec, "print_i32"); sec.push_back(0x00); put_uleb(sec, t_print_i32);
            put_str(sec, "env"); put_str(sec, "print_f64"); sec.push_back(0x00); put_uleb(sec, t_print_f64);
            put_section(mod, 2, sec);
        }

        // Function section (id 3)
        {
            std::vector<uint8_t> sec;
            put_uleb(sec, fn_type_indices.size());
            for (uint32_t ti : fn_type_indices) put_uleb(sec, ti);
            put_section(mod, 3, sec);
        }

        // Export section (id 7)
        {
            std::vector<uint8_t> sec;
            uint32_t count = static_cast<uint32_t>(prog.functions.size()) + (has_entry ? 1 : 0);
            put_uleb(sec, count);
            for (const auto& fn : prog.functions) {
                put_str(sec, fn.name);
                sec.push_back(0x00); // func export
                put_uleb(sec, func_indices_[fn.name]);
            }
            if (has_entry) {
                put_str(sec, "entry");
                sec.push_back(0x00);
                put_uleb(sec, entry_idx);
            }
            put_section(mod, 7, sec);
        }

        // Code section (id 10)
        {
            std::vector<uint8_t> sec;
            put_uleb(sec, bodies.size());
            for (const auto& b : bodies) {
                put_uleb(sec, b.size());
                sec.insert(sec.end(), b.begin(), b.end());
            }
            put_section(mod, 10, sec);
        }

        return {std::move(mod), ""};
    }

private:
    std::unordered_map<std::string, uint32_t> func_indices_;
    std::unordered_map<std::string, uint32_t> locals_;
    std::vector<uint8_t> extra_local_types_;
    std::vector<uint8_t> body_;
    std::string error_;

    uint32_t alloc_local(const std::string& name, uint8_t wasm_type) {
        uint32_t idx = static_cast<uint32_t>(locals_.size());
        locals_[name] = idx;
        extra_local_types_.push_back(wasm_type);
        return idx;
    }

    std::vector<uint8_t> emit_func_body(const std::vector<ParamDecl>& params, const std::vector<StmtPtr>& stmts) {
        locals_.clear();
        extra_local_types_.clear();
        body_.clear();

        for (size_t i = 0; i < params.size(); ++i) {
            locals_[params[i].name] = static_cast<uint32_t>(i);
        }
        for (const auto& s : stmts) {
            emit_stmt(*s);
            if (!error_.empty()) return {};
        }
        body_.push_back(0x0B); // end

        std::vector<uint8_t> full;
        put_uleb(full, extra_local_types_.size());
        for (uint8_t lt : extra_local_types_) {
            put_uleb(full, 1);
            full.push_back(lt);
        }
        full.insert(full.end(), body_.begin(), body_.end());
        return full;
    }

    void emit_stmt(const Stmt& stmt) {
        if (auto* vd = dynamic_cast<const VarDeclStmt*>(&stmt)) {
            uint32_t idx = alloc_local(vd->name, wasm_val_type(vd->resolved_type));
            emit_expr(*vd->init);
            body_.push_back(0x21); // local.set
            put_uleb(body_, idx);
            return;
        }
        if (auto* as = dynamic_cast<const AssignStmt*>(&stmt)) {
            uint32_t idx = locals_[as->target];
            if (as->op == TokenKind::Eq) {
                emit_expr(*as->value);
            } else {
                body_.push_back(0x20); put_uleb(body_, idx); // local.get
                emit_expr(*as->value);
                if (as->target_type.is_float()) {
                    if (as->op == TokenKind::PlusEq)  body_.push_back(0xA0);
                    if (as->op == TokenKind::MinusEq) body_.push_back(0xA1);
                    if (as->op == TokenKind::StarEq)  body_.push_back(0xA2);
                    if (as->op == TokenKind::SlashEq) body_.push_back(0xA3);
                } else {
                    if (as->op == TokenKind::PlusEq)    body_.push_back(0x6A);
                    if (as->op == TokenKind::MinusEq)   body_.push_back(0x6B);
                    if (as->op == TokenKind::StarEq)    body_.push_back(0x6C);
                    if (as->op == TokenKind::SlashEq)   body_.push_back(0x6D);
                    if (as->op == TokenKind::PercentEq) body_.push_back(0x6F);
                }
            }
            body_.push_back(0x21); put_uleb(body_, idx);
            return;
        }
        if (auto* ret = dynamic_cast<const ReturnStmt*>(&stmt)) {
            if (ret->value) emit_expr(*ret->value);
            body_.push_back(0x0F); // return
            return;
        }
        if (auto* ifs = dynamic_cast<const IfStmt*>(&stmt)) {
            emit_expr(*ifs->condition);
            body_.push_back(0x04); body_.push_back(0x40); // if (void)
            for (const auto& s : ifs->then_body) emit_stmt(*s);
            if (!ifs->else_body.empty()) {
                body_.push_back(0x05); // else
                for (const auto& s : ifs->else_body) emit_stmt(*s);
            }
            body_.push_back(0x0B); // end
            return;
        }
        if (auto* rep = dynamic_cast<const RepeatStmt*>(&stmt)) {
            std::string iv = rep->iter_var.empty() ? "__rep_i" : rep->iter_var;
            uint32_t iv_idx = alloc_local(iv, kWasmI32);
            uint32_t lim_idx = alloc_local("__rep_lim_" + std::to_string(iv_idx), kWasmI32);
            emit_expr(*rep->count);
            body_.push_back(0x21); put_uleb(body_, lim_idx);
            body_.push_back(0x41); put_sleb(body_, 0);
            body_.push_back(0x21); put_uleb(body_, iv_idx);

            body_.push_back(0x02); body_.push_back(0x40); // block $break
            body_.push_back(0x03); body_.push_back(0x40); // loop $top
            body_.push_back(0x20); put_uleb(body_, iv_idx);
            body_.push_back(0x20); put_uleb(body_, lim_idx);
            body_.push_back(0x4E); // i32.ge_s
            body_.push_back(0x0D); put_uleb(body_, 1); // br_if $break

            for (const auto& s : rep->body) emit_stmt(*s);

            body_.push_back(0x20); put_uleb(body_, iv_idx);
            body_.push_back(0x41); put_sleb(body_, 1);
            body_.push_back(0x6A); // i32.add
            body_.push_back(0x21); put_uleb(body_, iv_idx);
            body_.push_back(0x0C); put_uleb(body_, 0); // br $top
            body_.push_back(0x0B); // end loop
            body_.push_back(0x0B); // end block
            return;
        }
        if (auto* wh = dynamic_cast<const WhileStmt*>(&stmt)) {
            body_.push_back(0x02); body_.push_back(0x40); // block
            body_.push_back(0x03); body_.push_back(0x40); // loop
            emit_expr(*wh->condition);
            body_.push_back(0x45); // i32.eqz
            body_.push_back(0x0D); put_uleb(body_, 1); // br_if break
            for (const auto& s : wh->body) emit_stmt(*s);
            body_.push_back(0x0C); put_uleb(body_, 0); // br loop
            body_.push_back(0x0B);
            body_.push_back(0x0B);
            return;
        }
        if (dynamic_cast<const MemoryBlockStmt*>(&stmt)) {
            error_ = "WebAssembly target rejects native-only 'memory' blocks";
            return;
        }
        if (auto* es = dynamic_cast<const ExprStmt*>(&stmt)) {
            if (auto* call = dynamic_cast<const CallExpr*>(es->expr.get())) {
                if (call->callee == "print" && call->args.size() == 1) {
                    emit_expr(*call->args[0]);
                    body_.push_back(0x10); // call
                    put_uleb(body_, call->args[0]->inferred_type.is_float() ? 1 : 0);
                    return;
                }
                if (call->callee == "assert" && call->args.size() == 1) {
                    emit_expr(*call->args[0]);
                    body_.push_back(0x45); // i32.eqz
                    body_.push_back(0x04); body_.push_back(0x40); // if (void)
                    body_.push_back(0x00); // unreachable (trap)
                    body_.push_back(0x0B); // end
                    return;
                }
                if (call->callee == "assert_eq" && call->args.size() == 2) {
                    bool is_flt = call->args[0]->inferred_type.is_float() || call->args[1]->inferred_type.is_float();
                    emit_expr(*call->args[0]);
                    emit_expr(*call->args[1]);
                    body_.push_back(is_flt ? 0x62 : 0x47); // f64.ne / i32.ne
                    body_.push_back(0x04); body_.push_back(0x40); // if (void)
                    body_.push_back(0x00); // unreachable (trap)
                    body_.push_back(0x0B); // end
                    return;
                }
            }
            emit_expr(*es->expr);
            if (es->expr->inferred_type.kind != TypeKind::Void) {
                body_.push_back(0x1A); // drop
            }
            return;
        }
    }

    void emit_expr(const Expr& expr) {
        if (auto* e = dynamic_cast<const IntLitExpr*>(&expr)) {
            body_.push_back(0x41);
            put_sleb(body_, e->value);
            return;
        }
        if (auto* e = dynamic_cast<const FloatLitExpr*>(&expr)) {
            body_.push_back(0x44); // f64.const
            uint8_t raw[8];
            std::memcpy(raw, &e->value, 8);
            for (int i = 0; i < 8; ++i) body_.push_back(raw[i]);
            return;
        }
        if (auto* e = dynamic_cast<const BoolLitExpr*>(&expr)) {
            body_.push_back(0x41);
            put_sleb(body_, e->value ? 1 : 0);
            return;
        }
        if (auto* e = dynamic_cast<const IdentExpr*>(&expr)) {
            body_.push_back(0x20);
            put_uleb(body_, locals_[e->name]);
            return;
        }
        if (auto* e = dynamic_cast<const UnaryExpr*>(&expr)) {
            if (e->op == TokenKind::Minus) {
                if (e->inferred_type.is_float()) {
                    emit_expr(*e->operand);
                    body_.push_back(0x9A); // f64.neg
                } else {
                    body_.push_back(0x41); put_sleb(body_, 0);
                    emit_expr(*e->operand);
                    body_.push_back(0x6B); // i32.sub
                }
            } else if (e->op == TokenKind::Bang) {
                emit_expr(*e->operand);
                body_.push_back(0x45); // i32.eqz
            }
            return;
        }
        if (auto* e = dynamic_cast<const BinaryExpr*>(&expr)) {
            bool is_flt = e->lhs->inferred_type.is_float() || e->rhs->inferred_type.is_float();
            emit_expr(*e->lhs);
            if (is_flt && !e->lhs->inferred_type.is_float()) body_.push_back(0xB7); // f64.convert_i32_s
            emit_expr(*e->rhs);
            if (is_flt && !e->rhs->inferred_type.is_float()) body_.push_back(0xB7);

            if (is_flt) {
                switch (e->op) {
                    case TokenKind::Plus:   body_.push_back(0xA0); break;
                    case TokenKind::Minus:  body_.push_back(0xA1); break;
                    case TokenKind::Star:   body_.push_back(0xA2); break;
                    case TokenKind::Slash:  body_.push_back(0xA3); break;
                    case TokenKind::EqEq:   body_.push_back(0x61); break;
                    case TokenKind::BangEq: body_.push_back(0x62); break;
                    case TokenKind::Lt:     body_.push_back(0x63); break;
                    case TokenKind::Gt:     body_.push_back(0x64); break;
                    case TokenKind::LtEq:   body_.push_back(0x65); break;
                    case TokenKind::GtEq:   body_.push_back(0x66); break;
                    default: break;
                }
            } else {
                switch (e->op) {
                    case TokenKind::Plus:     body_.push_back(0x6A); break;
                    case TokenKind::Minus:    body_.push_back(0x6B); break;
                    case TokenKind::Star:     body_.push_back(0x6C); break;
                    case TokenKind::Slash:    body_.push_back(0x6D); break;
                    case TokenKind::Percent:  body_.push_back(0x6F); break;
                    case TokenKind::EqEq:     body_.push_back(0x46); break;
                    case TokenKind::BangEq:   body_.push_back(0x47); break;
                    case TokenKind::Lt:       body_.push_back(0x48); break;
                    case TokenKind::Gt:       body_.push_back(0x4A); break;
                    case TokenKind::LtEq:     body_.push_back(0x4C); break;
                    case TokenKind::GtEq:     body_.push_back(0x4E); break;
                    case TokenKind::AmpAmp:   body_.push_back(0x71); break;
                    case TokenKind::PipePipe: body_.push_back(0x72); break;
                    default: break;
                }
            }
            return;
        }
        if (auto* e = dynamic_cast<const CallExpr*>(&expr)) {
            for (const auto& a : e->args) emit_expr(*a);
            body_.push_back(0x10); // call
            put_uleb(body_, func_indices_[e->callee]);
            return;
        }
    }
};

} // namespace

WasmEmitResult emit_wasm(const Program& program) {
    WasmEmitter em;
    return em.emit(program);
}

} // namespace nesove
