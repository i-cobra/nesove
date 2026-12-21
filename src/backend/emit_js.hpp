#pragma once

#include "frontend/ast.hpp"
#include <string>

namespace nesove {

struct JsEmitResult {
    std::string code;
    std::string error;
};

// es_version: 2015..2025 (default 2025)
JsEmitResult emit_js(const Program& program, int es_version = 2025);

} // namespace nesove
