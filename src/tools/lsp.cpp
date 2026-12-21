#include "lsp.hpp"
#include "fmt.hpp"
#include "../frontend/lexer.hpp"
#include "../frontend/parser.hpp"
#include "../frontend/sema.hpp"

#include <cstdlib>
#include <iostream>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace nesove {
namespace {

std::string json_escape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned char>(c));
                    out += buf;
                } else {
                    out.push_back(c);
                }
                break;
        }
    }
    return out;
}

bool extract_json_string(const std::string& json, const std::string& key, std::string& out) {
    std::string needle = "\"" + key + "\"";
    size_t pos = json.find(needle);
    if (pos == std::string::npos) return false;
    pos = json.find(':', pos + needle.size());
    if (pos == std::string::npos) return false;
    pos = json.find('"', pos + 1);
    if (pos == std::string::npos) return false;
    ++pos;
    std::string val;
    while (pos < json.size() && json[pos] != '"') {
        if (json[pos] == '\\' && pos + 1 < json.size()) {
            ++pos;
            switch (json[pos]) {
                case 'n':  val.push_back('\n'); break;
                case 'r':  val.push_back('\r'); break;
                case 't':  val.push_back('\t'); break;
                case '"':  val.push_back('"');  break;
                case '\\': val.push_back('\\'); break;
                default:   val.push_back(json[pos]); break;
            }
        } else {
            val.push_back(json[pos]);
        }
        ++pos;
    }
    out = std::move(val);
    return true;
}

bool extract_json_id(const std::string& json, std::string& out) {
    size_t pos = json.find("\"id\"");
    if (pos == std::string::npos) return false;
    pos = json.find(':', pos + 4);
    if (pos == std::string::npos) return false;
    ++pos;
    while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t')) ++pos;
    if (pos >= json.size()) return false;
    if (json[pos] == '"') {
        size_t end = json.find('"', pos + 1);
        if (end == std::string::npos) return false;
        out = json.substr(pos, end - pos + 1);
        return true;
    }
    size_t start = pos;
    while (pos < json.size() && (std::isdigit(static_cast<unsigned char>(json[pos])) || json[pos] == '-')) ++pos;
    if (pos == start) return false;
    out = json.substr(start, pos - start);
    return true;
}

bool extract_json_int(const std::string& json, const std::string& key, int& out) {
    std::string needle = "\"" + key + "\"";
    size_t pos = json.find(needle);
    if (pos == std::string::npos) return false;
    pos = json.find(':', pos + needle.size());
    if (pos == std::string::npos) return false;
    ++pos;
    while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t')) ++pos;
    if (pos >= json.size() || (!std::isdigit(static_cast<unsigned char>(json[pos])) && json[pos] != '-')) return false;
    out = std::atoi(json.c_str() + pos);
    return true;
}

std::string word_at_position(const std::string& text, int target_line, int target_col) {
    int cur_line = 0;
    size_t line_start = 0;
    while (cur_line < target_line && line_start < text.size()) {
        size_t nl = text.find('\n', line_start);
        if (nl == std::string::npos) return "";
        line_start = nl + 1;
        ++cur_line;
    }
    size_t line_end = text.find('\n', line_start);
    if (line_end == std::string::npos) line_end = text.size();
    std::string line = text.substr(line_start, line_end - line_start);
    if (target_col < 0 || static_cast<size_t>(target_col) >= line.size()) return "";
    auto is_ident = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; };
    size_t s = static_cast<size_t>(target_col);
    if (!is_ident(line[s])) return "";
    size_t e = s;
    while (s > 0 && is_ident(line[s - 1])) --s;
    while (e < line.size() && is_ident(line[e])) ++e;
    return line.substr(s, e - s);
}

std::string build_hover(const std::string& text, int line, int col) {
    std::string word = word_at_position(text, line, col);
    if (word.empty()) return "null";

    static const std::unordered_map<std::string, std::string> builtins = {
        {"print",     "builtin func print(value): void"},
        {"len",       "builtin func len(array | string): int32"},
        {"alloc",     "builtin func alloc(int64 bytes): ref int64 (requires memory block)"},
        {"free",      "builtin func free(ref T ptr): void (requires memory block)"},
        {"read",      "builtin func read(ref T ptr): T (requires memory block)"},
        {"write",     "builtin func write(ref T ptr, T value): void (requires memory block)"},
        {"assert",    "builtin func assert(bool cond): void"},
        {"assert_eq", "builtin func assert_eq(T actual, T expected): void"},
    };
    auto bit = builtins.find(word);
    if (bit != builtins.end()) {
        return "{\"contents\":{\"kind\":\"markdown\",\"value\":\"```nesove\\n" + json_escape(bit->second) + "\\n```\"}}";
    }

    auto lr = lex(text);
    if (!lr.errors.empty()) return "null";
    auto pr = parse(lr.tokens);
    if (!pr.errors.empty()) return "null";

    for (const auto& fn : pr.program.functions) {
        if (fn.name == word) {
            std::ostringstream sig;
            if (fn.is_portable) sig << "portable ";
            if (fn.is_extern) sig << "extern ";
            sig << "func " << fn.name << "(";
            for (size_t i = 0; i < fn.params.size(); ++i) {
                if (i > 0) sig << ", ";
                sig << fn.params[i].type.to_string() << " " << fn.params[i].name;
            }
            sig << ")";
            if (fn.return_type.kind != TypeKind::Void) sig << ": " << fn.return_type.to_string();
            return "{\"contents\":{\"kind\":\"markdown\",\"value\":\"```nesove\\n" + json_escape(sig.str()) + "\\n```\"}}";
        }
    }
    for (const auto& rec : pr.program.records) {
        if (rec.name == word) {
            std::ostringstream sig;
            sig << "data " << rec.name << " { ";
            for (size_t i = 0; i < rec.fields.size(); ++i) {
                if (i > 0) sig << ", ";
                sig << rec.fields[i].type.to_string() << " " << rec.fields[i].name;
            }
            sig << " }";
            return "{\"contents\":{\"kind\":\"markdown\",\"value\":\"```nesove\\n" + json_escape(sig.str()) + "\\n```\"}}";
        }
    }
    return "null";
}

std::string build_document_symbols(const std::string& text) {
    auto lr = lex(text);
    if (!lr.errors.empty()) return "[]";
    auto pr = parse(lr.tokens);
    if (!pr.errors.empty()) return "[]";

    std::ostringstream os;
    os << "[";
    bool first = true;
    auto emit_sym = [&](const std::string& name, int kind, int line1) {
        int l = (line1 > 0) ? (line1 - 1) : 0;
        if (!first) os << ",";
        first = false;
        os << "{\"name\":\"" << json_escape(name) << "\",\"kind\":" << kind
           << ",\"range\":{\"start\":{\"line\":" << l << ",\"character\":0},\"end\":{\"line\":" << l << ",\"character\":1}}"
           << ",\"selectionRange\":{\"start\":{\"line\":" << l << ",\"character\":0},\"end\":{\"line\":" << l << ",\"character\":1}}}";
    };
    for (const auto& rec : pr.program.records) emit_sym(rec.name, rec.is_class ? 5 : 23, rec.loc.line); // 5 = Class, 23 = Struct
    for (const auto& fn : pr.program.functions) emit_sym(fn.is_method ? (fn.owner_class + "." + fn.method_name) : fn.name, fn.is_method ? 6 : 12, fn.loc.line); // 6 = Method, 12 = Function
    if (pr.program.entry) emit_sym("entry", 12, pr.program.entry->loc.line);
    os << "]";
    return os.str();
}

void send_lsp_message(const std::string& body) {
    std::cout << "Content-Length: " << body.size() << "\r\n\r\n" << body << std::flush;
}

bool read_lsp_message(std::string& body) {
    std::string header;
    size_t content_length = 0;
    while (std::getline(std::cin, header)) {
        if (!header.empty() && header.back() == '\r') header.pop_back();
        if (header.empty()) break;
        const std::string prefix = "Content-Length:";
        if (header.rfind(prefix, 0) == 0) {
            content_length = static_cast<size_t>(std::strtoull(header.substr(prefix.size()).c_str(), nullptr, 10));
        }
    }
    if (!std::cin || content_length == 0) return false;
    body.assign(content_length, '\0');
    std::cin.read(body.data(), static_cast<std::streamsize>(content_length));
    return std::cin.gcount() == static_cast<std::streamsize>(content_length);
}

struct LspDiag {
    int line = 0; // 0-based
    int col = 0;  // 0-based
    std::string message;
};

LspDiag parse_diag(const std::string& raw) {
    LspDiag d;
    d.message = raw;
    if (raw.rfind("Line ", 0) == 0) {
        size_t c1 = raw.find(':', 5);
        size_t c2 = (c1 != std::string::npos) ? raw.find(':', c1 + 1) : std::string::npos;
        if (c1 != std::string::npos && c2 != std::string::npos) {
            int l = std::atoi(raw.substr(5, c1 - 5).c_str());
            int c = std::atoi(raw.substr(c1 + 1, c2 - c1 - 1).c_str());
            d.line = (l > 0) ? (l - 1) : 0;
            d.col  = (c > 0) ? (c - 1) : 0;
            size_t msg_start = c2 + 1;
            if (msg_start < raw.size() && raw[msg_start] == ' ') ++msg_start;
            d.message = raw.substr(msg_start);
        }
    }
    return d;
}

void publish_diagnostics(const std::string& uri, const std::string& text) {
    std::vector<LspDiag> diags;
    auto lr = lex(text);
    for (const auto& e : lr.errors) diags.push_back(parse_diag(e));
    if (lr.errors.empty()) {
        auto pr = parse(lr.tokens);
        for (const auto& e : pr.errors) diags.push_back(parse_diag(e));
        if (pr.errors.empty()) {
            auto sr = analyze(pr.program);
            for (const auto& e : sr.errors) diags.push_back(parse_diag(e));
        }
    }

    std::ostringstream os;
    os << "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/publishDiagnostics\",\"params\":{"
       << "\"uri\":\"" << json_escape(uri) << "\",\"diagnostics\":[";
    for (size_t i = 0; i < diags.size(); ++i) {
        if (i > 0) os << ",";
        os << "{\"range\":{\"start\":{\"line\":" << diags[i].line << ",\"character\":" << diags[i].col
           << "},\"end\":{\"line\":" << diags[i].line << ",\"character\":" << (diags[i].col + 1)
           << "}},\"severity\":1,\"source\":\"nsc\",\"message\":\"" << json_escape(diags[i].message) << "\"}";
    }
    os << "]}}";
    send_lsp_message(os.str());
}

} // namespace

int run_lsp() {
    std::unordered_map<std::string, std::string> docs;
    bool shutdown_requested = false;
    std::string msg;

    while (read_lsp_message(msg)) {
        std::string method;
        extract_json_string(msg, "method", method);
        std::string id;
        bool has_id = extract_json_id(msg, id);

        if (method == "initialize") {
            std::string resp = "{\"jsonrpc\":\"2.0\",\"id\":" + (has_id ? id : "null") +
                               ",\"result\":{\"capabilities\":{\"textDocumentSync\":1,\"documentFormattingProvider\":true,"
                               "\"hoverProvider\":true,\"documentSymbolProvider\":true},"
                               "\"serverInfo\":{\"name\":\"nsc-lsp\",\"version\":\"0.2\"}}}";
            send_lsp_message(resp);
        } else if (method == "textDocument/didOpen" || method == "textDocument/didChange") {
            std::string uri, text;
            if (extract_json_string(msg, "uri", uri) && extract_json_string(msg, "text", text)) {
                docs[uri] = text;
                publish_diagnostics(uri, text);
            }
        } else if (method == "textDocument/hover") {
            std::string uri;
            int line = 0, ch = 0;
            std::string result = "null";
            if (extract_json_string(msg, "uri", uri) && docs.count(uri) &&
                extract_json_int(msg, "line", line) && extract_json_int(msg, "character", ch)) {
                result = build_hover(docs[uri], line, ch);
            }
            send_lsp_message("{\"jsonrpc\":\"2.0\",\"id\":" + (has_id ? id : "null") + ",\"result\":" + result + "}");
        } else if (method == "textDocument/documentSymbol") {
            std::string uri;
            std::string result = "[]";
            if (extract_json_string(msg, "uri", uri) && docs.count(uri)) {
                result = build_document_symbols(docs[uri]);
            }
            send_lsp_message("{\"jsonrpc\":\"2.0\",\"id\":" + (has_id ? id : "null") + ",\"result\":" + result + "}");
        } else if (method == "textDocument/formatting") {
            std::string uri;
            std::string resp_result = "[]";
            if (extract_json_string(msg, "uri", uri) && docs.count(uri)) {
                auto lr = lex(docs[uri]);
                if (lr.errors.empty()) {
                    auto pr = parse(lr.tokens);
                    if (pr.errors.empty()) {
                        std::string formatted = format_program(pr.program);
                        resp_result = "[{\"range\":{\"start\":{\"line\":0,\"character\":0},\"end\":{\"line\":999999,\"character\":0}},\"newText\":\"" +
                                      json_escape(formatted) + "\"}]";
                    }
                }
            }
            send_lsp_message("{\"jsonrpc\":\"2.0\",\"id\":" + (has_id ? id : "null") + ",\"result\":" + resp_result + "}");
        } else if (method == "shutdown") {
            shutdown_requested = true;
            send_lsp_message("{\"jsonrpc\":\"2.0\",\"id\":" + (has_id ? id : "null") + ",\"result\":null}");
        } else if (method == "exit") {
            return shutdown_requested ? 0 : 1;
        }
    }
    return 0;
}

} // namespace nesove
