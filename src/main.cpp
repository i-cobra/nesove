#include "frontend/lexer.hpp"
#include "frontend/parser.hpp"
#include "frontend/sema.hpp"
#include "middle/opt.hpp"
#include "middle/nir.hpp"
#include "backend/emit_c.hpp"
#include "backend/emit_cpp.hpp"
#include "backend/emit_js.hpp"
#include "backend/emit_py.hpp"
#include "backend/emit_wasm.hpp"
#include "backend/emit_native.hpp"
#include "tools/fmt.hpp"
#include "tools/interp.hpp"
#include "tools/lsp.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <unordered_set>
#include <vector>

namespace {

void print_usage() {
    std::cerr << "Nesove Compiler (nsc) v0.2\n"
              << "Usage: nsc <input.ns> --emit=<c|cpp|js|es2015..es2025|py|wasm|nir|native|bin> [--js-target=es2015..es2025] [-o <output>] [-O0|-O1|-O2|-O3] [--target=<triple>]\n"
              << "       nsc run <input.ns>\n"
              << "       nsc check <input.ns>\n"
              << "       nsc test [file.ns|dir]\n"
              << "       nsc repl\n"
              << "       nsc lsp\n"
              << "       nsc fmt <input.ns> [-w]\n";
}

int parse_es_version(const std::string& s) {
    if (s == "es6" || s == "ES6") return 2015;
    if (s.size() == 6 && (s.rfind("es", 0) == 0 || s.rfind("ES", 0) == 0)) {
        int yr = std::atoi(s.substr(2).c_str());
        if (yr >= 2015 && yr <= 2025) return yr;
    }
    return 0;
}

std::string default_output_name(const std::string& input, const std::string& emit_kind) {
    size_t dot = input.rfind('.');
    std::string stem = (dot != std::string::npos) ? input.substr(0, dot) : input;
    if (emit_kind == "c")      return stem + ".c";
    if (emit_kind == "cpp")    return stem + ".cpp";
    if (emit_kind == "js" || emit_kind == "javascript") return stem + ".js";
    if (emit_kind == "py" || emit_kind == "python") return stem + ".py";
    if (emit_kind == "wasm")   return stem + ".wasm";
    if (emit_kind == "nir")    return stem + ".nir";
    if (emit_kind == "native") return stem + ".exe";
    if (emit_kind == "bin")    return stem + ".bin";
    return stem + ".out";
}

std::vector<std::string> split_lines(const std::string& src) {
    std::vector<std::string> lines;
    std::istringstream ss(src);
    std::string line;
    while (std::getline(ss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        lines.push_back(line);
    }
    return lines;
}

void print_diagnostic(const std::string& file, const std::string& kind,
                      const std::string& msg, const std::vector<std::string>& lines) {
    std::cerr << file << ": " << kind << ": " << msg << "\n";
    if (msg.rfind("Line ", 0) == 0) {
        size_t colon1 = msg.find(':', 5);
        size_t colon2 = (colon1 != std::string::npos) ? msg.find(':', colon1 + 1) : std::string::npos;
        if (colon1 != std::string::npos && colon2 != std::string::npos) {
            int line_no = std::atoi(msg.substr(5, colon1 - 5).c_str());
            int col_no  = std::atoi(msg.substr(colon1 + 1, colon2 - colon1 - 1).c_str());
            if (line_no >= 1 && static_cast<size_t>(line_no) <= lines.size()) {
                std::cerr << "  " << line_no << " | " << lines[line_no - 1] << "\n";
                std::string pad(std::to_string(line_no).size() + 5 + (col_no > 1 ? col_no - 1 : 0), ' ');
                std::cerr << pad << "^\n";
            }
        }
    }
}

bool load_modules(nesove::Program& root, const std::filesystem::path& base_dir,
                  const std::filesystem::path& exe_dir,
                  std::unordered_set<std::string>& loaded) {
    namespace fs = std::filesystem;
    std::vector<nesove::DataDecl> imported_records;
    std::vector<nesove::FuncDecl> imported_funcs;

    for (const auto& u : root.uses) {
        if (u.path.empty()) continue;
        // Built-in virtual modules
        if (u.path[0] == "system") continue;

        fs::path rel;
        for (size_t i = 0; i < u.path.size(); ++i) {
            if (i + 1 == u.path.size()) rel /= (u.path[i] + ".ns");
            else rel /= u.path[i];
        }
        fs::path full = base_dir / rel;
        if (!fs::exists(full)) full = rel;
        if (!fs::exists(full) && !exe_dir.empty()) full = exe_dir / rel;
        if (!fs::exists(full)) {
            std::cerr << "Module error: cannot find module '" << rel.string() << "'\n";
            return false;
        }
        std::string canonical = fs::weakly_canonical(full).string();
        if (!loaded.insert(canonical).second) continue;

        std::ifstream in(full);
        if (!in) {
            std::cerr << "Module error: cannot open '" << full.string() << "'\n";
            return false;
        }
        std::ostringstream ss;
        ss << in.rdbuf();
        std::string mod_src = ss.str();
        auto mod_lines = split_lines(mod_src);

        auto lr = nesove::lex(mod_src);
        if (!lr.errors.empty()) {
            for (const auto& e : lr.errors) print_diagnostic(full.string(), "lex error", e, mod_lines);
            return false;
        }
        auto pr = nesove::parse(lr.tokens);
        if (!pr.errors.empty()) {
            for (const auto& e : pr.errors) print_diagnostic(full.string(), "parse error", e, mod_lines);
            return false;
        }
        if (!load_modules(pr.program, full.parent_path(), exe_dir, loaded)) return false;

        for (auto& r : pr.program.records) imported_records.push_back(std::move(r));
        for (auto& f : pr.program.functions) imported_funcs.push_back(std::move(f));
    }

    if (!imported_records.empty()) {
        root.records.insert(root.records.begin(),
                            std::make_move_iterator(imported_records.begin()),
                            std::make_move_iterator(imported_records.end()));
    }
    if (!imported_funcs.empty()) {
        root.functions.insert(root.functions.begin(),
                              std::make_move_iterator(imported_funcs.begin()),
                              std::make_move_iterator(imported_funcs.end()));
    }
    return true;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        print_usage();
        return 1;
    }

    std::filesystem::path exe_dir;
    if (argc > 0 && argv[0]) {
        std::error_code ec;
        exe_dir = std::filesystem::weakly_canonical(argv[0], ec).parent_path();
    }

    if (argc >= 2 && (std::string(argv[1]) == "--version" || std::string(argv[1]) == "-v")) {
        std::cout << "nsc 0.2.0 (Nesove Compiler)\n";
        return 0;
    }

    if (argc >= 2 && std::string(argv[1]) == "repl") {
        return nesove::run_repl();
    }

    if (argc >= 2 && std::string(argv[1]) == "lsp") {
        return nesove::run_lsp();
    }

    if (argc >= 3 && std::string(argv[1]) == "check") {
        std::string chk_file = argv[2];
        std::ifstream in(chk_file);
        if (!in) { std::cerr << "Error: cannot open '" << chk_file << "'\n"; return 1; }
        std::ostringstream ss; ss << in.rdbuf();
        std::string src = ss.str();
        auto lines = split_lines(src);
        auto lr = nesove::lex(src);
        if (!lr.errors.empty()) { for (const auto& e : lr.errors) print_diagnostic(chk_file, "lex error", e, lines); return 1; }
        auto pr = nesove::parse(lr.tokens);
        if (!pr.errors.empty()) { for (const auto& e : pr.errors) print_diagnostic(chk_file, "parse error", e, lines); return 1; }
        std::unordered_set<std::string> loaded;
        loaded.insert(std::filesystem::weakly_canonical(chk_file).string());
        if (!load_modules(pr.program, std::filesystem::path(chk_file).parent_path(), exe_dir, loaded)) return 1;
        auto sr = nesove::analyze(pr.program);
        if (!sr.errors.empty()) { for (const auto& e : sr.errors) print_diagnostic(chk_file, "type error", e, lines); return 1; }
        std::cout << chk_file << ": OK\n";
        return 0;
    }

    if (argc >= 2 && std::string(argv[1]) == "test") {
        namespace fs = std::filesystem;
        std::vector<fs::path> test_files;
        fs::path target_path = (argc >= 3) ? fs::path(argv[2]) : fs::path("tests");
        if (fs::is_regular_file(target_path)) {
            test_files.push_back(target_path);
        } else if (fs::is_directory(target_path)) {
            for (const auto& entry : fs::recursive_directory_iterator(target_path)) {
                if (entry.is_regular_file()) {
                    auto fname = entry.path().filename().string();
                    if (fname.rfind("test_", 0) == 0 && entry.path().extension() == ".ns") {
                        test_files.push_back(entry.path());
                    }
                }
            }
        } else {
            std::cerr << "Error: test path not found '" << target_path.string() << "'\n";
            return 1;
        }
        if (test_files.empty()) {
            std::cerr << "No test_*.ns files found in '" << target_path.string() << "'\n";
            return 1;
        }
        int total_passed = 0, total_failed = 0;
        for (const auto& tf : test_files) {
            std::ifstream in(tf);
            if (!in) { std::cerr << "Error: cannot open '" << tf.string() << "'\n"; ++total_failed; continue; }
            std::ostringstream ss; ss << in.rdbuf();
            std::string src = ss.str();
            auto lines = split_lines(src);
            auto lr = nesove::lex(src);
            if (!lr.errors.empty()) { for (const auto& e : lr.errors) print_diagnostic(tf.string(), "lex error", e, lines); ++total_failed; continue; }
            auto pr = nesove::parse(lr.tokens);
            if (!pr.errors.empty()) { for (const auto& e : pr.errors) print_diagnostic(tf.string(), "parse error", e, lines); ++total_failed; continue; }
            std::unordered_set<std::string> loaded;
            loaded.insert(fs::weakly_canonical(tf).string());
            if (!load_modules(pr.program, tf.parent_path(), exe_dir, loaded)) { ++total_failed; continue; }
            auto sr = nesove::analyze(pr.program);
            if (!sr.errors.empty()) { for (const auto& e : sr.errors) print_diagnostic(tf.string(), "type error", e, lines); ++total_failed; continue; }
            auto rep = nesove::run_tests(pr.program, tf.string());
            total_passed += rep.passed;
            total_failed += rep.failed;
        }
        std::cout << "Test summary: " << total_passed << " passed, " << total_failed << " failed\n";
        return (total_failed == 0) ? 0 : 1;
    }

    if (argc >= 3 && std::string(argv[1]) == "run") {
        std::string run_file = argv[2];
        std::ifstream in(run_file);
        if (!in) { std::cerr << "Error: cannot open '" << run_file << "'\n"; return 1; }
        std::ostringstream ss; ss << in.rdbuf();
        std::string src = ss.str();
        auto lines = split_lines(src);
        auto lr = nesove::lex(src);
        if (!lr.errors.empty()) { for (const auto& e : lr.errors) print_diagnostic(run_file, "lex error", e, lines); return 1; }
        auto pr = nesove::parse(lr.tokens);
        if (!pr.errors.empty()) { for (const auto& e : pr.errors) print_diagnostic(run_file, "parse error", e, lines); return 1; }
        std::unordered_set<std::string> loaded;
        loaded.insert(std::filesystem::weakly_canonical(run_file).string());
        if (!load_modules(pr.program, std::filesystem::path(run_file).parent_path(), exe_dir, loaded)) return 1;
        auto sr = nesove::analyze(pr.program);
        if (!sr.errors.empty()) { for (const auto& e : sr.errors) print_diagnostic(run_file, "type error", e, lines); return 1; }
        auto rr = nesove::run_program(pr.program);
        if (!rr.error.empty()) { std::cerr << "Runtime error: " << rr.error << "\n"; }
        return rr.exit_code;
    }

    if (argc >= 3 && std::string(argv[1]) == "fmt") {
        std::string fmt_file;
        bool write_in_place = false;
        for (int i = 2; i < argc; ++i) {
            std::string a = argv[i];
            if (a == "-w") write_in_place = true;
            else fmt_file = a;
        }
        std::ifstream in(fmt_file);
        if (!in) { std::cerr << "Error: cannot open '" << fmt_file << "'\n"; return 1; }
        std::ostringstream ss; ss << in.rdbuf();
        std::string src = ss.str();
        auto lines = split_lines(src);
        auto lr = nesove::lex(src);
        if (!lr.errors.empty()) { for (const auto& e : lr.errors) print_diagnostic(fmt_file, "lex error", e, lines); return 1; }
        auto pr = nesove::parse(lr.tokens);
        if (!pr.errors.empty()) { for (const auto& e : pr.errors) print_diagnostic(fmt_file, "parse error", e, lines); return 1; }
        std::string formatted = nesove::format_program(pr.program);
        if (write_in_place) {
            std::ofstream out(fmt_file);
            out << formatted;
        } else {
            std::cout << formatted;
        }
        return 0;
    }

    std::string input_path;
    std::string emit_kind = "native";
    std::string output_path;
    std::string target = "x86_64-windows";
    int opt_level = 0;
    int es_version = 2025;
    bool gui_subsystem = false;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "-h" || arg == "--help") {
            print_usage();
            return 0;
        } else if (arg.rfind("--emit=", 0) == 0) {
            emit_kind = arg.substr(7);
            int es = parse_es_version(emit_kind);
            if (es != 0) {
                emit_kind = "js";
                es_version = es;
            }
        } else if (arg.rfind("--js-target=", 0) == 0 || arg.rfind("--es=", 0) == 0) {
            std::string val = (arg.rfind("--es=", 0) == 0) ? arg.substr(5) : arg.substr(12);
            int es = parse_es_version(val);
            if (es == 0) {
                std::cerr << "Error: unsupported ECMAScript target '" << val << "' (supported: es2015..es2025)\n";
                return 1;
            }
            es_version = es;
        } else if (arg.rfind("--target=", 0) == 0) {
            target = arg.substr(9);
            if (target == "x86_64-none") emit_kind = "bin";
        } else if (arg == "--gui" || arg == "--subsystem=gui") {
            gui_subsystem = true;
        } else if (arg == "-o" && i + 1 < argc) {
            output_path = argv[++i];
        } else if (arg == "-O0") {
            opt_level = 0;
        } else if (arg == "-O1") {
            opt_level = 1;
        } else if (arg == "-O2") {
            opt_level = 2;
        } else if (arg == "-O3") {
            opt_level = 3;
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
    auto src_lines = split_lines(source);

    // 1. Lex
    auto lex_res = nesove::lex(source);
    if (!lex_res.errors.empty()) {
        for (const auto& e : lex_res.errors) print_diagnostic(input_path, "lex error", e, src_lines);
        return 1;
    }

    // 2. Parse
    auto parse_res = nesove::parse(lex_res.tokens);
    if (!parse_res.errors.empty()) {
        for (const auto& e : parse_res.errors) print_diagnostic(input_path, "parse error", e, src_lines);
        return 1;
    }

    // 2.5 Load imported modules (`use foo.bar`)
    {
        std::unordered_set<std::string> loaded;
        loaded.insert(std::filesystem::weakly_canonical(input_path).string());
        if (!load_modules(parse_res.program, std::filesystem::path(input_path).parent_path(), exe_dir, loaded)) {
            return 1;
        }
    }

    // 3. Semantic Analysis
    auto sema_res = nesove::analyze(parse_res.program);
    if (!sema_res.errors.empty()) {
        for (const auto& e : sema_res.errors) print_diagnostic(input_path, "type error", e, src_lines);
        return 1;
    }

    // 4. Optimization
    if (opt_level > 0) {
        nesove::optimize(parse_res.program, opt_level);
    }

    // 5. Emit
    if (emit_kind == "c") {
        std::string code = nesove::emit_c(parse_res.program);
        std::ofstream out(output_path);
        out << code;
    } else if (emit_kind == "cpp") {
        std::string code = nesove::emit_cpp(parse_res.program);
        std::ofstream out(output_path);
        out << code;
    } else if (emit_kind == "js" || emit_kind == "javascript") {
        auto res = nesove::emit_js(parse_res.program, es_version);
        if (!res.error.empty()) {
            std::cerr << "Emit error: " << res.error << "\n";
            return 1;
        }
        std::ofstream out(output_path);
        out << res.code;
    } else if (emit_kind == "py" || emit_kind == "python") {
        auto res = nesove::emit_py(parse_res.program);
        if (!res.error.empty()) {
            std::cerr << "Emit error: " << res.error << "\n";
            return 1;
        }
        std::ofstream out(output_path);
        out << res.code;
    } else if (emit_kind == "wasm") {
        auto res = nesove::emit_wasm(parse_res.program);
        if (!res.error.empty()) {
            std::cerr << "Emit error: " << res.error << "\n";
            return 1;
        }
        std::ofstream out(output_path, std::ios::binary);
        out.write(reinterpret_cast<const char*>(res.bytes.data()), static_cast<std::streamsize>(res.bytes.size()));
    } else if (emit_kind == "nir") {
        auto mod = nesove::lower_to_nir(parse_res.program);
        if (opt_level > 0) nesove::optimize_nir(mod);
        std::ofstream out(output_path);
        out << nesove::dump_nir(mod);
    } else if (emit_kind == "native") {
        auto res = (target == "x86_64-linux")
            ? nesove::emit_native_elf64(parse_res.program)
            : nesove::emit_native_pe64(parse_res.program, gui_subsystem);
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
