#pragma once

#include "frontend/ast.hpp"
#include <string>

namespace nesove {

std::string emit_c(const Program& program);

} // namespace nesove
