#pragma once

#include "frontend/ast.hpp"
#include <cstdint>
#include <string>
#include <vector>

namespace nesove {

struct NativeEmitResult {
    std::vector<uint8_t> bytes;
    std::string error;
};

NativeEmitResult emit_native_pe64(const Program& program, bool gui_subsystem = false);
NativeEmitResult emit_native_elf64(const Program& program);
NativeEmitResult emit_native_bin(const Program& program);

} // namespace nesove
