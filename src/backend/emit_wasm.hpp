#pragma once

#include "frontend/ast.hpp"
#include <cstdint>
#include <string>
#include <vector>

namespace nesove {

struct WasmEmitResult {
    std::vector<uint8_t> bytes;
    std::string error;
};

WasmEmitResult emit_wasm(const Program& program);

} // namespace nesove
