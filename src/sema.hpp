#pragma once

#include "ast.hpp"
#include <string>
#include <vector>

namespace nesove {

struct SemaResult {
    std::vector<std::string> errors;
    bool uses_native_memory = false;
};

SemaResult analyze(Program& program);

} // namespace nesove
