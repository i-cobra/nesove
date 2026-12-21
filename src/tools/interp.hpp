#pragma once

#include "../frontend/ast.hpp"
#include <string>

namespace nesove {

struct RunResult {
    int exit_code = 0;
    std::string error;
};

struct TestReport {
    int passed = 0;
    int failed = 0;
};

RunResult run_program(const Program& prog);
TestReport run_tests(const Program& prog, const std::string& file_label);
int run_repl();

} // namespace nesove
