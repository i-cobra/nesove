#pragma once

#include "frontend/ast.hpp"
#include <string>

namespace nesove {

std::string emit_cpp(const Program& program);

} // namespace nesove
