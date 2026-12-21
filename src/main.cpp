#include "lexer.hpp"
#include "parser.hpp"
#include "sema.hpp"
#include "emit_c.hpp"
#include "emit_cpp.hpp"
#include "emit_js.hpp"
#include "emit_native.hpp"

#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

namespace {

void print_usage() {
    std::cerr << "Nesove Compiler (nsc) v0.1\n"
              << "Usage: nsc <input.ns> --emit=<c|cpp|js|native|bin> [-o <output>] [-O0|-O1|-O2|-O3] [--target=<triple>]\n";
}

std::string default_output_name(const std::string& input, const std::string& emit_kind) {
    size_t dot = input.rfind('.');
    std::string stem = (dot != std::string::npos) ? input.substr(0, dot) : input;
    if (emit_kind == "c")      return stem + ".c";
    if (emit_kind == "cpp")    return stem + ".cpp";
    if (emit_kind == "js")     return stem + ".js";
    if (emit_kind == "native") return stem + ".exe";
    if (emit_kind == "bin")    return stem + ".bin";
    return stem + ".out";
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        print_usage();
        return 1;
    }

    std::string input_path;
    std::string emit_kind = "native";
    std::string output_path;
    std::string target = "x86_64-windows";

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "-h" || arg == "--help") {
            print_usage();
            return 0;
        } else if (arg.rfind("--emit=", 0) == 0) {
            emit_kind = arg.substr(7);
        } else if (arg.rfind("--target=", 0) == 0) {
            target = arg.substr(9);
            if (target == "x86_64-none") emit_kind = "bin";
        } else if (arg == "-o" && i + 1 < argc) {
            output_path = argv[++i];
        } else if (arg == "-O0" || arg == "-O1" || arg == "-O2" || arg == "-O3") {
            // Accepted optimization level flag
        } else if (!arg.empty() && arg[0] != '-') {
            input_path = arg;
        } else {
            std::cerr << "Unknown option: " << arg << "\n";
            return 1;
        }
    }

    if (input_path.empty()) {
        std::cerr << "Error: no input file specified.\n";
        return 1;
    }
    if (output_path.empty()) {
        output_path = default_output_name(input_path, emit_kind);
    }

    std::ifstream in(input_path);
    if (!in) {
        std::cerr << "Error: cannot open input file '" << input_path << "'\n";
        return 1;
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    std::string source = ss.str();

    // 1. Lex
    auto lex_res = nesove::lex(source);
    if (!lex_res.errors.empty()) {
        for (const auto& e : lex_res.errors) std::cerr << "Lex error: " << e << "\n";
        return 1;
    }

    // 2. Parse
    auto parse_res = nesove::parse(lex_res.tokens);
    if (!parse_res.errors.empty()) {
        for (const auto& e : parse_res.errors) std::cerr << "Parse error: " << e << "\n";
        return 1;
    }

    // 3. Semantic Analysis
    auto sema_res = nesove::analyze(parse_res.program);
    if (!sema_res.errors.empty()) {
        for (const auto& e : sema_res.errors) std::cerr << "Type error: " << e << "\n";
        return 1;
    }

    // 4. Emit
    if (emit_kind == "c") {
        std::string code = nesove::emit_c(parse_res.program);
        std::ofstream out(output_path);
        out << code;
    } else if (emit_kind == "cpp") {
        std::string code = nesove::emit_cpp(parse_res.program);
        std::ofstream out(output_path);
        out << code;
    } else if (emit_kind == "js") {
        auto res = nesove::emit_js(parse_res.program);
        if (!res.error.empty()) {
            std::cerr << "Emit error: " << res.error << "\n";
            return 1;
        }
        std::ofstream out(output_path);
        out << res.code;
    } else if (emit_kind == "native") {
        auto res = nesove::emit_native_pe64(parse_res.program);
        if (!res.error.empty()) {
            std::cerr << "Emit error: " << res.error << "\n";
            return 1;
        }
        std::ofstream out(output_path, std::ios::binary);
        out.write(reinterpret_cast<const char*>(res.bytes.data()), static_cast<std::streamsize>(res.bytes.size()));
    } else if (emit_kind == "bin") {
        auto res = nesove::emit_native_bin(parse_res.program);
        if (!res.error.empty()) {
            std::cerr << "Emit error: " << res.error << "\n";
            return 1;
        }
        std::ofstream out(output_path, std::ios::binary);
        out.write(reinterpret_cast<const char*>(res.bytes.data()), static_cast<std::streamsize>(res.bytes.size()));
    } else {
        std::cerr << "Error: unknown emit target '" << emit_kind << "'\n";
        return 1;
    }

    return 0;
}
