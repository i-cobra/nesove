#pragma once

#include "token.hpp"
#include <string>
#include <vector>

namespace nesove {

struct LexResult {
    std::vector<Token> tokens;
    std::vector<std::string> errors;
};

LexResult lex(const std::string& source);

} // namespace nesove
