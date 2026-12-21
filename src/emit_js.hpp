#pragma once

#include "ast.hpp"
#include <string>

namespace nesove {

struct JsEmitResult {
    std::string code;
    std::string error;
};

JsEmitResult emit_js(const Program& program);

} // namespace nesove
