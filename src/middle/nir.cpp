#include "middle/nir.hpp"
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace nesove {

namespace {

class NirLowerer {
public:
    NirModule lower(const Program& prog) {
        NirModule mod;
        mod.records = prog.records;
        for (const auto& fn : prog.functions) {
            mod.functions.push_back(lower_func(fn));
        }
        if (prog.entry.has_value()) {
            FuncDecl entry_fn;
            entry_fn.name = "__nesove_entry";
            entry_fn.return_type = Type::make(TypeKind::Void);
            NirFunction nf;
            nf.name = entry_fn.name;
            nf.return_type = entry_fn.return_type;
            cur_fn_ = &nf;
            next_reg_ = 0;
            next_lbl_ = 0;
            var_slots_.clear();
            new_block("entry");
            for (const auto& s : prog.entry->body) lower_stmt(*s);
            if (!block_terminated()) {
                NirInst r; r.op = NirOp::Ret; r.type = Type::make(TypeKind::Void);
                emit(r);
            }
            mod.functions.push_back(std::move(nf));
        }
        return mod;
    }

private:
    NirFunction* cur_fn_ = nullptr;
    size_t cur_bb_ = 0;
    int next_reg_ = 0;
    int next_lbl_ = 0;
    std::unordered_map<std::string, int> var_slots_;

    int fresh_reg() { return next_reg_++; }
    std::string fresh_label(const std::string& prefix) {
        return prefix + "." + std::to_string(next_lbl_++);
    }
    void new_block(const std::string& label) {
        NirBlock bb;
        bb.label = label;
        cur_fn_->blocks.push_back(std::move(bb));
        cur_bb_ = cur_fn_->blocks.size() - 1;
    }
    void emit(const NirInst& inst) {
        cur_fn_->blocks[cur_bb_].insts.push_back(inst);
    }
    bool block_terminated() const {
        const auto& insts = cur_fn_->blocks[cur_bb_].insts;
        if (insts.empty()) return false;
        NirOp op = insts.back().op;
        return op == NirOp::Br || op == NirOp::CondBr || op == NirOp::Ret;
    }

    NirFunction lower_func(const FuncDecl& fn) {
        NirFunction nf;
        nf.name = fn.name;
        nf.is_portable = fn.is_portable;
        nf.params = fn.params;
        nf.return_type = fn.return_type;
        cur_fn_ = &nf;
        next_reg_ = 0;
        next_lbl_ = 0;
        var_slots_.clear();

        new_block("entry");
        for (const auto& p : fn.params) {
            int slot = fresh_reg();
            NirInst al; al.op = NirOp::Alloca; al.dst = slot; al.type = p.type; al.str_val = p.name;
            emit(al);
            var_slots_[p.name] = slot;
        }
        for (const auto& s : fn.body) lower_stmt(*s);
        if (!block_terminated()) {
            NirInst r; r.op = NirOp::Ret; r.type = Type::make(TypeKind::Void);
            emit(r);
        }
        return nf;
    }

    void lower_stmt(const Stmt& stmt) {
        if (auto* vd = dynamic_cast<const VarDeclStmt*>(&stmt)) {
            int val = lower_expr(*vd->init);
            int slot = fresh_reg();
            NirInst al; al.op = NirOp::Alloca; al.dst = slot; al.type = vd->resolved_type; al.str_val = vd->name;
            emit(al);
            NirInst st; st.op = NirOp::Store; st.type = vd->resolved_type; st.args = {slot, val};
            emit(st);
            var_slots_[vd->name] = slot;
            return;
        }
        if (auto* as = dynamic_cast<const AssignStmt*>(&stmt)) {
            int slot = var_slots_[as->target];
            int rhs = lower_expr(*as->value);
            if (as->op == TokenKind::Eq) {
                NirInst st; st.op = NirOp::Store; st.type = as->target_type; st.args = {slot, rhs};
                emit(st);
            } else {
                int cur = fresh_reg();
                NirInst ld; ld.op = NirOp::Load; ld.dst = cur; ld.type = as->target_type; ld.args = {slot};
                emit(ld);
                int res = fresh_reg();
                NirInst bin; bin.dst = res; bin.type = as->target_type; bin.args = {cur, rhs};
                if (as->op == TokenKind::PlusEq) bin.op = NirOp::Add;
                else if (as->op == TokenKind::MinusEq) bin.op = NirOp::Sub;
                else if (as->op == TokenKind::StarEq) bin.op = NirOp::Mul;
                else if (as->op == TokenKind::SlashEq) bin.op = NirOp::Div;
                else bin.op = NirOp::Mod;
                emit(bin);
                NirInst st; st.op = NirOp::Store; st.type = as->target_type; st.args = {slot, res};
                emit(st);
            }
            return;
        }
        if (auto* ret = dynamic_cast<const ReturnStmt*>(&stmt)) {
            NirInst r; r.op = NirOp::Ret;
            if (ret->value) {
                int v = lower_expr(*ret->value);
                r.type = ret->value->inferred_type;
                r.args = {v};
            } else {
                r.type = Type::make(TypeKind::Void);
            }
            emit(r);
            return;
        }
        if (auto* ifs = dynamic_cast<const IfStmt*>(&stmt)) {
            int cond = lower_expr(*ifs->condition);
            std::string then_lbl = fresh_label("if.then");
            std::string else_lbl = ifs->else_body.empty() ? fresh_label("if.end") : fresh_label("if.else");
            std::string end_lbl  = ifs->else_body.empty() ? else_lbl : fresh_label("if.end");

            NirInst cbr; cbr.op = NirOp::CondBr; cbr.args = {cond}; cbr.str_val = then_lbl; cbr.else_label = else_lbl;
            emit(cbr);

            new_block(then_lbl);
            for (const auto& s : ifs->then_body) lower_stmt(*s);
            if (!block_terminated()) { NirInst b; b.op = NirOp::Br; b.str_val = end_lbl; emit(b); }

            if (!ifs->else_body.empty()) {
                new_block(else_lbl);
                for (const auto& s : ifs->else_body) lower_stmt(*s);
                if (!block_terminated()) { NirInst b; b.op = NirOp::Br; b.str_val = end_lbl; emit(b); }
            }
            new_block(end_lbl);
            return;
        }
        if (auto* rep = dynamic_cast<const RepeatStmt*>(&stmt)) {
            int lim = lower_expr(*rep->count);
            int zero = fresh_reg();
            NirInst cz; cz.op = NirOp::ConstInt; cz.dst = zero; cz.type = Type::make(TypeKind::Int32); cz.imm_int = 0;
            emit(cz);
            std::string iv = rep->iter_var.empty() ? "_rep" : rep->iter_var;
            int iv_slot = fresh_reg();
            NirInst al; al.op = NirOp::Alloca; al.dst = iv_slot; al.type = Type::make(TypeKind::Int32); al.str_val = iv;
            emit(al);
            NirInst st0; st0.op = NirOp::Store; st0.type = Type::make(TypeKind::Int32); st0.args = {iv_slot, zero};
            emit(st0);
            var_slots_[iv] = iv_slot;

            std::string head = fresh_label("repeat.head");
            std::string body = fresh_label("repeat.body");
            std::string end  = fresh_label("repeat.end");
            NirInst b0; b0.op = NirOp::Br; b0.str_val = head; emit(b0);

            new_block(head);
            int iv_val = fresh_reg();
            NirInst ld; ld.op = NirOp::Load; ld.dst = iv_val; ld.type = Type::make(TypeKind::Int32); ld.args = {iv_slot};
            emit(ld);
            int cond = fresh_reg();
            NirInst cmp; cmp.op = NirOp::CmpLt; cmp.dst = cond; cmp.type = Type::make(TypeKind::Bool); cmp.args = {iv_val, lim};
            emit(cmp);
            NirInst cbr; cbr.op = NirOp::CondBr; cbr.args = {cond}; cbr.str_val = body; cbr.else_label = end;
            emit(cbr);

            new_block(body);
            for (const auto& s : rep->body) lower_stmt(*s);
            if (!block_terminated()) {
                int one = fresh_reg();
                NirInst c1; c1.op = NirOp::ConstInt; c1.dst = one; c1.type = Type::make(TypeKind::Int32); c1.imm_int = 1;
                emit(c1);
                int cur = fresh_reg();
                NirInst ld2; ld2.op = NirOp::Load; ld2.dst = cur; ld2.type = Type::make(TypeKind::Int32); ld2.args = {iv_slot};
                emit(ld2);
                int nxt = fresh_reg();
                NirInst add; add.op = NirOp::Add; add.dst = nxt; add.type = Type::make(TypeKind::Int32); add.args = {cur, one};
                emit(add);
                NirInst st1; st1.op = NirOp::Store; st1.type = Type::make(TypeKind::Int32); st1.args = {iv_slot, nxt};
                emit(st1);
                NirInst bh; bh.op = NirOp::Br; bh.str_val = head; emit(bh);
            }
            new_block(end);
            return;
        }
        if (auto* wh = dynamic_cast<const WhileStmt*>(&stmt)) {
            std::string head = fresh_label("while.head");
            std::string body = fresh_label("while.body");
            std::string end  = fresh_label("while.end");
            NirInst b0; b0.op = NirOp::Br; b0.str_val = head; emit(b0);

            new_block(head);
            int cond = lower_expr(*wh->condition);
            NirInst cbr; cbr.op = NirOp::CondBr; cbr.args = {cond}; cbr.str_val = body; cbr.else_label = end;
            emit(cbr);

            new_block(body);
            for (const auto& s : wh->body) lower_stmt(*s);
            if (!block_terminated()) { NirInst bh; bh.op = NirOp::Br; bh.str_val = head; emit(bh); }
            new_block(end);
            return;
        }
        if (auto* mb = dynamic_cast<const MemoryBlockStmt*>(&stmt)) {
            for (const auto& s : mb->body) lower_stmt(*s);
            return;
        }
        if (auto* es = dynamic_cast<const ExprStmt*>(&stmt)) {
            lower_expr(*es->expr);
            return;
        }
    }

    int lower_expr(const Expr& expr) {
        if (auto* e = dynamic_cast<const IntLitExpr*>(&expr)) {
            int r = fresh_reg();
            NirInst i; i.op = NirOp::ConstInt; i.dst = r; i.type = e->inferred_type; i.imm_int = e->value;
            emit(i); return r;
        }
        if (auto* e = dynamic_cast<const FloatLitExpr*>(&expr)) {
            int r = fresh_reg();
            NirInst i; i.op = NirOp::ConstFloat; i.dst = r; i.type = e->inferred_type; i.imm_float = e->value;
            emit(i); return r;
        }
        if (auto* e = dynamic_cast<const BoolLitExpr*>(&expr)) {
            int r = fresh_reg();
            NirInst i; i.op = NirOp::ConstBool; i.dst = r; i.type = e->inferred_type; i.imm_bool = e->value;
            emit(i); return r;
        }
        if (auto* e = dynamic_cast<const StringLitExpr*>(&expr)) {
            int r = fresh_reg();
            NirInst i; i.op = NirOp::ConstStr; i.dst = r; i.type = e->inferred_type; i.str_val = e->value;
            emit(i); return r;
        }
        if (auto* e = dynamic_cast<const InterpStringExpr*>(&expr)) {
            int last = -1;
            for (const auto& p : e->parts) {
                if (!p.is_expr) {
                    int r = fresh_reg();
                    NirInst i; i.op = NirOp::ConstStr; i.dst = r; i.type = Type::make(TypeKind::String); i.str_val = p.text;
                    emit(i); last = r;
                } else {
                    last = lower_expr(*p.expr);
                }
            }
            return last;
        }
        if (auto* e = dynamic_cast<const IdentExpr*>(&expr)) {
            int r = fresh_reg();
            NirInst i; i.op = NirOp::Load; i.dst = r; i.type = e->inferred_type; i.args = {var_slots_[e->name]};
            emit(i); return r;
        }
        if (auto* e = dynamic_cast<const RefExpr*>(&expr)) {
            int r = fresh_reg();
            NirInst i; i.op = NirOp::Ref; i.dst = r; i.type = e->inferred_type; i.args = {var_slots_[e->target_name]};
            emit(i); return r;
        }
        if (auto* e = dynamic_cast<const FieldAccessExpr*>(&expr)) {
            int obj = lower_expr(*e->object);
            int r = fresh_reg();
            NirInst i; i.op = NirOp::FieldGet; i.dst = r; i.type = e->inferred_type; i.args = {obj}; i.str_val = e->field;
            emit(i); return r;
        }
        if (auto* e = dynamic_cast<const UnaryExpr*>(&expr)) {
            int op = lower_expr(*e->operand);
            int r = fresh_reg();
            NirInst i; i.op = (e->op == TokenKind::Bang) ? NirOp::Not : NirOp::Neg;
            i.dst = r; i.type = e->inferred_type; i.args = {op};
            emit(i); return r;
        }
        if (auto* e = dynamic_cast<const BinaryExpr*>(&expr)) {
            int l = lower_expr(*e->lhs);
            int r = lower_expr(*e->rhs);
            int dst = fresh_reg();
            NirInst i; i.dst = dst; i.type = e->inferred_type; i.args = {l, r};
            switch (e->op) {
                case TokenKind::Plus:     i.op = NirOp::Add; break;
                case TokenKind::Minus:    i.op = NirOp::Sub; break;
                case TokenKind::Star:     i.op = NirOp::Mul; break;
                case TokenKind::Slash:    i.op = NirOp::Div; break;
                case TokenKind::Percent:  i.op = NirOp::Mod; break;
                case TokenKind::EqEq:     i.op = NirOp::CmpEq; break;
                case TokenKind::BangEq:   i.op = NirOp::CmpNe; break;
                case TokenKind::Lt:       i.op = NirOp::CmpLt; break;
                case TokenKind::Gt:       i.op = NirOp::CmpGt; break;
                case TokenKind::LtEq:     i.op = NirOp::CmpLe; break;
                case TokenKind::GtEq:     i.op = NirOp::CmpGe; break;
                case TokenKind::AmpAmp:   i.op = NirOp::And; break;
                case TokenKind::PipePipe: i.op = NirOp::Or; break;
                default:                  i.op = NirOp::Add; break;
            }
            emit(i); return dst;
        }
        if (auto* e = dynamic_cast<const CallExpr*>(&expr)) {
            std::vector<int> arg_regs;
            for (const auto& a : e->args) arg_regs.push_back(lower_expr(*a));
            if (e->callee == "print") {
                NirInst i; i.op = NirOp::Print; i.type = Type::make(TypeKind::Void); i.args = std::move(arg_regs);
                emit(i); return -1;
            }
            if (e->callee == "write") {
                NirInst i; i.op = NirOp::MemWrite; i.type = Type::make(TypeKind::Void); i.args = std::move(arg_regs);
                emit(i); return -1;
            }
            if (e->callee == "read") {
                int r = fresh_reg();
                NirInst i; i.op = NirOp::MemRead; i.dst = r; i.type = e->inferred_type; i.args = std::move(arg_regs);
                emit(i); return r;
            }
            int r = (e->inferred_type.kind == TypeKind::Void) ? -1 : fresh_reg();
            NirInst i;
            i.op = e->is_record_ctor ? NirOp::RecordInit : NirOp::Call;
            i.dst = r; i.type = e->inferred_type; i.str_val = e->callee; i.args = std::move(arg_regs);
            emit(i); return r;
        }
        return -1;
    }
};

const char* nir_op_name(NirOp op) {
    switch (op) {
        case NirOp::ConstInt:   return "const.int";
        case NirOp::ConstFloat: return "const.float";
        case NirOp::ConstBool:  return "const.bool";
        case NirOp::ConstStr:   return "const.str";
        case NirOp::Alloca:     return "alloca";
        case NirOp::Load:       return "load";
        case NirOp::Store:      return "store";
        case NirOp::Add:        return "add";
        case NirOp::Sub:        return "sub";
        case NirOp::Mul:        return "mul";
        case NirOp::Div:        return "div";
        case NirOp::Mod:        return "mod";
        case NirOp::Neg:        return "neg";
        case NirOp::Not:        return "not";
        case NirOp::CmpEq:      return "cmp.eq";
        case NirOp::CmpNe:      return "cmp.ne";
        case NirOp::CmpLt:      return "cmp.lt";
        case NirOp::CmpGt:      return "cmp.gt";
        case NirOp::CmpLe:      return "cmp.le";
        case NirOp::CmpGe:      return "cmp.ge";
        case NirOp::And:        return "and";
        case NirOp::Or:         return "or";
        case NirOp::Call:       return "call";
        case NirOp::Print:      return "print";
        case NirOp::RecordInit: return "record.init";
        case NirOp::FieldGet:   return "field.get";
        case NirOp::Ref:        return "ref";
        case NirOp::MemWrite:   return "mem.write";
        case NirOp::MemRead:    return "mem.read";
        case NirOp::Br:         return "br";
        case NirOp::CondBr:     return "condbr";
        case NirOp::Ret:        return "ret";
    }
    return "?";
}

} // namespace

NirModule lower_to_nir(const Program& program) {
    NirLowerer l;
    return l.lower(program);
}

void optimize_nir(NirModule& module) {
    // Prune unreachable basic blocks in each function
    for (auto& fn : module.functions) {
        if (fn.blocks.empty()) continue;
        std::unordered_map<std::string, size_t> lbl_idx;
        for (size_t i = 0; i < fn.blocks.size(); ++i) lbl_idx[fn.blocks[i].label] = i;

        std::unordered_set<size_t> visited;
        std::vector<size_t> work = {0};
        while (!work.empty()) {
            size_t cur = work.back(); work.pop_back();
            if (!visited.insert(cur).second) continue;
            for (const auto& inst : fn.blocks[cur].insts) {
                if (inst.op == NirOp::Br && lbl_idx.count(inst.str_val)) {
                    work.push_back(lbl_idx[inst.str_val]);
                } else if (inst.op == NirOp::CondBr) {
                    if (lbl_idx.count(inst.str_val)) work.push_back(lbl_idx[inst.str_val]);
                    if (lbl_idx.count(inst.else_label)) work.push_back(lbl_idx[inst.else_label]);
                }
            }
        }

        std::vector<NirBlock> kept;
        for (size_t i = 0; i < fn.blocks.size(); ++i) {
            if (visited.count(i)) kept.push_back(std::move(fn.blocks[i]));
        }
        fn.blocks = std::move(kept);
    }
}

std::string dump_nir(const NirModule& module) {
    std::ostringstream out;
    out << "; Nesove Typed IR (NIR)\n\n";
    for (const auto& rec : module.records) {
        out << "data " << rec.name << " { ";
        for (size_t i = 0; i < rec.fields.size(); ++i) {
            if (i > 0) out << ", ";
            out << rec.fields[i].type.to_string() << " " << rec.fields[i].name;
        }
        out << " }\n";
    }
    if (!module.records.empty()) out << "\n";

    for (const auto& fn : module.functions) {
        out << (fn.is_portable ? "portable " : "") << "func @" << fn.name << "(";
        for (size_t i = 0; i < fn.params.size(); ++i) {
            if (i > 0) out << ", ";
            out << fn.params[i].type.to_string() << " %" << fn.params[i].name;
        }
        out << "): " << fn.return_type.to_string() << " {\n";
        for (const auto& bb : fn.blocks) {
            out << bb.label << ":\n";
            for (const auto& inst : bb.insts) {
                out << "  ";
                if (inst.dst >= 0) out << "%" << inst.dst << " = ";
                out << nir_op_name(inst.op);
                if (inst.type.kind != TypeKind::Unknown && inst.type.kind != TypeKind::Void) {
                    out << " " << inst.type.to_string();
                }
                if (inst.op == NirOp::ConstInt) out << " " << inst.imm_int;
                else if (inst.op == NirOp::ConstFloat) out << " " << inst.imm_float;
                else if (inst.op == NirOp::ConstBool) out << " " << (inst.imm_bool ? "true" : "false");
                else if (inst.op == NirOp::ConstStr) out << " \"" << inst.str_val << "\"";
                else if (inst.op == NirOp::Alloca) out << " @" << inst.str_val;
                else if (inst.op == NirOp::Call || inst.op == NirOp::RecordInit) out << " @" << inst.str_val;
                else if (inst.op == NirOp::FieldGet) out << " ." << inst.str_val;
                else if (inst.op == NirOp::Br) out << " ^" << inst.str_val;
                else if (inst.op == NirOp::CondBr) out << " %" << inst.args[0] << ", ^" << inst.str_val << ", ^" << inst.else_label;

                if (inst.op != NirOp::CondBr) {
                    for (size_t i = 0; i < inst.args.size(); ++i) {
                        out << (i == 0 ? " " : ", ") << "%" << inst.args[i];
                    }
                }
                out << "\n";
            }
        }
        out << "}\n\n";
    }
    return out.str();
}

} // namespace nesove
