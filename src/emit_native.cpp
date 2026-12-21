#include "emit_native.hpp"
#include <cstring>
#include <unordered_map>

namespace nesove {

namespace {

// Little-endian writers
void put_u16(std::vector<uint8_t>& buf, uint16_t v) {
    buf.push_back(static_cast<uint8_t>(v & 0xFF));
    buf.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
}
void put_u32(std::vector<uint8_t>& buf, uint32_t v) {
    buf.push_back(static_cast<uint8_t>(v & 0xFF));
    buf.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    buf.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
    buf.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
}
void put_u64(std::vector<uint8_t>& buf, uint64_t v) {
    put_u32(buf, static_cast<uint32_t>(v & 0xFFFFFFFFULL));
    put_u32(buf, static_cast<uint32_t>((v >> 32) & 0xFFFFFFFFULL));
}
void patch_i32(std::vector<uint8_t>& buf, size_t offset, int32_t v) {
    uint32_t u = static_cast<uint32_t>(v);
    buf[offset + 0] = static_cast<uint8_t>(u & 0xFF);
    buf[offset + 1] = static_cast<uint8_t>((u >> 8) & 0xFF);
    buf[offset + 2] = static_cast<uint8_t>((u >> 16) & 0xFF);
    buf[offset + 3] = static_cast<uint8_t>((u >> 24) & 0xFF);
}
uint32_t align_up(uint32_t val, uint32_t align) {
    return (val + align - 1) & ~(align - 1);
}

enum class FixupKind {
    CallFunc,      // rel32 to another function in .text
    IatCall,       // RIP-rel32 to IAT slot (0=ExitProcess, 1=GetStdHandle, 2=WriteFile)
    RdataStr,      // RIP-rel32 to string in .rdata
};

struct Fixup {
    size_t patch_off = 0;  // offset of 4-byte disp32 in code_
    size_t next_ip = 0;    // offset of instruction immediately following
    FixupKind kind;
    std::string name;      // for CallFunc
    uint32_t index = 0;    // for IatCall / RdataStr
};

class X64CodeGen {
public:
    bool compile(const Program& prog, bool include_pe_runtime) {
        if (include_pe_runtime) {
            emit_start_stub();
            emit_rt_print_str();
            emit_rt_print_i64();
        }

        // Compile all user functions
        for (const auto& fn : prog.functions) {
            func_offsets_[fn.name] = code_.size();
            emit_func(fn);
        }

        // Compile entry
        if (prog.entry.has_value()) {
            func_offsets_["__nesove_entry"] = code_.size();
            emit_entry(*prog.entry);
        }

        // Resolve intra-.text CallFunc fixups
        for (const auto& fx : fixups_) {
            if (fx.kind == FixupKind::CallFunc) {
                auto it = func_offsets_.find(fx.name);
                if (it == func_offsets_.end()) {
                    error_ = "Native backend: unresolved function '" + fx.name + "'";
                    return false;
                }
                int32_t rel = static_cast<int32_t>(static_cast<int64_t>(it->second) - static_cast<int64_t>(fx.next_ip));
                patch_i32(code_, fx.patch_off, rel);
            }
        }
        return error_.empty();
    }

    const std::vector<uint8_t>& code() const { return code_; }
    const std::vector<std::string>& strings() const { return strings_; }
    const std::vector<Fixup>& fixups() const { return fixups_; }
    const std::string& error() const { return error_; }

private:
    std::vector<uint8_t> code_;
    std::vector<std::string> strings_;
    std::vector<Fixup> fixups_;
    std::unordered_map<std::string, size_t> func_offsets_;
    std::unordered_map<std::string, int32_t> local_offsets_; // rbp - offset
    int32_t next_local_ = 8;
    std::vector<size_t> ret_jumps_;
    std::string error_;

    void emit(uint8_t b) { code_.push_back(b); }
    void emit(std::initializer_list<uint8_t> bs) {
        for (uint8_t b : bs) code_.push_back(b);
    }

    uint32_t add_string(const std::string& s) {
        uint32_t idx = static_cast<uint32_t>(strings_.size());
        strings_.push_back(s);
        return idx;
    }

    void emit_call_func(const std::string& name) {
        emit(0xE8);
        size_t off = code_.size();
        put_u32(code_, 0);
        fixups_.push_back({off, code_.size(), FixupKind::CallFunc, name, 0});
    }

    void emit_iat_call(uint32_t slot) {
        // call qword ptr [rip + disp32] -> FF 15 disp32
        emit({0xFF, 0x15});
        size_t off = code_.size();
        put_u32(code_, 0);
        fixups_.push_back({off, code_.size(), FixupKind::IatCall, "", slot});
    }

    void emit_lea_rcx_str(uint32_t str_idx) {
        // lea rcx, [rip + disp32] -> 48 8D 0D disp32
        emit({0x48, 0x8D, 0x0D});
        size_t off = code_.size();
        put_u32(code_, 0);
        fixups_.push_back({off, code_.size(), FixupKind::RdataStr, "", str_idx});
    }

    void emit_mov_rax_imm64(int64_t val) {
        emit({0x48, 0xB8});
        put_u64(code_, static_cast<uint64_t>(val));
    }

    void emit_mov_rbp_off_from_rax(int32_t neg_off) {
        // mov [rbp - neg_off], rax -> 48 89 85 disp32
        emit({0x48, 0x89, 0x85});
        put_u32(code_, static_cast<uint32_t>(-neg_off));
    }

    void emit_mov_rax_from_rbp_off(int32_t neg_off) {
        // mov rax, [rbp - neg_off] -> 48 8B 85 disp32
        emit({0x48, 0x8B, 0x85});
        put_u32(code_, static_cast<uint32_t>(-neg_off));
    }

    void emit_lea_rax_rbp_off(int32_t neg_off) {
        // lea rax, [rbp - neg_off] -> 48 8D 85 disp32
        emit({0x48, 0x8D, 0x85});
        put_u32(code_, static_cast<uint32_t>(-neg_off));
    }

    // _start: sub rsp, 40; call __nesove_entry; xor ecx, ecx; call [ExitProcess]
    void emit_start_stub() {
        emit({0x48, 0x83, 0xEC, 0x28}); // sub rsp, 40 (32 shadow + 8 align)
        emit_call_func("__nesove_entry");
        emit({0x31, 0xC9});             // xor ecx, ecx
        emit_iat_call(0);               // ExitProcess(0)
        emit(0xCC);                     // int3
    }

    // __rt_print_str(rcx = ptr, rdx = len)
    void emit_rt_print_str() {
        func_offsets_["__rt_print_str"] = code_.size();
        emit({0x55});                         // push rbp
        emit({0x48, 0x89, 0xE5});             // mov rbp, rsp
        emit({0x48, 0x83, 0xEC, 0x40});       // sub rsp, 64
        emit({0x48, 0x89, 0x4D, 0xF8});       // mov [rbp-8], rcx   (ptr)
        emit({0x48, 0x89, 0x55, 0xF0});       // mov [rbp-16], rdx  (len)
        // GetStdHandle(-11)
        emit({0xB9, 0xF5, 0xFF, 0xFF, 0xFF}); // mov ecx, -11 (STD_OUTPUT_HANDLE)
        emit_iat_call(1);                     // GetStdHandle
        // WriteFile(rax, [rbp-8], [rbp-16], &written, NULL)
        emit({0x48, 0x89, 0xC1});             // mov rcx, rax
        emit({0x48, 0x8B, 0x55, 0xF8});       // mov rdx, [rbp-8]
        emit({0x4C, 0x8B, 0x45, 0xF0});       // mov r8, [rbp-16]
        emit({0x4C, 0x8D, 0x4D, 0xE8});       // lea r9, [rbp-24] (&written)
        emit({0x48, 0xC7, 0x44, 0x24, 0x20, 0x00, 0x00, 0x00, 0x00}); // mov qword [rsp+32], 0
        emit_iat_call(2);                     // WriteFile
        emit({0x48, 0x89, 0xEC});             // mov rsp, rbp
        emit({0x5D});                         // pop rbp
        emit({0xC3});                         // ret
    }

    // __rt_print_i64(rcx = signed 64-bit int) -> prints decimal + '\n'
    void emit_rt_print_i64() {
        func_offsets_["__rt_print_i64"] = code_.size();
        emit({0x55});                         // push rbp
        emit({0x48, 0x89, 0xE5});             // mov rbp, rsp
        emit({0x48, 0x83, 0xEC, 0x50});       // sub rsp, 80 (buffer at [rbp-48..rbp-1])
        // rdi = end of buffer = rbp - 1; write '\n' at [rdi]
        emit({0x57});                         // push rdi (wait: keep 16-byte align -> save rdi in [rbp-56] instead!)
        // Actually let's use volatile registers only (rax, rcx, rdx, r8, r9, r10, r11)!
        code_.pop_back(); // remove push rdi

        // r8 = end pointer = rbp - 1
        emit({0x4C, 0x8D, 0x45, 0xFF});       // lea r8, [rbp-1]
        emit({0x41, 0xC6, 0x00, 0x0A});       // mov byte [r8], '\n'
        // r9 = is_neg = 0
        emit({0x45, 0x31, 0xC9});             // xor r9d, r9d
        // rax = rcx
        emit({0x48, 0x89, 0xC8});             // mov rax, rcx
        // test rax, rax; jge .positive
        emit({0x48, 0x85, 0xC0});             // test rax, rax
        emit({0x7D, 0x06});                   // jge +6
        emit({0x48, 0xF7, 0xD8});             // neg rax (3 bytes)
        emit({0x41, 0xB1, 0x01});             // mov r9b, 1 (3 bytes)
        // .positive:
        // r10 = 10
        emit({0x41, 0xBA, 0x0A, 0x00, 0x00, 0x00}); // mov r10d, 10
        // .loop:
        size_t loop_start = code_.size();
        emit({0x48, 0x31, 0xD2});             // xor rdx, rdx
        emit({0x49, 0xF7, 0xF2});             // div r10 (rax = q, rdx = r)
        emit({0x80, 0xC2, 0x30});             // add dl, '0'
        emit({0x49, 0xFF, 0xC8});             // dec r8
        emit({0x41, 0x88, 0x10});             // mov [r8], dl
        emit({0x48, 0x85, 0xC0});             // test rax, rax
        emit({0x75});                         // jnz loop_start
        int8_t back = static_cast<int8_t>(static_cast<int64_t>(loop_start) - static_cast<int64_t>(code_.size() + 1));
        emit(static_cast<uint8_t>(back));

        // if r9b != 0, prepend '-'
        emit({0x45, 0x84, 0xC9});             // test r9b, r9b
        emit({0x74, 0x07});                   // jz +7
        emit({0x49, 0xFF, 0xC8});             // dec r8 (3 bytes)
        emit({0x41, 0xC6, 0x00, 0x2D});       // mov byte [r8], '-' (4 bytes)

        // rcx = r8 (start ptr), rdx = rbp - r8 (length)
        emit({0x4C, 0x89, 0xC1});             // mov rcx, r8
        emit({0x48, 0x89, 0xEA});             // mov rdx, rbp
        emit({0x4C, 0x29, 0xC2});             // sub rdx, r8
        emit_call_func("__rt_print_str");

        emit({0x48, 0x89, 0xEC});             // mov rsp, rbp
        emit({0x5D});                         // pop rbp
        emit({0xC3});                         // ret
    }

    int32_t alloc_local(const std::string& name) {
        int32_t off = next_local_;
        next_local_ += 8;
        local_offsets_[name] = off;
        return off;
    }

    void emit_func(const FuncDecl& fn) {
        local_offsets_.clear();
        next_local_ = 8;
        ret_jumps_.clear();

        // Prologue: push rbp; mov rbp, rsp; sub rsp, <frame_size>
        emit({0x55});
        emit({0x48, 0x89, 0xE5});
        emit({0x48, 0x81, 0xEC}); // sub rsp, imm32
        size_t frame_patch = code_.size();
        put_u32(code_, 0);

        // Spill Windows x64 register params (rcx, rdx, r8, r9) to local slots
        for (size_t i = 0; i < fn.params.size() && i < 4; ++i) {
            int32_t off = alloc_local(fn.params[i].name);
            if (i == 0) emit({0x48, 0x89, 0x8D});      // mov [rbp-off], rcx
            else if (i == 1) emit({0x48, 0x89, 0x95}); // mov [rbp-off], rdx
            else if (i == 2) emit({0x4C, 0x89, 0x85}); // mov [rbp-off], r8
            else if (i == 3) emit({0x4C, 0x89, 0x8D}); // mov [rbp-off], r9
            put_u32(code_, static_cast<uint32_t>(-off));
        }

        for (const auto& s : fn.body) emit_stmt(*s);

        // Patch return jumps to epilogue
        size_t epilogue = code_.size();
        for (size_t jmp_off : ret_jumps_) {
            patch_i32(code_, jmp_off, static_cast<int32_t>(epilogue - (jmp_off + 4)));
        }

        // Patch frame size: align(next_local_ + 32 shadow, 16)
        uint32_t frame = align_up(static_cast<uint32_t>(next_local_ + 48), 16);
        patch_i32(code_, frame_patch, static_cast<int32_t>(frame));

        emit({0x48, 0x89, 0xEC}); // mov rsp, rbp
        emit({0x5D});             // pop rbp
        emit({0xC3});             // ret
    }

    void emit_entry(const EntryDecl& entry) {
        FuncDecl dummy;
        dummy.name = "__nesove_entry";
        local_offsets_.clear();
        next_local_ = 8;
        ret_jumps_.clear();

        emit({0x55});
        emit({0x48, 0x89, 0xE5});
        emit({0x48, 0x81, 0xEC});
        size_t frame_patch = code_.size();
        put_u32(code_, 0);

        for (const auto& s : entry.body) emit_stmt(*s);

        size_t epilogue = code_.size();
        for (size_t jmp_off : ret_jumps_) {
            patch_i32(code_, jmp_off, static_cast<int32_t>(epilogue - (jmp_off + 4)));
        }

        uint32_t frame = align_up(static_cast<uint32_t>(next_local_ + 48), 16);
        patch_i32(code_, frame_patch, static_cast<int32_t>(frame));

        emit({0x48, 0x89, 0xEC});
        emit({0x5D});
        emit({0xC3});
    }

    void emit_stmt(const Stmt& stmt) {
        if (auto* vd = dynamic_cast<const VarDeclStmt*>(&stmt)) {
            int32_t off = alloc_local(vd->name);
            emit_expr(*vd->init);
            emit_mov_rbp_off_from_rax(off);
            return;
        }
        if (auto* as = dynamic_cast<const AssignStmt*>(&stmt)) {
            int32_t off = local_offsets_[as->target];
            if (as->op == TokenKind::Eq) {
                emit_expr(*as->value);
                emit_mov_rbp_off_from_rax(off);
            } else {
                emit_expr(*as->value);
                emit({0x50}); // push rax (rhs)
                emit_mov_rax_from_rbp_off(off);
                emit({0x59}); // pop rcx (rhs)
                if (as->op == TokenKind::PlusEq)  emit({0x48, 0x01, 0xC8}); // add rax, rcx
                if (as->op == TokenKind::MinusEq) emit({0x48, 0x29, 0xC8}); // sub rax, rcx
                if (as->op == TokenKind::StarEq)  emit({0x48, 0x0F, 0xAF, 0xC1}); // imul rax, rcx
                emit_mov_rbp_off_from_rax(off);
            }
            return;
        }
        if (auto* ret = dynamic_cast<const ReturnStmt*>(&stmt)) {
            if (ret->value) emit_expr(*ret->value);
            emit(0xE9); // jmp epilogue
            ret_jumps_.push_back(code_.size());
            put_u32(code_, 0);
            return;
        }
        if (auto* ifs = dynamic_cast<const IfStmt*>(&stmt)) {
            emit_expr(*ifs->condition);
            emit({0x48, 0x85, 0xC0}); // test rax, rax
            emit({0x0F, 0x84});       // jz else_label
            size_t jz_patch = code_.size();
            put_u32(code_, 0);

            for (const auto& s : ifs->then_body) emit_stmt(*s);

            if (!ifs->else_body.empty()) {
                emit(0xE9); // jmp end_label
                size_t jmp_end = code_.size();
                put_u32(code_, 0);

                patch_i32(code_, jz_patch, static_cast<int32_t>(code_.size() - (jz_patch + 4)));
                for (const auto& s : ifs->else_body) emit_stmt(*s);
                patch_i32(code_, jmp_end, static_cast<int32_t>(code_.size() - (jmp_end + 4)));
            } else {
                patch_i32(code_, jz_patch, static_cast<int32_t>(code_.size() - (jz_patch + 4)));
            }
            return;
        }
        if (auto* rep = dynamic_cast<const RepeatStmt*>(&stmt)) {
            std::string iv = rep->iter_var.empty() ? "__rep_i" : rep->iter_var;
            int32_t iv_off = alloc_local(iv);
            int32_t lim_off = alloc_local("__rep_lim");
            emit_expr(*rep->count);
            emit_mov_rbp_off_from_rax(lim_off);
            emit({0x48, 0x31, 0xC0}); // xor rax, rax
            emit_mov_rbp_off_from_rax(iv_off);

            size_t loop_top = code_.size();
            emit_mov_rax_from_rbp_off(iv_off);
            emit({0x48, 0x3B, 0x85}); // cmp rax, [rbp - lim_off]
            put_u32(code_, static_cast<uint32_t>(-lim_off));
            emit({0x0F, 0x8D}); // jge loop_end
            size_t jge_patch = code_.size();
            put_u32(code_, 0);

            for (const auto& s : rep->body) emit_stmt(*s);

            emit_mov_rax_from_rbp_off(iv_off);
            emit({0x48, 0xFF, 0xC0}); // inc rax
            emit_mov_rbp_off_from_rax(iv_off);
            emit(0xE9); // jmp loop_top
            put_u32(code_, static_cast<uint32_t>(static_cast<int32_t>(loop_top - (code_.size() + 4))));

            patch_i32(code_, jge_patch, static_cast<int32_t>(code_.size() - (jge_patch + 4)));
            return;
        }
        if (auto* wh = dynamic_cast<const WhileStmt*>(&stmt)) {
            size_t loop_top = code_.size();
            emit_expr(*wh->condition);
            emit({0x48, 0x85, 0xC0});
            emit({0x0F, 0x84});
            size_t jz_patch = code_.size();
            put_u32(code_, 0);
            for (const auto& s : wh->body) emit_stmt(*s);
            emit(0xE9);
            put_u32(code_, static_cast<uint32_t>(static_cast<int32_t>(loop_top - (code_.size() + 4))));
            patch_i32(code_, jz_patch, static_cast<int32_t>(code_.size() - (jz_patch + 4)));
            return;
        }
        if (auto* mb = dynamic_cast<const MemoryBlockStmt*>(&stmt)) {
            for (const auto& s : mb->body) emit_stmt(*s);
            return;
        }
        if (auto* es = dynamic_cast<const ExprStmt*>(&stmt)) {
            if (auto* call = dynamic_cast<const CallExpr*>(es->expr.get())) {
                if (call->callee == "print" && call->args.size() == 1) {
                    emit_print(*call->args[0]);
                    return;
                }
                if (call->callee == "write" && call->args.size() == 2) {
                    emit_expr(*call->args[0]); // address in rax
                    emit({0x50});              // push rax
                    emit_expr(*call->args[1]); // value in rax
                    emit({0x59});              // pop rcx (address)
                    emit({0x48, 0x89, 0x01});  // mov [rcx], rax
                    return;
                }
            }
            emit_expr(*es->expr);
            return;
        }
    }

    void emit_print(const Expr& arg) {
        if (auto* s = dynamic_cast<const StringLitExpr*>(&arg)) {
            std::string with_nl = s->value + "\n";
            uint32_t idx = add_string(with_nl);
            emit_lea_rcx_str(idx);
            emit({0x48, 0xC7, 0xC2}); // mov rdx, imm32
            put_u32(code_, static_cast<uint32_t>(with_nl.size()));
            emit_call_func("__rt_print_str");
            return;
        }
        // Integer / bool expression
        emit_expr(arg);
        emit({0x48, 0x89, 0xC1}); // mov rcx, rax
        emit_call_func("__rt_print_i64");
    }

    void emit_expr(const Expr& expr) {
        if (auto* e = dynamic_cast<const IntLitExpr*>(&expr)) {
            emit_mov_rax_imm64(e->value);
            return;
        }
        if (auto* e = dynamic_cast<const BoolLitExpr*>(&expr)) {
            emit_mov_rax_imm64(e->value ? 1 : 0);
            return;
        }
        if (auto* e = dynamic_cast<const IdentExpr*>(&expr)) {
            emit_mov_rax_from_rbp_off(local_offsets_[e->name]);
            return;
        }
        if (auto* e = dynamic_cast<const RefExpr*>(&expr)) {
            emit_lea_rax_rbp_off(local_offsets_[e->target_name]);
            return;
        }
        if (auto* e = dynamic_cast<const UnaryExpr*>(&expr)) {
            emit_expr(*e->operand);
            if (e->op == TokenKind::Minus) {
                emit({0x48, 0xF7, 0xD8}); // neg rax
            } else if (e->op == TokenKind::Bang) {
                emit({0x48, 0x85, 0xC0});       // test rax, rax
                emit({0x0F, 0x94, 0xC0});       // setz al
                emit({0x48, 0x0F, 0xB6, 0xC0}); // movzx rax, al
            }
            return;
        }
        if (auto* e = dynamic_cast<const BinaryExpr*>(&expr)) {
            emit_expr(*e->lhs);
            emit({0x50}); // push rax
            emit_expr(*e->rhs);
            emit({0x48, 0x89, 0xC1}); // mov rcx, rax (rhs)
            emit({0x58});             // pop rax (lhs)

            switch (e->op) {
                case TokenKind::Plus:  emit({0x48, 0x01, 0xC8}); break; // add rax, rcx
                case TokenKind::Minus: emit({0x48, 0x29, 0xC8}); break; // sub rax, rcx
                case TokenKind::Star:  emit({0x48, 0x0F, 0xAF, 0xC1}); break; // imul rax, rcx
                case TokenKind::Slash:
                    emit({0x48, 0x99});       // cqo
                    emit({0x48, 0xF7, 0xF9}); // idiv rcx
                    break;
                case TokenKind::Percent:
                    emit({0x48, 0x99});
                    emit({0x48, 0xF7, 0xF9});
                    emit({0x48, 0x89, 0xD0}); // mov rax, rdx
                    break;
                case TokenKind::EqEq:
                case TokenKind::BangEq:
                case TokenKind::Lt:
                case TokenKind::Gt:
                case TokenKind::LtEq:
                case TokenKind::GtEq:
                    emit({0x48, 0x39, 0xC8}); // cmp rax, rcx
                    if (e->op == TokenKind::EqEq)   emit({0x0F, 0x94, 0xC0}); // sete al
                    if (e->op == TokenKind::BangEq) emit({0x0F, 0x95, 0xC0}); // setne al
                    if (e->op == TokenKind::Lt)     emit({0x0F, 0x9C, 0xC0}); // setl al
                    if (e->op == TokenKind::Gt)     emit({0x0F, 0x9F, 0xC0}); // setg al
                    if (e->op == TokenKind::LtEq)   emit({0x0F, 0x9E, 0xC0}); // setle al
                    if (e->op == TokenKind::GtEq)   emit({0x0F, 0x9D, 0xC0}); // setge al
                    emit({0x48, 0x0F, 0xB6, 0xC0}); // movzx rax, al
                    break;
                default: break;
            }
            return;
        }
        if (auto* e = dynamic_cast<const CallExpr*>(&expr)) {
            if (e->callee == "read" && e->args.size() == 1) {
                emit_expr(*e->args[0]);
                emit({0x48, 0x8B, 0x00}); // mov rax, [rax]
                return;
            }
            // Evaluate args and push, then pop into rcx, rdx, r8, r9
            size_t n = e->args.size();
            for (size_t i = 0; i < n; ++i) {
                emit_expr(*e->args[i]);
                emit({0x50}); // push rax
            }
            // Pop in reverse order
            for (int i = static_cast<int>(n) - 1; i >= 0; --i) {
                if (i == 0) emit({0x59});       // pop rcx
                else if (i == 1) emit({0x5A});  // pop rdx
                else if (i == 2) emit({0x41, 0x58}); // pop r8
                else if (i == 3) emit({0x41, 0x59}); // pop r9
            }
            emit_call_func(e->callee);
            return;
        }
    }
};

} // namespace

NativeEmitResult emit_native_bin(const Program& program) {
    X64CodeGen cg;
    if (!cg.compile(program, false)) {
        return {{}, cg.error()};
    }
    return {cg.code(), ""};
}

NativeEmitResult emit_native_pe64(const Program& program) {
    X64CodeGen cg;
    if (!cg.compile(program, true)) {
        return {{}, cg.error()};
    }

    std::vector<uint8_t> text = cg.code();
    const uint32_t text_rva = 0x1000;
    const uint32_t text_raw_size = align_up(static_cast<uint32_t>(text.size()), 0x200);
    const uint32_t text_vsize = static_cast<uint32_t>(text.size());
    const uint32_t rdata_rva = text_rva + align_up(text_vsize, 0x1000);

    // Build .rdata:
    //   [0x00..0x27] Import Directory Table (2 entries: KERNEL32 + null) = 40 bytes
    //   [0x28..0x47] ILT (4 qwords: ExitProcess, GetStdHandle, WriteFile, 0) = 32 bytes
    //   [0x48..0x67] IAT (4 qwords: ExitProcess, GetStdHandle, WriteFile, 0) = 32 bytes
    //   [0x68..]     DLL name "KERNEL32.dll\0" + Hint/Name entries + string literals
    std::vector<uint8_t> rdata(0x68, 0);

    auto append_str_rdata = [&](const std::string& s, bool null_term) -> uint32_t {
        uint32_t off = static_cast<uint32_t>(rdata.size());
        for (char c : s) rdata.push_back(static_cast<uint8_t>(c));
        if (null_term) rdata.push_back(0);
        return off;
    };
    auto append_hint_name = [&](const std::string& name) -> uint32_t {
        if (rdata.size() & 1) rdata.push_back(0); // 2-byte align
        uint32_t off = static_cast<uint32_t>(rdata.size());
        put_u16(rdata, 0); // hint
        for (char c : name) rdata.push_back(static_cast<uint8_t>(c));
        rdata.push_back(0);
        return off;
    };

    uint32_t dll_name_off = append_str_rdata("KERNEL32.dll", true);
    uint32_t hn_exit  = append_hint_name("ExitProcess");
    uint32_t hn_stdh  = append_hint_name("GetStdHandle");
    uint32_t hn_write = append_hint_name("WriteFile");

    std::vector<uint32_t> str_rvas;
    for (const auto& s : cg.strings()) {
        uint32_t off = append_str_rdata(s, false);
        str_rvas.push_back(rdata_rva + off);
    }

    // Fill IDT at 0x00
    auto patch_u32 = [](std::vector<uint8_t>& b, size_t off, uint32_t v) {
        b[off+0] = v & 0xFF; b[off+1] = (v >> 8) & 0xFF;
        b[off+2] = (v >> 16) & 0xFF; b[off+3] = (v >> 24) & 0xFF;
    };
    auto patch_u64 = [&](std::vector<uint8_t>& b, size_t off, uint64_t v) {
        patch_u32(b, off, static_cast<uint32_t>(v & 0xFFFFFFFFULL));
        patch_u32(b, off + 4, static_cast<uint32_t>(v >> 32));
    };

    const uint32_t ilt_off = 0x28;
    const uint32_t iat_off = 0x48;
    patch_u32(rdata, 0x00, rdata_rva + ilt_off);      // OriginalFirstThunk (ILT)
    patch_u32(rdata, 0x0C, rdata_rva + dll_name_off); // Name
    patch_u32(rdata, 0x10, rdata_rva + iat_off);      // FirstThunk (IAT)

    // Fill ILT and IAT
    uint64_t entries[3] = {
        rdata_rva + hn_exit,
        rdata_rva + hn_stdh,
        rdata_rva + hn_write
    };
    for (int i = 0; i < 3; ++i) {
        patch_u64(rdata, ilt_off + i * 8, entries[i]);
        patch_u64(rdata, iat_off + i * 8, entries[i]);
    }

    // Patch RIP-relative fixups in .text
    for (const auto& fx : cg.fixups()) {
        if (fx.kind == FixupKind::IatCall) {
            uint32_t target_rva = rdata_rva + iat_off + fx.index * 8;
            uint32_t next_rva = text_rva + static_cast<uint32_t>(fx.next_ip);
            patch_i32(text, fx.patch_off, static_cast<int32_t>(target_rva - next_rva));
        } else if (fx.kind == FixupKind::RdataStr) {
            uint32_t target_rva = str_rvas[fx.index];
            uint32_t next_rva = text_rva + static_cast<uint32_t>(fx.next_ip);
            patch_i32(text, fx.patch_off, static_cast<int32_t>(target_rva - next_rva));
        }
    }

    const uint32_t rdata_vsize = static_cast<uint32_t>(rdata.size());
    const uint32_t rdata_raw_size = align_up(rdata_vsize, 0x200);
    const uint32_t size_of_image = rdata_rva + align_up(rdata_vsize, 0x1000);
    const uint32_t headers_size = 0x200;
    const uint32_t text_raw_ptr = headers_size;
    const uint32_t rdata_raw_ptr = text_raw_ptr + text_raw_size;

    // Assemble PE64 file
    std::vector<uint8_t> pe;
    pe.reserve(rdata_raw_ptr + rdata_raw_size);

    // DOS Header (64 bytes)
    pe.resize(0x40, 0);
    pe[0] = 'M'; pe[1] = 'Z';
    patch_u32(pe, 0x3C, 0x40); // e_lfanew = 0x40

    // PE Signature
    pe.push_back('P'); pe.push_back('E'); pe.push_back(0); pe.push_back(0);

    // COFF File Header (20 bytes)
    put_u16(pe, 0x8664); // Machine: AMD64
    put_u16(pe, 2);      // NumberOfSections: .text, .rdata
    put_u32(pe, 0);      // TimeDateStamp
    put_u32(pe, 0);      // PointerToSymbolTable
    put_u32(pe, 0);      // NumberOfSymbols
    put_u16(pe, 0xF0);   // SizeOfOptionalHeader (240 bytes for PE32+)
    put_u16(pe, 0x0022); // Characteristics: EXECUTABLE_IMAGE | LARGE_ADDRESS_AWARE

    // Optional Header PE32+ (240 bytes)
    put_u16(pe, 0x020B);                 // Magic: PE32+
    pe.push_back(1); pe.push_back(0);    // LinkerVersion
    put_u32(pe, text_raw_size);          // SizeOfCode
    put_u32(pe, rdata_raw_size);         // SizeOfInitializedData
    put_u32(pe, 0);                      // SizeOfUninitializedData
    put_u32(pe, text_rva);               // AddressOfEntryPoint
    put_u32(pe, text_rva);               // BaseOfCode
    put_u64(pe, 0x0000000140000000ULL);  // ImageBase
    put_u32(pe, 0x1000);                 // SectionAlignment
    put_u32(pe, 0x200);                  // FileAlignment
    put_u16(pe, 6); put_u16(pe, 0);      // OSVersion 6.0
    put_u16(pe, 0); put_u16(pe, 0);      // ImageVersion
    put_u16(pe, 6); put_u16(pe, 0);      // SubsystemVersion 6.0
    put_u32(pe, 0);                      // Win32VersionValue
    put_u32(pe, size_of_image);          // SizeOfImage
    put_u32(pe, headers_size);           // SizeOfHeaders
    put_u32(pe, 0);                      // CheckSum
    put_u16(pe, 3);                      // Subsystem: WINDOWS_CUI (Console)
    put_u16(pe, 0x8160);                 // DllCharacteristics: NX_COMPAT | DYNAMIC_BASE | HIGH_ENTROPY_VA | TERMINAL_SERVER_AWARE
    put_u64(pe, 0x100000);               // SizeOfStackReserve
    put_u64(pe, 0x1000);                 // SizeOfStackCommit
    put_u64(pe, 0x100000);               // SizeOfHeapReserve
    put_u64(pe, 0x1000);                 // SizeOfHeapCommit
    put_u32(pe, 0);                      // LoaderFlags
    put_u32(pe, 16);                     // NumberOfRvaAndSizes

    // 16 Data Directories (128 bytes)
    for (int i = 0; i < 16; ++i) {
        if (i == 1) { // Import Table
            put_u32(pe, rdata_rva);
            put_u32(pe, 40);
        } else if (i == 12) { // IAT
            put_u32(pe, rdata_rva + iat_off);
            put_u32(pe, 32);
        } else {
            put_u32(pe, 0);
            put_u32(pe, 0);
        }
    }

    auto write_section_hdr = [&](const char name[8], uint32_t vsize, uint32_t rva,
                                 uint32_t raw_size, uint32_t raw_ptr, uint32_t chars) {
        for (int i = 0; i < 8; ++i) pe.push_back(static_cast<uint8_t>(name[i]));
        put_u32(pe, vsize);
        put_u32(pe, rva);
        put_u32(pe, raw_size);
        put_u32(pe, raw_ptr);
        put_u32(pe, 0); put_u32(pe, 0);
        put_u16(pe, 0); put_u16(pe, 0);
        put_u32(pe, chars);
    };

    write_section_hdr(".text\0\0\0",  text_vsize,  text_rva,  text_raw_size,  text_raw_ptr,  0x60000020);
    write_section_hdr(".rdata\0\0",   rdata_vsize, rdata_rva, rdata_raw_size, rdata_raw_ptr, 0x40000040);

    // Pad headers to 0x200
    pe.resize(headers_size, 0);

    // Write .text
    pe.insert(pe.end(), text.begin(), text.end());
    pe.resize(text_raw_ptr + text_raw_size, 0);

    // Write .rdata
    pe.insert(pe.end(), rdata.begin(), rdata.end());
    pe.resize(rdata_raw_ptr + rdata_raw_size, 0);

    return {std::move(pe), ""};
}

} // namespace nesove
