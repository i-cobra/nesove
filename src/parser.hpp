#pragma once

#include "ast.hpp"
#include "token.hpp"
#include <string>
#include <vector>

namespace nesove {

struct ParseResult {
    Program program;
    std::vector<std::string> errors;
};

ParseResult parse(const std::vector<Token>& tokens);

} // namespace nesove
