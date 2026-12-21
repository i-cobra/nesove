#include "emit_native.hpp"
#include <cstring>
#include <unordered_map>
#include <unordered_set>

namespace nesove {

namespace {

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
    CallFunc,
    IatCall,
    RdataStr,
};

struct Fixup {
    size_t patch_off = 0;
    size_t next_ip = 0;
    FixupKind kind;
    std::string name;
    uint32_t index = 0;
};

enum class NativeTarget {
    RawBin,
    WindowsPE64,
    LinuxELF64,
};

struct DllImportFunc {
    std::string name;
    uint32_t slot = 0;
};

struct DllImportGroup {
    std::string dll;
    std::vector<DllImportFunc> funcs;
};

class X64CodeGen {
public:
    bool compile(const Program& prog, NativeTarget target) {
        target_ = target;
        for (const auto& rec : prog.records) {
            records_[rec.name] = &rec;
        }

        if (target_ == NativeTarget::WindowsPE64) {
            add_import("KERNEL32.dll", "ExitProcess");    // 0
            add_import("KERNEL32.dll", "GetStdHandle");   // 1
            add_import("KERNEL32.dll", "WriteFile");      // 2
            add_import("KERNEL32.dll", "GetProcessHeap"); // 3
            add_import("KERNEL32.dll", "HeapAlloc");      // 4
            add_import("KERNEL32.dll", "HeapFree");       // 5
            for (const auto& fn : prog.functions) {
                if (fn.is_extern) {
                    uint32_t slot = add_import(fn.extern_lib.empty() ? "KERNEL32.dll" : fn.extern_lib, fn.name);
                    extern_iat_slot_[fn.name] = slot;
                }
            }
        }

        if (target_ != NativeTarget::RawBin) {
            str_nl_    = add_string("\n");
            str_true_  = add_string("true");
            str_false_ = add_string("false");
            str_minus_ = add_string("-");
            str_dot_   = add_string(".");

            emit_start_stub();
            emit_rt_print_str();
            emit_rt_assert_fail();
            emit_rt_strlen();
            emit_rt_print_cstr();
            emit_rt_print_nl();
            emit_rt_print_i64();
            emit_rt_print_bool();
            emit_rt_print_f64();
            if (target_ == NativeTarget::WindowsPE64) {
                emit_rt_alloc();
                emit_rt_free();
            }
        }

        for (const auto& fn : prog.functions) {
            if (fn.is_extern) continue;
            func_offsets_[fn.name] = code_.size();
            emit_func(fn);
        }

        if (prog.entry.has_value()) {
            func_offsets_["__nesove_entry"] = code_.size();
            emit_entry(*prog.entry);
        }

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
    const std::vector<DllImportGroup>& imports() const { return imports_; }
    uint32_t total_imports() const { return total_imports_; }
    const std::string& error() const { return error_; }

private:
    NativeTarget target_ = NativeTarget::WindowsPE64;
    std::vector<uint8_t> code_;
    std::vector<std::string> strings_;
    std::vector<Fixup> fixups_;
    std::vector<DllImportGroup> imports_;
    uint32_t total_imports_ = 0;
    std::unordered_map<std::string, uint32_t> extern_iat_slot_;
    std::unordered_map<std::string, size_t> func_offsets_;
    std::unordered_map<std::string, const DataDecl*> records_;
    std::unordered_map<std::string, int32_t> local_offsets_;
    std::unordered_map<std::string, int> local_regs_; // 0=rbx, 1=r12, 2=r13, 3=r14, 4=r15
    std::unordered_set<std::string> addressed_vars_;
    int next_reg_slot_ = 0;
    int32_t next_local_ = 8;
    std::vector<size_t> ret_jumps_;
    struct LoopCtx {
        std::vector<size_t> break_jumps;
        std::vector<size_t> continue_jumps;
    };
    std::vector<LoopCtx> loop_stack_;
    std::string error_;

    uint32_t str_nl_ = 0;
    uint32_t str_true_ = 0;
    uint32_t str_false_ = 0;
    uint32_t str_minus_ = 0;
    uint32_t str_dot_ = 0;

    void emit(uint8_t b) { code_.push_back(b); }
    void emit(std::initializer_list<uint8_t> bs) {
        for (uint8_t b : bs) code_.push_back(b);
    }

    uint32_t add_string(const std::string& s) {
        uint32_t idx = static_cast<uint32_t>(strings_.size());
        strings_.push_back(s);
        return idx;
    }

    uint32_t add_import(const std::string& dll, const std::string& func) {
        uint32_t slot = total_imports_++;
        for (auto& g : imports_) {
            if (g.dll == dll) {
                g.funcs.push_back({func, slot});
                return slot;
            }
        }
        imports_.push_back({dll, {{func, slot}}});
        return slot;
    }

    void emit_call_func(const std::string& name, bool has_shadow = false) {
        auto it = extern_iat_slot_.find(name);
        if (it != extern_iat_slot_.end()) {
            if (!has_shadow) emit({0x48, 0x83, 0xEC, 0x20}); // sub rsp, 32 (shadow space)
            emit_iat_call(it->second);
            if (!has_shadow) emit({0x48, 0x83, 0xC4, 0x20}); // add rsp, 32
            return;
        }
        emit(0xE8);
        size_t off = code_.size();
        put_u32(code_, 0);
        fixups_.push_back({off, code_.size(), FixupKind::CallFunc, name, 0});
    }

    void emit_iat_call(uint32_t slot) {
        emit({0xFF, 0x15});
        size_t off = code_.size();
        put_u32(code_, 0);
        fixups_.push_back({off, code_.size(), FixupKind::IatCall, "", slot});
    }

    void emit_lea_rax_str(uint32_t str_idx) {
        emit({0x48, 0x8D, 0x05});
        size_t off = code_.size();
        put_u32(code_, 0);
        fixups_.push_back({off, code_.size(), FixupKind::RdataStr, "", str_idx});
    }

    void emit_lea_rcx_str(uint32_t str_idx) {
        emit({0x48, 0x8D, 0x0D});
        size_t off = code_.size();
        put_u32(code_, 0);
        fixups_.push_back({off, code_.size(), FixupKind::RdataStr, "", str_idx});
    }

    void emit_mov_rax_imm64(uint64_t val) {
        emit({0x48, 0xB8});
        put_u64(code_, val);
    }

    void emit_mov_rbp_off_from_rax(int32_t neg_off) {
        emit({0x48, 0x89, 0x85});
        put_u32(code_, static_cast<uint32_t>(-neg_off));
    }

    void emit_mov_rax_from_rbp_off(int32_t neg_off) {
        emit({0x48, 0x8B, 0x85});
        put_u32(code_, static_cast<uint32_t>(-neg_off));
    }

    void emit_lea_rax_rbp_off(int32_t neg_off) {
        emit({0x48, 0x8D, 0x85});
        put_u32(code_, static_cast<uint32_t>(-neg_off));
    }

    void emit_start_stub() {
        if (target_ == NativeTarget::LinuxELF64) {
            // Linux x86-64: align stack, call __nesove_entry, sys_exit(0)
            emit({0x48, 0x83, 0xE4, 0xF0}); // and rsp, -16
            emit_call_func("__nesove_entry");
            emit({0x48, 0xC7, 0xC0, 0x3C, 0x00, 0x00, 0x00}); // mov rax, 60 (SYS_exit)
            emit({0x48, 0x31, 0xFF});                         // xor rdi, rdi
            emit({0x0F, 0x05});                               // syscall
            emit(0xCC);
            return;
        }
        emit({0x48, 0x83, 0xEC, 0x28});
        emit_call_func("__nesove_entry");
        emit({0x31, 0xC9});
        emit_iat_call(0);
        emit(0xCC);
    }

    void emit_rt_assert_fail() {
        func_offsets_["__rt_assert_fail"] = code_.size();
        if (target_ == NativeTarget::LinuxELF64) {
            emit({0x48, 0xC7, 0xC0, 0x3C, 0x00, 0x00, 0x00}); // mov rax, 60 (SYS_exit)
            emit({0x48, 0xC7, 0xC7, 0x01, 0x00, 0x00, 0x00}); // mov rdi, 1
            emit({0x0F, 0x05});                               // syscall
            emit(0xCC);
            return;
        }
        emit({0x48, 0x83, 0xE4, 0xF0}); // and rsp, -16
        emit({0x48, 0x83, 0xEC, 0x20}); // sub rsp, 32
        emit({0xB9, 0x01, 0x00, 0x00, 0x00}); // mov ecx, 1
        emit_iat_call(0);               // ExitProcess(1)
        emit(0xCC);
    }

    void emit_rt_print_str() {
        func_offsets_["__rt_print_str"] = code_.size();
        if (target_ == NativeTarget::LinuxELF64) {
            // rcx = ptr, rdx = len -> Linux sys_write(1, rsi=rcx, rdx=rdx)
            emit({0x55});
            emit({0x48, 0x89, 0xE5});
            emit({0x48, 0x89, 0xCE});                         // mov rsi, rcx
            emit({0x48, 0xC7, 0xC7, 0x01, 0x00, 0x00, 0x00}); // mov rdi, 1 (stdout)
            emit({0x48, 0xC7, 0xC0, 0x01, 0x00, 0x00, 0x00}); // mov rax, 1 (SYS_write)
            emit({0x0F, 0x05});                               // syscall
            emit({0x48, 0x89, 0xEC});
            emit({0x5D});
            emit({0xC3});
            return;
        }
        emit({0x55});
        emit({0x48, 0x89, 0xE5});
        emit({0x48, 0x83, 0xEC, 0x40});
        emit({0x48, 0x89, 0x4D, 0xF8});
        emit({0x48, 0x89, 0x55, 0xF0});
        emit({0xB9, 0xF5, 0xFF, 0xFF, 0xFF});
        emit_iat_call(1);
        emit({0x48, 0x89, 0xC1});
        emit({0x48, 0x8B, 0x55, 0xF8});
        emit({0x4C, 0x8B, 0x45, 0xF0});
        emit({0x4C, 0x8D, 0x4D, 0xE8});
        emit({0x48, 0xC7, 0x44, 0x24, 0x20, 0x00, 0x00, 0x00, 0x00});
        emit_iat_call(2);
        emit({0x48, 0x89, 0xEC});
        emit({0x5D});
        emit({0xC3});
    }

    void emit_rt_strlen() {
        func_offsets_["__rt_strlen"] = code_.size();
        emit({0x48, 0x31, 0xC0});             // xor rax, rax
        size_t loop = code_.size();
        emit({0x80, 0x3C, 0x01, 0x00});       // cmp byte ptr [rcx + rax], 0
        emit({0x74, 0x05});                   // je +5 (ret)
        emit({0x48, 0xFF, 0xC0});             // inc rax
        emit({0xEB});                         // jmp loop
        int8_t back = static_cast<int8_t>(static_cast<int64_t>(loop) - static_cast<int64_t>(code_.size() + 1));
        emit(static_cast<uint8_t>(back));
        emit(0xC3);                           // ret
    }

    void emit_rt_print_cstr() {
        func_offsets_["__rt_print_cstr"] = code_.size();
        emit({0x48, 0x31, 0xD2});
        size_t loop = code_.size();
        emit({0x80, 0x3C, 0x11, 0x00});
        emit({0x74, 0x05});
        emit({0x48, 0xFF, 0xC2});
        emit({0xEB});
        int8_t back = static_cast<int8_t>(static_cast<int64_t>(loop) - static_cast<int64_t>(code_.size() + 1));
        emit(static_cast<uint8_t>(back));
        emit(0xE9);
        size_t off = code_.size();
        put_u32(code_, 0);
        fixups_.push_back({off, code_.size(), FixupKind::CallFunc, "__rt_print_str", 0});
    }

    void emit_rt_print_nl() {
        func_offsets_["__rt_print_nl"] = code_.size();
        emit_lea_rcx_str(str_nl_);
        emit({0x48, 0xC7, 0xC2, 0x01, 0x00, 0x00, 0x00});
        emit(0xE9);
        size_t off = code_.size();
        put_u32(code_, 0);
        fixups_.push_back({off, code_.size(), FixupKind::CallFunc, "__rt_print_str", 0});
    }

    void emit_rt_print_bool() {
        func_offsets_["__rt_print_bool"] = code_.size();
        emit({0x48, 0x85, 0xC9});
        emit({0x74});
        size_t jz_off = code_.size();
        emit(0);
        emit_lea_rcx_str(str_true_);
        emit({0x48, 0xC7, 0xC2, 0x04, 0x00, 0x00, 0x00});
        emit(0xE9);
        size_t off1 = code_.size();
        put_u32(code_, 0);
        fixups_.push_back({off1, code_.size(), FixupKind::CallFunc, "__rt_print_str", 0});
        code_[jz_off] = static_cast<uint8_t>(code_.size() - (jz_off + 1));
        emit_lea_rcx_str(str_false_);
        emit({0x48, 0xC7, 0xC2, 0x05, 0x00, 0x00, 0x00});
        emit(0xE9);
        size_t off2 = code_.size();
        put_u32(code_, 0);
        fixups_.push_back({off2, code_.size(), FixupKind::CallFunc, "__rt_print_str", 0});
    }

    void emit_rt_print_i64() {
        func_offsets_["__rt_print_i64"] = code_.size();
        emit({0x55});
        emit({0x48, 0x89, 0xE5});
        emit({0x48, 0x83, 0xEC, 0x50});
        emit({0x49, 0x89, 0xE8});             // mov r8, rbp
        emit({0x45, 0x31, 0xC9});             // xor r9d, r9d
        emit({0x48, 0x89, 0xC8});             // mov rax, rcx
        emit({0x48, 0x85, 0xC0});             // test rax, rax
        emit({0x7D, 0x06});                   // jge +6
        emit({0x48, 0xF7, 0xD8});             // neg rax
        emit({0x41, 0xB1, 0x01});             // mov r9b, 1
        emit({0x41, 0xBA, 0x0A, 0x00, 0x00, 0x00});
        size_t loop_start = code_.size();
        emit({0x48, 0x31, 0xD2});
        emit({0x49, 0xF7, 0xF2});
        emit({0x80, 0xC2, 0x30});
        emit({0x49, 0xFF, 0xC8});
        emit({0x41, 0x88, 0x10});
        emit({0x48, 0x85, 0xC0});
        emit({0x75});
        int8_t back = static_cast<int8_t>(static_cast<int64_t>(loop_start) - static_cast<int64_t>(code_.size() + 1));
        emit(static_cast<uint8_t>(back));

        emit({0x45, 0x84, 0xC9});
        emit({0x74, 0x07});
        emit({0x49, 0xFF, 0xC8});
        emit({0x41, 0xC6, 0x00, 0x2D});

        emit({0x4C, 0x89, 0xC1});
        emit({0x48, 0x89, 0xEA});
        emit({0x4C, 0x29, 0xC2});
        emit_call_func("__rt_print_str");

        emit({0x48, 0x89, 0xEC});
        emit({0x5D});
        emit({0xC3});
    }

    void emit_rt_print_f64() {
        func_offsets_["__rt_print_f64"] = code_.size();
        emit({0x55});
        emit({0x48, 0x89, 0xE5});
        emit({0x48, 0x83, 0xEC, 0x50});

        emit({0x48, 0x89, 0x4D, 0xF8});
        emit({0x48, 0x85, 0xC9});
        emit({0x79});
        size_t jns_off = code_.size();
        emit(0);
        emit({0x48, 0xB8}); put_u64(code_, 0x7FFFFFFFFFFFFFFFULL);
        emit({0x48, 0x21, 0x45, 0xF8});
        emit_lea_rcx_str(str_minus_);
        emit({0x48, 0xC7, 0xC2, 0x01, 0x00, 0x00, 0x00});
        emit_call_func("__rt_print_str");

        code_[jns_off] = static_cast<uint8_t>(code_.size() - (jns_off + 1));
        emit({0x48, 0x8B, 0x45, 0xF8});
        emit({0x66, 0x48, 0x0F, 0x6E, 0xC0});
        emit({0xF2, 0x48, 0x0F, 0x2C, 0xC8});
        emit({0x48, 0x89, 0x4D, 0xF0});
        emit_call_func("__rt_print_i64");

        emit({0x48, 0x8B, 0x45, 0xF8});
        emit({0x66, 0x48, 0x0F, 0x6E, 0xC0});
        emit({0x48, 0x8B, 0x4D, 0xF0});
        emit({0xF2, 0x48, 0x0F, 0x2A, 0xC9});
        emit({0xF2, 0x0F, 0x5C, 0xC1});
        double scale = 1000000.0;
        uint64_t scale_bits; std::memcpy(&scale_bits, &scale, 8);
        emit_mov_rax_imm64(scale_bits);
        emit({0x66, 0x48, 0x0F, 0x6E, 0xC8});
        emit({0xF2, 0x0F, 0x59, 0xC1});
        double half = 0.5;
        uint64_t half_bits; std::memcpy(&half_bits, &half, 8);
        emit_mov_rax_imm64(half_bits);
        emit({0x66, 0x48, 0x0F, 0x6E, 0xC8});
        emit({0xF2, 0x0F, 0x58, 0xC1});
        emit({0xF2, 0x48, 0x0F, 0x2C, 0xC0});

        emit({0x48, 0x85, 0xC0});
        emit({0x0F, 0x84});
        size_t jz_done = code_.size();
        put_u32(code_, 0);

        emit({0x48, 0x89, 0x45, 0xE8});
        emit_lea_rcx_str(str_dot_);
        emit({0x48, 0xC7, 0xC2, 0x01, 0x00, 0x00, 0x00});
        emit_call_func("__rt_print_str");

        emit({0x48, 0x8B, 0x45, 0xE8});
        emit({0x4C, 0x8D, 0x45, 0xDD});
        emit({0x41, 0xB9, 0x06, 0x00, 0x00, 0x00});
        emit({0x41, 0xBA, 0x0A, 0x00, 0x00, 0x00});
        size_t fl = code_.size();
        emit({0x48, 0x31, 0xD2});
        emit({0x49, 0xF7, 0xF2});
        emit({0x80, 0xC2, 0x30});
        emit({0x41, 0x88, 0x10});
        emit({0x49, 0xFF, 0xC8});
        emit({0x41, 0xFF, 0xC9});
        emit({0x75});
        emit(static_cast<uint8_t>(static_cast<int8_t>(static_cast<int64_t>(fl) - static_cast<int64_t>(code_.size() + 1))));

        emit({0x48, 0xC7, 0xC2, 0x06, 0x00, 0x00, 0x00});
        emit({0x48, 0x8D, 0x4D, 0xD8});
        size_t strip = code_.size();
        emit({0x80, 0x7C, 0x11, 0xFF, 0x30});
        emit({0x75, 0x05});
        emit({0x48, 0xFF, 0xCA});
        emit({0xEB});
        emit(static_cast<uint8_t>(static_cast<int8_t>(static_cast<int64_t>(strip) - static_cast<int64_t>(code_.size() + 1))));

        emit_call_func("__rt_print_str");

        patch_i32(code_, jz_done, static_cast<int32_t>(code_.size() - (jz_done + 4)));
        emit({0x48, 0x89, 0xEC});
        emit({0x5D});
        emit({0xC3});
    }

    // __rt_alloc(rcx = bytes) -> HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY=8, bytes)
    void emit_rt_alloc() {
        func_offsets_["__rt_alloc"] = code_.size();
        emit({0x55});
        emit({0x48, 0x89, 0xE5});
        emit({0x48, 0x83, 0xEC, 0x30});
        emit({0x48, 0x89, 0x4D, 0xF8}); // [rbp-8] = bytes
        emit_iat_call(3);               // GetProcessHeap() -> rax
        emit({0x48, 0x89, 0xC1});       // rcx = heap
        emit({0xBA, 0x08, 0x00, 0x00, 0x00}); // edx = 8 (HEAP_ZERO_MEMORY)
        emit({0x4C, 0x8B, 0x45, 0xF8}); // r8 = bytes
        emit_iat_call(4);               // HeapAlloc -> rax
        emit({0x48, 0x89, 0xEC});
        emit({0x5D});
        emit({0xC3});
    }

    // __rt_free(rcx = ptr) -> HeapFree(GetProcessHeap(), 0, ptr)
    void emit_rt_free() {
        func_offsets_["__rt_free"] = code_.size();
        emit({0x55});
        emit({0x48, 0x89, 0xE5});
        emit({0x48, 0x83, 0xEC, 0x30});
        emit({0x48, 0x89, 0x4D, 0xF8}); // [rbp-8] = ptr
        emit_iat_call(3);               // GetProcessHeap() -> rax
        emit({0x48, 0x89, 0xC1});       // rcx = heap
        emit({0x31, 0xD2});             // xor edx, edx
        emit({0x4C, 0x8B, 0x45, 0xF8}); // r8 = ptr
        emit_iat_call(5);               // HeapFree
        emit({0x48, 0x89, 0xEC});
        emit({0x5D});
        emit({0xC3});
    }

    void emit_load_reg(int slot) {
        if (slot == 0) emit({0x48, 0x89, 0xD8});      // mov rax, rbx
        else if (slot == 1) emit({0x4C, 0x89, 0xE0}); // mov rax, r12
        else if (slot == 2) emit({0x4C, 0x89, 0xE8}); // mov rax, r13
        else if (slot == 3) emit({0x4C, 0x89, 0xF0}); // mov rax, r14
        else if (slot == 4) emit({0x4C, 0x89, 0xF8}); // mov rax, r15
    }

    void emit_store_reg(int slot) {
        if (slot == 0) emit({0x48, 0x89, 0xC3});      // mov rbx, rax
        else if (slot == 1) emit({0x49, 0x89, 0xC4}); // mov r12, rax
        else if (slot == 2) emit({0x49, 0x89, 0xC5}); // mov r13, rax
        else if (slot == 3) emit({0x49, 0x89, 0xC6}); // mov r14, rax
        else if (slot == 4) emit({0x49, 0x89, 0xC7}); // mov r15, rax
    }

    void emit_load_var(const std::string& name) {
        auto it = local_regs_.find(name);
        if (it != local_regs_.end()) { emit_load_reg(it->second); return; }
        emit_mov_rax_from_rbp_off(local_offsets_[name]);
    }

    void emit_store_var(const std::string& name) {
        auto it = local_regs_.find(name);
        if (it != local_regs_.end()) { emit_store_reg(it->second); return; }
        emit_mov_rbp_off_from_rax(local_offsets_[name]);
    }

    void collect_addressed_expr(const Expr& expr) {
        if (auto* r = dynamic_cast<const RefExpr*>(&expr)) {
            addressed_vars_.insert(r->target_name);
        } else if (auto* u = dynamic_cast<const UnaryExpr*>(&expr)) {
            collect_addressed_expr(*u->operand);
        } else if (auto* b = dynamic_cast<const BinaryExpr*>(&expr)) {
            collect_addressed_expr(*b->lhs);
            collect_addressed_expr(*b->rhs);
        } else if (auto* c = dynamic_cast<const CallExpr*>(&expr)) {
            for (const auto& a : c->args) collect_addressed_expr(*a);
        } else if (auto* fa = dynamic_cast<const FieldAccessExpr*>(&expr)) {
            collect_addressed_expr(*fa->object);
        } else if (auto* mc = dynamic_cast<const MethodCallExpr*>(&expr)) {
            collect_addressed_expr(*mc->object);
            for (const auto& a : mc->args) collect_addressed_expr(*a);
        } else if (auto* ix = dynamic_cast<const IndexExpr*>(&expr)) {
            collect_addressed_expr(*ix->object);
            collect_addressed_expr(*ix->index);
        } else if (auto* ar = dynamic_cast<const ArrayLitExpr*>(&expr)) {
            for (const auto& el : ar->elements) collect_addressed_expr(*el);
        } else if (auto* is = dynamic_cast<const InterpStringExpr*>(&expr)) {
            for (const auto& p : is->parts) if (p.is_expr && p.expr) collect_addressed_expr(*p.expr);
        }
    }

    void collect_addressed_stmts(const std::vector<StmtPtr>& stmts) {
        for (const auto& s : stmts) {
            if (auto* vd = dynamic_cast<const VarDeclStmt*>(s.get())) collect_addressed_expr(*vd->init);
            else if (auto* as = dynamic_cast<const AssignStmt*>(s.get())) collect_addressed_expr(*as->value);
            else if (auto* fa = dynamic_cast<const FieldAssignStmt*>(s.get())) { collect_addressed_expr(*fa->object); collect_addressed_expr(*fa->value); }
            else if (auto* ia = dynamic_cast<const IndexAssignStmt*>(s.get())) { collect_addressed_expr(*ia->object); collect_addressed_expr(*ia->index); collect_addressed_expr(*ia->value); }
            else if (auto* ret = dynamic_cast<const ReturnStmt*>(s.get())) { if (ret->value) collect_addressed_expr(*ret->value); }
            else if (auto* ifs = dynamic_cast<const IfStmt*>(s.get())) { collect_addressed_expr(*ifs->condition); collect_addressed_stmts(ifs->then_body); collect_addressed_stmts(ifs->else_body); }
            else if (auto* rep = dynamic_cast<const RepeatStmt*>(s.get())) { collect_addressed_expr(*rep->count); collect_addressed_stmts(rep->body); }
            else if (auto* wh = dynamic_cast<const WhileStmt*>(s.get())) { collect_addressed_expr(*wh->condition); collect_addressed_stmts(wh->body); }
            else if (auto* mb = dynamic_cast<const MemoryBlockStmt*>(s.get())) collect_addressed_stmts(mb->body);
            else if (auto* es = dynamic_cast<const ExprStmt*>(s.get())) collect_addressed_expr(*es->expr);
        }
    }

    int32_t alloc_local(const std::string& name) {
        if (!addressed_vars_.count(name) && next_reg_slot_ < 5) {
            local_regs_[name] = next_reg_slot_++;
            return -1;
        }
        int32_t off = next_local_;
        next_local_ += 8;
        local_offsets_[name] = off;
        return off;
    }

    // Fast-path for simple leaf functions (e.g. add(a, b) -> 89 C8 01 D0 C3)
    bool try_emit_leaf_func(const FuncDecl& fn) {
        if (fn.body.size() != 1 || fn.params.size() > 2) return false;
        auto* ret = dynamic_cast<const ReturnStmt*>(fn.body[0].get());
        if (!ret || !ret->value) return false;
        auto* bin = dynamic_cast<const BinaryExpr*>(ret->value.get());
        if (!bin || !fn.return_type.is_int()) return false;
        auto* li = dynamic_cast<const IdentExpr*>(bin->lhs.get());
        auto* ri = dynamic_cast<const IdentExpr*>(bin->rhs.get());
        if (!li || !ri) return false;

        int l_idx = -1, r_idx = -1;
        for (size_t i = 0; i < fn.params.size(); ++i) {
            if (fn.params[i].name == li->name) l_idx = static_cast<int>(i);
            if (fn.params[i].name == ri->name) r_idx = static_cast<int>(i);
        }
        if (l_idx < 0 || r_idx < 0) return false;
        bool is32 = (fn.return_type.bit_width() == 32);

        if (bin->op == TokenKind::Plus && l_idx == 0 && r_idx == 1) {
            if (is32) emit({0x89, 0xC8, 0x01, 0xD0, 0xC3}); // mov eax, ecx; add eax, edx; ret
            else      emit({0x48, 0x89, 0xC8, 0x48, 0x01, 0xD0, 0xC3});
            return true;
        }
        if (bin->op == TokenKind::Minus && l_idx == 0 && r_idx == 1) {
            if (is32) emit({0x89, 0xC8, 0x29, 0xD0, 0xC3}); // mov eax, ecx; sub eax, edx; ret
            else      emit({0x48, 0x89, 0xC8, 0x48, 0x29, 0xD0, 0xC3});
            return true;
        }
        if (bin->op == TokenKind::Star && l_idx == 0 && r_idx == 0) {
            if (is32) emit({0x89, 0xC8, 0x0F, 0xAF, 0xC1, 0xC3}); // mov eax, ecx; imul eax, ecx; ret
            else      emit({0x48, 0x89, 0xC8, 0x48, 0x0F, 0xAF, 0xC1, 0xC3});
            return true;
        }
        return false;
    }

    int32_t alloc_stack_bytes(int32_t bytes) {
        next_local_ += bytes;
        return next_local_ - 8;
    }

    void emit_save_callee_regs() {
        emit({0x48, 0x89, 0x5D, 0xF8}); // mov [rbp-8], rbx
        emit({0x4C, 0x89, 0x65, 0xF0}); // mov [rbp-16], r12
        emit({0x4C, 0x89, 0x6D, 0xE8}); // mov [rbp-24], r13
        emit({0x4C, 0x89, 0x75, 0xE0}); // mov [rbp-32], r14
        emit({0x4C, 0x89, 0x7D, 0xD8}); // mov [rbp-40], r15
    }

    void emit_restore_callee_regs() {
        emit({0x48, 0x8B, 0x5D, 0xF8}); // mov rbx, [rbp-8]
        emit({0x4C, 0x8B, 0x65, 0xF0}); // mov r12, [rbp-16]
        emit({0x4C, 0x8B, 0x6D, 0xE8}); // mov r13, [rbp-24]
        emit({0x4C, 0x8B, 0x75, 0xE0}); // mov r14, [rbp-32]
        emit({0x4C, 0x8B, 0x7D, 0xD8}); // mov r15, [rbp-40]
    }

    void emit_func(const FuncDecl& fn) {
        if (try_emit_leaf_func(fn)) return;

        local_offsets_.clear();
        local_regs_.clear();
        addressed_vars_.clear();
        collect_addressed_stmts(fn.body);
        next_reg_slot_ = 0;
        next_local_ = 48; // [rbp-8..rbp-40] reserved for saved rbx, r12..r15
        ret_jumps_.clear();

        emit({0x55});
        emit({0x48, 0x89, 0xE5});
        emit({0x48, 0x81, 0xEC});
        size_t frame_patch = code_.size();
        put_u32(code_, 0);
        emit_save_callee_regs();

        for (size_t i = 0; i < fn.params.size(); ++i) {
            int32_t off = alloc_local(fn.params[i].name);
            if (off < 0) {
                if (i == 0) emit({0x48, 0x89, 0xC8});      // mov rax, rcx
                else if (i == 1) emit({0x48, 0x89, 0xD0}); // mov rax, rdx
                else if (i == 2) emit({0x4C, 0x89, 0xC0}); // mov rax, r8
                else if (i == 3) emit({0x4C, 0x89, 0xC8}); // mov rax, r9
                else {
                    int32_t src_off = 48 + static_cast<int32_t>(i - 4) * 8;
                    emit({0x48, 0x8B, 0x85});
                    put_u32(code_, static_cast<uint32_t>(src_off));
                }
                emit_store_var(fn.params[i].name);
            } else {
                if (i == 0) { emit({0x48, 0x89, 0x8D}); put_u32(code_, static_cast<uint32_t>(-off)); }
                else if (i == 1) { emit({0x48, 0x89, 0x95}); put_u32(code_, static_cast<uint32_t>(-off)); }
                else if (i == 2) { emit({0x4C, 0x89, 0x85}); put_u32(code_, static_cast<uint32_t>(-off)); }
                else if (i == 3) { emit({0x4C, 0x89, 0x8D}); put_u32(code_, static_cast<uint32_t>(-off)); }
                else {
                    int32_t src_off = 48 + static_cast<int32_t>(i - 4) * 8;
                    emit({0x48, 0x8B, 0x85});
                    put_u32(code_, static_cast<uint32_t>(src_off));
                    emit_mov_rbp_off_from_rax(off);
                }
            }
        }

        for (const auto& s : fn.body) emit_stmt(*s);

        size_t epilogue = code_.size();
        for (size_t jmp_off : ret_jumps_) {
            patch_i32(code_, jmp_off, static_cast<int32_t>(epilogue - (jmp_off + 4)));
        }

        uint32_t frame = align_up(static_cast<uint32_t>(next_local_ + 64), 16);
        patch_i32(code_, frame_patch, static_cast<int32_t>(frame));

        emit_restore_callee_regs();
        emit({0x48, 0x89, 0xEC});
        emit({0x5D});
        emit({0xC3});
    }

    void emit_entry(const EntryDecl& entry) {
        local_offsets_.clear();
        local_regs_.clear();
        addressed_vars_.clear();
        collect_addressed_stmts(entry.body);
        next_reg_slot_ = 0;
        next_local_ = 48;
        ret_jumps_.clear();

        emit({0x55});
        emit({0x48, 0x89, 0xE5});
        emit({0x48, 0x81, 0xEC});
        size_t frame_patch = code_.size();
        put_u32(code_, 0);
        emit_save_callee_regs();

        for (const auto& s : entry.body) emit_stmt(*s);

        size_t epilogue = code_.size();
        for (size_t jmp_off : ret_jumps_) {
            patch_i32(code_, jmp_off, static_cast<int32_t>(epilogue - (jmp_off + 4)));
        }

        uint32_t frame = align_up(static_cast<uint32_t>(next_local_ + 64), 16);
        patch_i32(code_, frame_patch, static_cast<int32_t>(frame));

        emit_restore_callee_regs();
        emit({0x48, 0x89, 0xEC});
        emit({0x5D});
        emit({0xC3});
    }

    void emit_stmt(const Stmt& stmt) {
        if (auto* vd = dynamic_cast<const VarDeclStmt*>(&stmt)) {
            alloc_local(vd->name);
            emit_expr(*vd->init);
            emit_store_var(vd->name);
            return;
        }
        if (auto* as = dynamic_cast<const AssignStmt*>(&stmt)) {
            if (as->op == TokenKind::Eq) {
                emit_expr(*as->value);
                emit_store_var(as->target);
            } else {
                emit_expr(*as->value);
                emit({0x50});
                emit_load_var(as->target);
                emit({0x59});
                if (as->target_type.is_float()) {
                    emit({0x66, 0x48, 0x0F, 0x6E, 0xC0});
                    if (as->value->inferred_type.is_float()) emit({0x66, 0x48, 0x0F, 0x6E, 0xC9});
                    else emit({0xF2, 0x48, 0x0F, 0x2A, 0xC9});
                    if (as->op == TokenKind::PlusEq)  emit({0xF2, 0x0F, 0x58, 0xC1});
                    if (as->op == TokenKind::MinusEq) emit({0xF2, 0x0F, 0x5C, 0xC1});
                    if (as->op == TokenKind::StarEq)  emit({0xF2, 0x0F, 0x59, 0xC1});
                    if (as->op == TokenKind::SlashEq) emit({0xF2, 0x0F, 0x5E, 0xC1});
                    emit({0x66, 0x48, 0x0F, 0x7E, 0xC0});
                } else {
                    if (as->op == TokenKind::PlusEq)  emit({0x48, 0x01, 0xC8});
                    if (as->op == TokenKind::MinusEq) emit({0x48, 0x29, 0xC8});
                    if (as->op == TokenKind::StarEq)  emit({0x48, 0x0F, 0xAF, 0xC1});
                    if (as->op == TokenKind::SlashEq) { emit({0x48, 0x99}); emit({0x48, 0xF7, 0xF9}); }
                    if (as->op == TokenKind::PercentEq) { emit({0x48, 0x99}); emit({0x48, 0xF7, 0xF9}); emit({0x48, 0x89, 0xD0}); }
                }
                emit_store_var(as->target);
            }
            return;
        }
        if (auto* fa = dynamic_cast<const FieldAssignStmt*>(&stmt)) {
            emit_expr(*fa->object);
            emit({0x50}); // push base ptr
            emit_expr(*fa->value);
            emit({0x59}); // pop rcx (base ptr)
            const std::string& rec_name = fa->object->inferred_type.record_name;
            int32_t field_off = 0;
            auto it = records_.find(rec_name);
            if (it != records_.end()) {
                for (size_t i = 0; i < it->second->fields.size(); ++i) {
                    if (it->second->fields[i].name == fa->field) {
                        field_off = static_cast<int32_t>(i * 8);
                        break;
                    }
                }
            }
            if (fa->op == TokenKind::Eq) {
                // mov [rcx + field_off], rax -> 48 89 81 disp32
                emit({0x48, 0x89, 0x81});
                put_u32(code_, static_cast<uint32_t>(field_off));
            } else {
                // Load existing into rdx, apply op with rhs in rax
                emit({0x48, 0x89, 0xC2}); // mov rdx, rax (rhs)
                emit({0x48, 0x8B, 0x81}); put_u32(code_, static_cast<uint32_t>(field_off)); // mov rax, [rcx+off]
                if (fa->op == TokenKind::PlusEq)  emit({0x48, 0x01, 0xD0}); // add rax, rdx
                if (fa->op == TokenKind::MinusEq) emit({0x48, 0x29, 0xD0}); // sub rax, rdx
                if (fa->op == TokenKind::StarEq)  emit({0x48, 0x0F, 0xAF, 0xC2}); // imul rax, rdx
                emit({0x48, 0x89, 0x81}); put_u32(code_, static_cast<uint32_t>(field_off));
            }
            return;
        }
        if (auto* ia = dynamic_cast<const IndexAssignStmt*>(&stmt)) {
            emit_expr(*ia->object);
            emit({0x50}); // push base ptr
            emit_expr(*ia->index);
            emit({0x50}); // push index
            emit_expr(*ia->value);
            emit({0x5A}); // pop rdx (index)
            emit({0x59}); // pop rcx (base ptr)
            if (ia->op == TokenKind::Eq) {
                // mov [rcx + rdx*8 + 8], rax -> 48 89 44 D1 08
                emit({0x48, 0x89, 0x44, 0xD1, 0x08});
            } else {
                emit({0x49, 0x89, 0xC0}); // mov r8, rax (rhs)
                emit({0x48, 0x8B, 0x44, 0xD1, 0x08}); // mov rax, [rcx + rdx*8 + 8]
                if (ia->op == TokenKind::PlusEq)  emit({0x4C, 0x01, 0xC0}); // add rax, r8
                if (ia->op == TokenKind::MinusEq) emit({0x4C, 0x29, 0xC0}); // sub rax, r8
                if (ia->op == TokenKind::StarEq)  emit({0x49, 0x0F, 0xAF, 0xC0}); // imul rax, r8
                emit({0x48, 0x89, 0x44, 0xD1, 0x08});
            }
            return;
        }
        if (dynamic_cast<const BreakStmt*>(&stmt)) {
            emit(0xE9);
            loop_stack_.back().break_jumps.push_back(code_.size());
            put_u32(code_, 0);
            return;
        }
        if (dynamic_cast<const ContinueStmt*>(&stmt)) {
            emit(0xE9);
            loop_stack_.back().continue_jumps.push_back(code_.size());
            put_u32(code_, 0);
            return;
        }
        if (auto* ret = dynamic_cast<const ReturnStmt*>(&stmt)) {
            if (ret->value) emit_expr(*ret->value);
            emit(0xE9);
            ret_jumps_.push_back(code_.size());
            put_u32(code_, 0);
            return;
        }
        if (auto* ifs = dynamic_cast<const IfStmt*>(&stmt)) {
            emit_expr(*ifs->condition);
            emit({0x48, 0x85, 0xC0});
            emit({0x0F, 0x84});
            size_t jz_patch = code_.size();
            put_u32(code_, 0);

            for (const auto& s : ifs->then_body) emit_stmt(*s);

            if (!ifs->else_body.empty()) {
                emit(0xE9);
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
            alloc_local(iv);
            int32_t lim_off = alloc_stack_bytes(8);
            emit_expr(*rep->count);
            emit_mov_rbp_off_from_rax(lim_off);
            emit({0x48, 0x31, 0xC0});
            emit_store_var(iv);

            size_t loop_top = code_.size();
            emit_load_var(iv);
            emit({0x48, 0x3B, 0x85});
            put_u32(code_, static_cast<uint32_t>(-lim_off));
            emit({0x0F, 0x8D});
            size_t jge_patch = code_.size();
            put_u32(code_, 0);

            loop_stack_.push_back({});
            for (const auto& s : rep->body) emit_stmt(*s);

            size_t cont_target = code_.size();
            for (size_t cj : loop_stack_.back().continue_jumps) {
                patch_i32(code_, cj, static_cast<int32_t>(cont_target - (cj + 4)));
            }

            emit_load_var(iv);
            emit({0x48, 0xFF, 0xC0});
            emit_store_var(iv);
            emit(0xE9);
            put_u32(code_, static_cast<uint32_t>(static_cast<int32_t>(loop_top - (code_.size() + 4))));
            size_t end_target = code_.size();
            patch_i32(code_, jge_patch, static_cast<int32_t>(end_target - (jge_patch + 4)));
            for (size_t bj : loop_stack_.back().break_jumps) {
                patch_i32(code_, bj, static_cast<int32_t>(end_target - (bj + 4)));
            }
            loop_stack_.pop_back();
            return;
        }
        if (auto* wh = dynamic_cast<const WhileStmt*>(&stmt)) {
            size_t loop_top = code_.size();
            emit_expr(*wh->condition);
            emit({0x48, 0x85, 0xC0});
            emit({0x0F, 0x84});
            size_t jz_patch = code_.size();
            put_u32(code_, 0);
            loop_stack_.push_back({});
            for (const auto& s : wh->body) emit_stmt(*s);
            for (size_t cj : loop_stack_.back().continue_jumps) {
                patch_i32(code_, cj, static_cast<int32_t>(loop_top - (cj + 4)));
            }
            emit(0xE9);
            put_u32(code_, static_cast<uint32_t>(static_cast<int32_t>(loop_top - (code_.size() + 4))));
            size_t end_target = code_.size();
            patch_i32(code_, jz_patch, static_cast<int32_t>(end_target - (jz_patch + 4)));
            for (size_t bj : loop_stack_.back().break_jumps) {
                patch_i32(code_, bj, static_cast<int32_t>(end_target - (bj + 4)));
            }
            loop_stack_.pop_back();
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
                    emit_expr(*call->args[0]);
                    emit({0x50});
                    emit_expr(*call->args[1]);
                    emit({0x59});
                    emit({0x48, 0x89, 0x01});
                    return;
                }
                if (call->callee == "write_off" && call->args.size() == 3) {
                    emit_expr(*call->args[0]);
                    emit({0x50});             // push ptr
                    emit_expr(*call->args[1]);
                    emit({0x50});             // push byte_offset
                    emit_expr(*call->args[2]);
                    emit({0x5A});             // pop rdx (offset)
                    emit({0x59});             // pop rcx (ptr)
                    emit({0x48, 0x89, 0x04, 0x11}); // mov [rcx + rdx], rax
                    return;
                }
                if (call->callee == "assert" && call->args.size() == 1) {
                    emit_expr(*call->args[0]);
                    emit({0x48, 0x85, 0xC0}); // test rax, rax
                    emit({0x75, 0x05});       // jnz +5 (skip 5-byte call)
                    emit_call_func("__rt_assert_fail");
                    return;
                }
                if (call->callee == "assert_eq" && call->args.size() == 2) {
                    emit_expr(*call->args[0]);
                    emit({0x50});             // push rax
                    emit_expr(*call->args[1]);
                    emit({0x59});             // pop rcx
                    emit({0x48, 0x39, 0xC1}); // cmp rcx, rax
                    emit({0x74, 0x05});       // je +5 (skip 5-byte call)
                    emit_call_func("__rt_assert_fail");
                    return;
                }
            }
            emit_expr(*es->expr);
            return;
        }
    }

    void emit_print_value(const Expr& arg) {
        if (arg.inferred_type.kind == TypeKind::String) {
            emit_expr(arg);
            emit({0x48, 0x89, 0xC1});
            emit_call_func("__rt_print_cstr");
        } else if (arg.inferred_type.kind == TypeKind::Bool) {
            emit_expr(arg);
            emit({0x48, 0x89, 0xC1});
            emit_call_func("__rt_print_bool");
        } else if (arg.inferred_type.is_float()) {
            emit_expr(arg);
            emit({0x48, 0x89, 0xC1});
            emit_call_func("__rt_print_f64");
        } else {
            emit_expr(arg);
            emit({0x48, 0x89, 0xC1});
            emit_call_func("__rt_print_i64");
        }
    }

    void emit_print(const Expr& arg) {
        if (auto* interp = dynamic_cast<const InterpStringExpr*>(&arg)) {
            for (const auto& p : interp->parts) {
                if (!p.is_expr) {
                    uint32_t idx = add_string(p.text);
                    emit_lea_rcx_str(idx);
                    emit({0x48, 0xC7, 0xC2});
                    put_u32(code_, static_cast<uint32_t>(p.text.size()));
                    emit_call_func("__rt_print_str");
                } else {
                    emit_print_value(*p.expr);
                }
            }
            emit_call_func("__rt_print_nl");
            return;
        }
        emit_print_value(arg);
        emit_call_func("__rt_print_nl");
    }

    void emit_expr(const Expr& expr) {
        if (auto* e = dynamic_cast<const IntLitExpr*>(&expr)) {
            emit_mov_rax_imm64(static_cast<uint64_t>(e->value));
            return;
        }
        if (auto* e = dynamic_cast<const FloatLitExpr*>(&expr)) {
            uint64_t bits = 0;
            std::memcpy(&bits, &e->value, 8);
            emit_mov_rax_imm64(bits);
            return;
        }
        if (auto* e = dynamic_cast<const BoolLitExpr*>(&expr)) {
            emit_mov_rax_imm64(e->value ? 1 : 0);
            return;
        }
        if (auto* e = dynamic_cast<const StringLitExpr*>(&expr)) {
            uint32_t idx = add_string(e->value);
            emit_lea_rax_str(idx);
            return;
        }
        if (auto* e = dynamic_cast<const IdentExpr*>(&expr)) {
            emit_load_var(e->name);
            return;
        }
        if (auto* e = dynamic_cast<const RefExpr*>(&expr)) {
            emit_lea_rax_rbp_off(local_offsets_[e->target_name]);
            return;
        }
        if (auto* e = dynamic_cast<const FieldAccessExpr*>(&expr)) {
            emit_expr(*e->object);
            const std::string& rec_name = e->object->inferred_type.record_name;
            auto it = records_.find(rec_name);
            int32_t field_off = 0;
            if (it != records_.end()) {
                for (size_t i = 0; i < it->second->fields.size(); ++i) {
                    if (it->second->fields[i].name == e->field) {
                        field_off = static_cast<int32_t>(i * 8);
                        break;
                    }
                }
            }
            emit({0x48, 0x8B, 0x80});
            put_u32(code_, static_cast<uint32_t>(field_off));
            return;
        }
        if (auto* e = dynamic_cast<const UnaryExpr*>(&expr)) {
            emit_expr(*e->operand);
            if (e->op == TokenKind::Minus) {
                if (e->inferred_type.is_float()) {
                    emit({0x48, 0xB9}); put_u64(code_, 0x8000000000000000ULL);
                    emit({0x48, 0x31, 0xC8});
                } else {
                    emit({0x48, 0xF7, 0xD8});
                }
            } else if (e->op == TokenKind::Bang) {
                emit({0x48, 0x85, 0xC0});
                emit({0x0F, 0x94, 0xC0});
                emit({0x48, 0x0F, 0xB6, 0xC0});
            }
            return;
        }
        if (auto* e = dynamic_cast<const BinaryExpr*>(&expr)) {
            if (e->op == TokenKind::AmpAmp) {
                emit_expr(*e->lhs);
                emit({0x48, 0x85, 0xC0});
                emit({0x0F, 0x84});
                size_t jz = code_.size();
                put_u32(code_, 0);
                emit_expr(*e->rhs);
                emit({0x48, 0x85, 0xC0});
                emit({0x0F, 0x95, 0xC0});
                emit({0x48, 0x0F, 0xB6, 0xC0});
                patch_i32(code_, jz, static_cast<int32_t>(code_.size() - (jz + 4)));
                return;
            }
            if (e->op == TokenKind::PipePipe) {
                emit_expr(*e->lhs);
                emit({0x48, 0x85, 0xC0});
                emit({0x0F, 0x85});
                size_t jnz = code_.size();
                put_u32(code_, 0);
                emit_expr(*e->rhs);
                emit({0x48, 0x85, 0xC0});
                emit({0x0F, 0x95, 0xC0});
                emit({0x48, 0x0F, 0xB6, 0xC0});
                emit(0xE9);
                size_t end_j = code_.size();
                put_u32(code_, 0);
                patch_i32(code_, jnz, static_cast<int32_t>(code_.size() - (jnz + 4)));
                emit_mov_rax_imm64(1);
                patch_i32(code_, end_j, static_cast<int32_t>(code_.size() - (end_j + 4)));
                return;
            }

            emit_expr(*e->lhs);
            emit({0x50});
            emit_expr(*e->rhs);
            emit({0x48, 0x89, 0xC1});
            emit({0x58});

            bool is_float_op = e->lhs->inferred_type.is_float() || e->rhs->inferred_type.is_float();
            if (is_float_op) {
                if (e->lhs->inferred_type.is_float()) emit({0x66, 0x48, 0x0F, 0x6E, 0xC0});
                else emit({0xF2, 0x48, 0x0F, 0x2A, 0xC0});

                if (e->rhs->inferred_type.is_float()) emit({0x66, 0x48, 0x0F, 0x6E, 0xC9});
                else emit({0xF2, 0x48, 0x0F, 0x2A, 0xC9});

                switch (e->op) {
                    case TokenKind::Plus:  emit({0xF2, 0x0F, 0x58, 0xC1}); emit({0x66, 0x48, 0x0F, 0x7E, 0xC0}); break;
                    case TokenKind::Minus: emit({0xF2, 0x0F, 0x5C, 0xC1}); emit({0x66, 0x48, 0x0F, 0x7E, 0xC0}); break;
                    case TokenKind::Star:  emit({0xF2, 0x0F, 0x59, 0xC1}); emit({0x66, 0x48, 0x0F, 0x7E, 0xC0}); break;
                    case TokenKind::Slash: emit({0xF2, 0x0F, 0x5E, 0xC1}); emit({0x66, 0x48, 0x0F, 0x7E, 0xC0}); break;
                    case TokenKind::EqEq: case TokenKind::BangEq:
                    case TokenKind::Lt: case TokenKind::Gt:
                    case TokenKind::LtEq: case TokenKind::GtEq:
                        emit({0x66, 0x0F, 0x2E, 0xC1});
                        if (e->op == TokenKind::EqEq)   emit({0x0F, 0x94, 0xC0});
                        if (e->op == TokenKind::BangEq) emit({0x0F, 0x95, 0xC0});
                        if (e->op == TokenKind::Lt)     emit({0x0F, 0x92, 0xC0});
                        if (e->op == TokenKind::Gt)     emit({0x0F, 0x97, 0xC0});
                        if (e->op == TokenKind::LtEq)   emit({0x0F, 0x96, 0xC0});
                        if (e->op == TokenKind::GtEq)   emit({0x0F, 0x93, 0xC0});
                        emit({0x48, 0x0F, 0xB6, 0xC0});
                        break;
                    default: break;
                }
                return;
            }

            switch (e->op) {
                case TokenKind::Plus:  emit({0x48, 0x01, 0xC8}); break;
                case TokenKind::Minus: emit({0x48, 0x29, 0xC8}); break;
                case TokenKind::Star:  emit({0x48, 0x0F, 0xAF, 0xC1}); break;
                case TokenKind::Slash:
                case TokenKind::Percent:
                    // Trap on division by zero (ud2)
                    emit({0x48, 0x85, 0xC9}); // test rcx, rcx
                    emit({0x75, 0x02});       // jnz +2
                    emit({0x0F, 0x0B});       // ud2
                    emit({0x48, 0x99});       // cqo
                    emit({0x48, 0xF7, 0xF9}); // idiv rcx
                    if (e->op == TokenKind::Percent) {
                        emit({0x48, 0x89, 0xD0}); // mov rax, rdx
                    }
                    break;
                case TokenKind::EqEq: case TokenKind::BangEq:
                case TokenKind::Lt: case TokenKind::Gt:
                case TokenKind::LtEq: case TokenKind::GtEq:
                    emit({0x48, 0x39, 0xC8});
                    if (e->op == TokenKind::EqEq)   emit({0x0F, 0x94, 0xC0});
                    if (e->op == TokenKind::BangEq) emit({0x0F, 0x95, 0xC0});
                    if (e->op == TokenKind::Lt)     emit({0x0F, 0x9C, 0xC0});
                    if (e->op == TokenKind::Gt)     emit({0x0F, 0x9F, 0xC0});
                    if (e->op == TokenKind::LtEq)   emit({0x0F, 0x9E, 0xC0});
                    if (e->op == TokenKind::GtEq)   emit({0x0F, 0x9D, 0xC0});
                    emit({0x48, 0x0F, 0xB6, 0xC0});
                    break;
                default: break;
            }
            if (e->inferred_type.kind == TypeKind::UInt32 &&
                (e->op == TokenKind::Plus || e->op == TokenKind::Minus || e->op == TokenKind::Star)) {
                emit({0x89, 0xC0});
            }
            return;
        }
        if (auto* e = dynamic_cast<const ArrayLitExpr*>(&expr)) {
            int32_t n = static_cast<int32_t>(e->elements.size());
            int32_t base_neg = alloc_stack_bytes((n + 1) * 8);
            emit_mov_rax_imm64(static_cast<uint64_t>(n));
            emit_mov_rbp_off_from_rax(base_neg); // [base + 0] = length
            for (int32_t i = 0; i < n; ++i) {
                emit_expr(*e->elements[i]);
                emit_mov_rbp_off_from_rax(base_neg - (i + 1) * 8);
            }
            emit_lea_rax_rbp_off(base_neg);
            return;
        }
        if (auto* e = dynamic_cast<const IndexExpr*>(&expr)) {
            emit_expr(*e->object);
            emit({0x50}); // push base ptr
            emit_expr(*e->index);
            emit({0x48, 0x89, 0xC1}); // rcx = index
            emit({0x58});             // rax = base ptr
            // mov rax, [rax + rcx*8 + 8] -> 48 8B 44 C8 08
            emit({0x48, 0x8B, 0x44, 0xC8, 0x08});
            return;
        }
        if (auto* e = dynamic_cast<const MethodCallExpr*>(&expr)) {
            std::vector<const Expr*> all_args;
            all_args.push_back(e->object.get());
            for (const auto& a : e->args) all_args.push_back(a.get());
            std::string target = e->resolved_class + "__" + e->method;
            size_t n = all_args.size();
            if (n <= 4) {
                for (size_t i = 0; i < n; ++i) {
                    emit_expr(*all_args[i]);
                    emit({0x50});
                }
                for (int i = static_cast<int>(n) - 1; i >= 0; --i) {
                    if (i == 0) emit({0x59});
                    else if (i == 1) emit({0x5A});
                    else if (i == 2) emit({0x41, 0x58});
                    else if (i == 3) emit({0x41, 0x59});
                }
                emit_call_func(target);
            } else {
                uint32_t stack_bytes = align_up(static_cast<uint32_t>(32 + (n - 4) * 8), 16);
                std::vector<int32_t> arg_slots;
                for (size_t i = 0; i < n; ++i) {
                    int32_t sl = alloc_stack_bytes(8);
                    arg_slots.push_back(sl);
                    emit_expr(*all_args[i]);
                    emit_mov_rbp_off_from_rax(sl);
                }
                emit({0x48, 0x81, 0xEC});
                put_u32(code_, stack_bytes);
                for (size_t i = 4; i < n; ++i) {
                    emit_mov_rax_from_rbp_off(arg_slots[i]);
                    int32_t dst_off = 32 + static_cast<int32_t>(i - 4) * 8;
                    emit({0x48, 0x89, 0x84, 0x24});
                    put_u32(code_, static_cast<uint32_t>(dst_off));
                }
                emit_mov_rax_from_rbp_off(arg_slots[0]); emit({0x48, 0x89, 0xC1});
                emit_mov_rax_from_rbp_off(arg_slots[1]); emit({0x48, 0x89, 0xC2});
                emit_mov_rax_from_rbp_off(arg_slots[2]); emit({0x49, 0x89, 0xC0});
                emit_mov_rax_from_rbp_off(arg_slots[3]); emit({0x49, 0x89, 0xC1});
                emit_call_func(target, true);
                emit({0x48, 0x81, 0xC4});
                put_u32(code_, stack_bytes);
            }
            return;
        }
        if (auto* e = dynamic_cast<const CallExpr*>(&expr)) {
            if (e->callee == "len" && e->args.size() == 1) {
                emit_expr(*e->args[0]);
                if (e->args[0]->inferred_type.kind == TypeKind::String) {
                    emit({0x48, 0x89, 0xC1}); // mov rcx, rax
                    emit_call_func("__rt_strlen");
                } else {
                    emit({0x48, 0x8B, 0x00}); // mov rax, [rax] (array length header)
                }
                return;
            }
            if (e->callee == "read" && e->args.size() == 1) {
                emit_expr(*e->args[0]);
                emit({0x48, 0x8B, 0x00});
                return;
            }
            if (e->callee == "alloc" && e->args.size() == 1) {
                emit_expr(*e->args[0]);
                emit({0x48, 0x89, 0xC1});
                emit_call_func("__rt_alloc");
                return;
            }
            if (e->callee == "free" && e->args.size() == 1) {
                emit_expr(*e->args[0]);
                emit({0x48, 0x89, 0xC1});
                emit_call_func("__rt_free");
                return;
            }
            if (e->is_record_ctor) {
                int32_t n = static_cast<int32_t>(e->args.size());
                int32_t base_neg = alloc_stack_bytes(n * 8);
                for (int32_t i = 0; i < n; ++i) {
                    emit_expr(*e->args[i]);
                    emit_mov_rbp_off_from_rax(base_neg - i * 8);
                }
                emit_lea_rax_rbp_off(base_neg);
                return;
            }
            size_t n = e->args.size();
            if (n <= 4) {
                for (size_t i = 0; i < n; ++i) {
                    emit_expr(*e->args[i]);
                    emit({0x50});
                }
                for (int i = static_cast<int>(n) - 1; i >= 0; --i) {
                    if (i == 0) emit({0x59});
                    else if (i == 1) emit({0x5A});
                    else if (i == 2) emit({0x41, 0x58});
                    else if (i == 3) emit({0x41, 0x59});
                }
                emit_call_func(e->callee);
            } else {
                // Evaluate all args into temp stack slots, then arrange shadow + stack args
                uint32_t stack_bytes = align_up(static_cast<uint32_t>(32 + (n - 4) * 8), 16);
                std::vector<int32_t> arg_slots;
                for (size_t i = 0; i < n; ++i) {
                    int32_t sl = alloc_stack_bytes(8);
                    arg_slots.push_back(sl);
                    emit_expr(*e->args[i]);
                    emit_mov_rbp_off_from_rax(sl);
                }
                // sub rsp, stack_bytes
                emit({0x48, 0x81, 0xEC});
                put_u32(code_, stack_bytes);
                for (size_t i = 4; i < n; ++i) {
                    emit_mov_rax_from_rbp_off(arg_slots[i]);
                    int32_t dst_off = 32 + static_cast<int32_t>(i - 4) * 8;
                    emit({0x48, 0x89, 0x84, 0x24}); // mov [rsp + dst_off], rax
                    put_u32(code_, static_cast<uint32_t>(dst_off));
                }
                emit_mov_rax_from_rbp_off(arg_slots[0]); emit({0x48, 0x89, 0xC1}); // rcx
                emit_mov_rax_from_rbp_off(arg_slots[1]); emit({0x48, 0x89, 0xC2}); // rdx
                emit_mov_rax_from_rbp_off(arg_slots[2]); emit({0x49, 0x89, 0xC0}); // r8
                emit_mov_rax_from_rbp_off(arg_slots[3]); emit({0x49, 0x89, 0xC1}); // r9
                emit_call_func(e->callee, true);
                // add rsp, stack_bytes
                emit({0x48, 0x81, 0xC4});
                put_u32(code_, stack_bytes);
            }
            return;
        }
    }
};

} // namespace

NativeEmitResult emit_native_bin(const Program& program) {
    X64CodeGen cg;
    if (!cg.compile(program, NativeTarget::RawBin)) {
        return {{}, cg.error()};
    }
    return {cg.code(), ""};
}

NativeEmitResult emit_native_elf64(const Program& program) {
    X64CodeGen cg;
    if (!cg.compile(program, NativeTarget::LinuxELF64)) {
        return {{}, cg.error()};
    }

    std::vector<uint8_t> text = cg.code();
    const uint64_t base_vaddr = 0x400000ULL;
    const uint64_t text_file_off = 0x1000ULL;
    const uint64_t text_vaddr = base_vaddr + text_file_off;
    const uint64_t text_size = text.size();

    const uint64_t rodata_file_off = text_file_off + align_up(static_cast<uint32_t>(text_size), 0x1000);
    const uint64_t rodata_vaddr = base_vaddr + rodata_file_off;

    std::vector<uint8_t> rodata;
    std::vector<uint64_t> str_vaddrs;
    for (const auto& s : cg.strings()) {
        str_vaddrs.push_back(rodata_vaddr + rodata.size());
        for (char c : s) rodata.push_back(static_cast<uint8_t>(c));
        rodata.push_back(0);
    }

    for (const auto& fx : cg.fixups()) {
        if (fx.kind == FixupKind::RdataStr) {
            int64_t target = static_cast<int64_t>(str_vaddrs[fx.index]);
            int64_t next_ip = static_cast<int64_t>(text_vaddr + fx.next_ip);
            patch_i32(text, fx.patch_off, static_cast<int32_t>(target - next_ip));
        }
    }

    std::vector<uint8_t> elf;
    // ELF64 Header (64 bytes)
    elf.push_back(0x7F); elf.push_back('E'); elf.push_back('L'); elf.push_back('F');
    elf.push_back(2); // ELFCLASS64
    elf.push_back(1); // ELFDATA2LSB
    elf.push_back(1); // EV_CURRENT
    elf.push_back(0); // ELFOSABI_NONE
    for (int i = 0; i < 8; ++i) elf.push_back(0);
    put_u16(elf, 2);             // ET_EXEC
    put_u16(elf, 62);            // EM_X86_64
    put_u32(elf, 1);             // EV_CURRENT
    put_u64(elf, text_vaddr);    // e_entry
    put_u64(elf, 64);            // e_phoff
    put_u64(elf, 0);             // e_shoff
    put_u32(elf, 0);             // e_flags
    put_u16(elf, 64);            // e_ehsize
    put_u16(elf, 56);            // e_phentsize
    put_u16(elf, 2);             // e_phnum (.text + .rodata)
    put_u16(elf, 0);             // e_shentsize
    put_u16(elf, 0);             // e_shnum
    put_u16(elf, 0);             // e_shstrndx

    auto write_phdr = [&](uint32_t flags, uint64_t off, uint64_t vaddr, uint64_t size) {
        put_u32(elf, 1);     // PT_LOAD
        put_u32(elf, flags); // PF_R=4, PF_W=2, PF_X=1
        put_u64(elf, off);
        put_u64(elf, vaddr);
        put_u64(elf, vaddr);
        put_u64(elf, size);
        put_u64(elf, size);
        put_u64(elf, 0x1000);
    };

    write_phdr(5, text_file_off, text_vaddr, text_size);         // R+X
    write_phdr(4, rodata_file_off, rodata_vaddr, rodata.size()); // R

    elf.resize(static_cast<size_t>(text_file_off), 0);
    elf.insert(elf.end(), text.begin(), text.end());
    elf.resize(static_cast<size_t>(rodata_file_off), 0);
    elf.insert(elf.end(), rodata.begin(), rodata.end());

    return {std::move(elf), ""};
}

NativeEmitResult emit_native_pe64(const Program& program, bool gui_subsystem) {
    X64CodeGen cg;
    if (!cg.compile(program, NativeTarget::WindowsPE64)) {
        return {{}, cg.error()};
    }

    std::vector<uint8_t> text = cg.code();
    const uint32_t text_rva = 0x1000;
    const uint32_t text_raw_size = align_up(static_cast<uint32_t>(text.size()), 0x200);
    const uint32_t text_vsize = static_cast<uint32_t>(text.size());
    const uint32_t rdata_rva = text_rva + align_up(text_vsize, 0x1000);

    // Dynamic multi-DLL Import Directory Table + ILTs + IATs in .rdata
    const auto& imp_groups = cg.imports();
    const uint32_t idt_size = static_cast<uint32_t>((imp_groups.size() + 1) * 20);
    uint32_t total_thunk_slots = 0;
    for (const auto& g : imp_groups) total_thunk_slots += static_cast<uint32_t>(g.funcs.size() + 1);
    const uint32_t ilt_base = align_up(idt_size, 8);
    const uint32_t iat_base = ilt_base + total_thunk_slots * 8;
    const uint32_t iat_total_bytes = total_thunk_slots * 8;
    std::vector<uint8_t> rdata(iat_base + iat_total_bytes, 0);

    auto append_str_rdata = [&](const std::string& s, bool null_term) -> uint32_t {
        uint32_t off = static_cast<uint32_t>(rdata.size());
        for (char c : s) rdata.push_back(static_cast<uint8_t>(c));
        if (null_term) rdata.push_back(0);
        return off;
    };
    auto append_hint_name = [&](const std::string& name) -> uint32_t {
        if (rdata.size() & 1) rdata.push_back(0);
        uint32_t off = static_cast<uint32_t>(rdata.size());
        put_u16(rdata, 0);
        for (char c : name) rdata.push_back(static_cast<uint8_t>(c));
        rdata.push_back(0);
        return off;
    };

    auto patch_u32 = [](std::vector<uint8_t>& b, size_t off, uint32_t v) {
        b[off+0] = v & 0xFF; b[off+1] = (v >> 8) & 0xFF;
        b[off+2] = (v >> 16) & 0xFF; b[off+3] = (v >> 24) & 0xFF;
    };
    auto patch_u64 = [&](std::vector<uint8_t>& b, size_t off, uint64_t v) {
        patch_u32(b, off, static_cast<uint32_t>(v & 0xFFFFFFFFULL));
        patch_u32(b, off + 4, static_cast<uint32_t>(v >> 32));
    };

    std::vector<uint32_t> iat_slot_rvas(cg.total_imports(), 0);
    uint32_t cur_slot = 0;
    for (size_t gi = 0; gi < imp_groups.size(); ++gi) {
        const auto& g = imp_groups[gi];
        uint32_t dll_name_off = append_str_rdata(g.dll, true);
        uint32_t g_ilt_off = ilt_base + cur_slot * 8;
        uint32_t g_iat_off = iat_base + cur_slot * 8;

        patch_u32(rdata, gi * 20 + 0x00, rdata_rva + g_ilt_off);
        patch_u32(rdata, gi * 20 + 0x0C, rdata_rva + dll_name_off);
        patch_u32(rdata, gi * 20 + 0x10, rdata_rva + g_iat_off);

        for (const auto& fn : g.funcs) {
            uint32_t hn_off = append_hint_name(fn.name);
            patch_u64(rdata, ilt_base + cur_slot * 8, rdata_rva + hn_off);
            patch_u64(rdata, iat_base + cur_slot * 8, rdata_rva + hn_off);
            iat_slot_rvas[fn.slot] = rdata_rva + iat_base + cur_slot * 8;
            cur_slot++;
        }
        cur_slot++; // null terminator slot
    }

    std::vector<uint32_t> str_rvas;
    for (const auto& s : cg.strings()) {
        uint32_t off = append_str_rdata(s, true);
        str_rvas.push_back(rdata_rva + off);
    }

    for (const auto& fx : cg.fixups()) {
        if (fx.kind == FixupKind::IatCall) {
            uint32_t target_rva = iat_slot_rvas[fx.index];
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

    std::vector<uint8_t> pe;
    pe.reserve(rdata_raw_ptr + rdata_raw_size);

    pe.resize(0x40, 0);
    pe[0] = 'M'; pe[1] = 'Z';
    patch_u32(pe, 0x3C, 0x40);

    pe.push_back('P'); pe.push_back('E'); pe.push_back(0); pe.push_back(0);

    put_u16(pe, 0x8664);
    put_u16(pe, 2);
    put_u32(pe, 0);
    put_u32(pe, 0);
    put_u32(pe, 0);
    put_u16(pe, 0xF0);
    put_u16(pe, 0x0022);

    put_u16(pe, 0x020B);
    pe.push_back(1); pe.push_back(0);
    put_u32(pe, text_raw_size);
    put_u32(pe, rdata_raw_size);
    put_u32(pe, 0);
    put_u32(pe, text_rva);
    put_u32(pe, text_rva);
    put_u64(pe, 0x0000000140000000ULL);
    put_u32(pe, 0x1000);
    put_u32(pe, 0x200);
    put_u16(pe, 6); put_u16(pe, 0);
    put_u16(pe, 0); put_u16(pe, 0);
    put_u16(pe, 6); put_u16(pe, 0);
    put_u32(pe, 0);
    put_u32(pe, size_of_image);
    put_u32(pe, headers_size);
    put_u32(pe, 0);
    put_u16(pe, gui_subsystem ? 2 : 3);
    put_u16(pe, 0x8160);
    put_u64(pe, 0x100000);
    put_u64(pe, 0x1000);
    put_u64(pe, 0x100000);
    put_u64(pe, 0x1000);
    put_u32(pe, 0);
    put_u32(pe, 16);

    for (int i = 0; i < 16; ++i) {
        if (i == 1) {
            put_u32(pe, rdata_rva);
            put_u32(pe, idt_size);
        } else if (i == 12) {
            put_u32(pe, rdata_rva + iat_base);
            put_u32(pe, iat_total_bytes);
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

    pe.resize(headers_size, 0);
    pe.insert(pe.end(), text.begin(), text.end());
    pe.resize(text_raw_ptr + text_raw_size, 0);
    pe.insert(pe.end(), rdata.begin(), rdata.end());
    pe.resize(rdata_raw_ptr + rdata_raw_size, 0);

    return {std::move(pe), ""};
}

} // namespace nesove
