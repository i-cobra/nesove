#pragma once

#include "frontend/ast.hpp"

namespace nesove {

struct OptStats {
    int constants_folded = 0;
    int dead_stmts_removed = 0;
    int branches_simplified = 0;
};

OptStats optimize(Program& program, int opt_level);

} // namespace nesove
