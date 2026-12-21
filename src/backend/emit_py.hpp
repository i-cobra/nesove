#pragma once

#include "frontend/ast.hpp"
#include <string>

namespace nesove {

struct PyEmitResult {
    std::string code;
    std::string error;
};

PyEmitResult emit_py(const Program& program);

} // namespace nesove
