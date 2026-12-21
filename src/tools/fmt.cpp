#include "tools/fmt.hpp"
#include <sstream>

namespace nesove {

namespace {

std::string escape_ns_str(const std::string& s) {
    std::string out = "\"";
    for (char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\t': out += "\\t"; break;
            case '\r': out += "\\r"; break;
            default:   out.push_back(c); break;
        }
    }
    out.push_back('"');
    return out;
}

class Formatter {
public:
    std::string format(const Program& prog) {
        bool need_blank = false;

        if (!prog.uses.empty()) {
            for (const auto& u : prog.uses) {
                out_ << "use ";
                for (size_t i = 0; i < u.path.size(); ++i) {
                    if (i > 0) out_ << ".";
                    out_ << u.path[i];
                }
                out_ << "\n";
            }
            need_blank = true;
        }

        for (const auto& rec : prog.records) {
            if (need_blank) out_ << "\n";
            out_ << "data " << rec.name << " {\n";
            for (const auto& f : rec.fields) {
                out_ << "    " << f.type.to_string() << " " << f.name << "\n";
            }
            out_ << "}\n";
            need_blank = true;
        }

        for (const auto& fn : prog.functions) {
            if (need_blank) out_ << "\n";
            if (fn.is_portable) out_ << "portable ";
            if (fn.is_extern) {
                out_ << "extern ";
                if (!fn.extern_lib.empty() && fn.extern_lib != "KERNEL32.dll") {
                    out_ << escape_ns_str(fn.extern_lib) << " ";
                }
            }
            out_ << "func " << fn.name << "(";
            for (size_t i = 0; i < fn.params.size(); ++i) {
                if (i > 0) out_ << ", ";
                out_ << fn.params[i].type.to_string() << " " << fn.params[i].name;
            }
            out_ << ")";
            if (fn.return_type.kind != TypeKind::Void) {
                out_ << ": " << fn.return_type.to_string();
            }
            if (fn.is_extern) {
                out_ << "\n";
            } else {
                out_ << " {\n";
                indent_++;
                for (const auto& s : fn.body) fmt_stmt(*s);
                indent_--;
                out_ << "}\n";
            }
            need_blank = true;
        }

        if (prog.entry.has_value()) {
            if (need_blank) out_ << "\n";
            out_ << "entry {\n";
            indent_++;
            for (const auto& s : prog.entry->body) fmt_stmt(*s);
            indent_--;
            out_ << "}\n";
        }

        return out_.str();
    }

private:
    std::ostringstream out_;
    int indent_ = 0;

    void pad() {
        for (int i = 0; i < indent_; ++i) out_ << "    ";
    }

    void fmt_stmt(const Stmt& stmt) {
        if (auto* vd = dynamic_cast<const VarDeclStmt*>(&stmt)) {
            pad();
            if (!vd->is_mutable && !vd->declared_type.has_value()) {
                out_ << vd->name << " := " << fmt_expr(*vd->init) << "\n";
            } else {
                out_ << (vd->is_mutable ? "var " : "val ") << vd->name;
                if (vd->declared_type.has_value()) out_ << ": " << vd->declared_type->to_string();
                out_ << " = " << fmt_expr(*vd->init) << "\n";
            }
            return;
        }
        if (auto* as = dynamic_cast<const AssignStmt*>(&stmt)) {
            pad();
            out_ << as->target << " " << token_kind_name(as->op) << " " << fmt_expr(*as->value) << "\n";
            return;
        }
        if (auto* fa = dynamic_cast<const FieldAssignStmt*>(&stmt)) {
            pad();
            out_ << fmt_expr(*fa->object) << "." << fa->field << " " << token_kind_name(fa->op) << " " << fmt_expr(*fa->value) << "\n";
            return;
        }
        if (auto* ia = dynamic_cast<const IndexAssignStmt*>(&stmt)) {
            pad();
            out_ << fmt_expr(*ia->object) << "[" << fmt_expr(*ia->index) << "] " << token_kind_name(ia->op) << " " << fmt_expr(*ia->value) << "\n";
            return;
        }
        if (dynamic_cast<const BreakStmt*>(&stmt)) { pad(); out_ << "break\n"; return; }
        if (dynamic_cast<const ContinueStmt*>(&stmt)) { pad(); out_ << "continue\n"; return; }
        if (auto* ret = dynamic_cast<const ReturnStmt*>(&stmt)) {
            pad();
            if (ret->value) out_ << "return " << fmt_expr(*ret->value) << "\n";
            else out_ << "return\n";
            return;
        }
        if (auto* ifs = dynamic_cast<const IfStmt*>(&stmt)) {
            pad();
            out_ << "if " << fmt_expr(*ifs->condition) << " {\n";
            indent_++;
            for (const auto& s : ifs->then_body) fmt_stmt(*s);
            indent_--;
            pad();
            if (!ifs->else_body.empty()) {
                out_ << "} else {\n";
                indent_++;
                for (const auto& s : ifs->else_body) fmt_stmt(*s);
                indent_--;
                pad();
            }
            out_ << "}\n";
            return;
        }
        if (auto* rep = dynamic_cast<const RepeatStmt*>(&stmt)) {
            pad();
            out_ << "repeat " << fmt_expr(*rep->count);
            if (!rep->iter_var.empty()) out_ << " as " << rep->iter_var;
            out_ << " {\n";
            indent_++;
            for (const auto& s : rep->body) fmt_stmt(*s);
            indent_--;
            pad();
            out_ << "}\n";
            return;
        }
        if (auto* wh = dynamic_cast<const WhileStmt*>(&stmt)) {
            pad();
            out_ << "while " << fmt_expr(*wh->condition) << " {\n";
            indent_++;
            for (const auto& s : wh->body) fmt_stmt(*s);
            indent_--;
            pad();
            out_ << "}\n";
            return;
        }
        if (auto* mb = dynamic_cast<const MemoryBlockStmt*>(&stmt)) {
            pad();
            out_ << "memory {\n";
            indent_++;
            for (const auto& s : mb->body) fmt_stmt(*s);
            indent_--;
            pad();
            out_ << "}\n";
            return;
        }
        if (auto* es = dynamic_cast<const ExprStmt*>(&stmt)) {
            pad();
            out_ << fmt_expr(*es->expr) << "\n";
            return;
        }
    }

    std::string fmt_expr(const Expr& expr) {
        if (auto* e = dynamic_cast<const IntLitExpr*>(&expr)) return std::to_string(e->value);
        if (auto* e = dynamic_cast<const FloatLitExpr*>(&expr)) {
            std::ostringstream ss; ss << e->value;
            std::string s = ss.str();
            if (s.find('.') == std::string::npos && s.find('e') == std::string::npos) s += ".0";
            return s;
        }
        if (auto* e = dynamic_cast<const BoolLitExpr*>(&expr)) return e->value ? "true" : "false";
        if (auto* e = dynamic_cast<const StringLitExpr*>(&expr)) return escape_ns_str(e->value);
        if (auto* e = dynamic_cast<const InterpStringExpr*>(&expr)) {
            std::string res = "\"";
            for (const auto& p : e->parts) {
                if (!p.is_expr) res += p.text;
                else res += "{" + fmt_expr(*p.expr) + "}";
            }
            res += "\"";
            return res;
        }
        if (auto* e = dynamic_cast<const IdentExpr*>(&expr)) return e->name;
        if (auto* e = dynamic_cast<const RefExpr*>(&expr)) return "ref " + e->target_name;
        if (auto* e = dynamic_cast<const UnaryExpr*>(&expr)) return std::string(token_kind_name(e->op)) + fmt_expr(*e->operand);
        if (auto* e = dynamic_cast<const FieldAccessExpr*>(&expr)) return fmt_expr(*e->object) + "." + e->field;
        if (auto* e = dynamic_cast<const MethodCallExpr*>(&expr)) {
            std::string s = fmt_expr(*e->object) + "." + e->method + "(";
            for (size_t i = 0; i < e->args.size(); ++i) {
                if (i > 0) s += ", ";
                s += fmt_expr(*e->args[i]);
            }
            s += ")";
            return s;
        }
        if (auto* e = dynamic_cast<const IndexExpr*>(&expr)) return fmt_expr(*e->object) + "[" + fmt_expr(*e->index) + "]";
        if (auto* e = dynamic_cast<const ArrayLitExpr*>(&expr)) {
            std::string res = "[";
            for (size_t i = 0; i < e->elements.size(); ++i) {
                if (i > 0) res += ", ";
                res += fmt_expr(*e->elements[i]);
            }
            return res + "]";
        }
        if (auto* e = dynamic_cast<const BinaryExpr*>(&expr)) {
            return fmt_expr(*e->lhs) + " " + token_kind_name(e->op) + " " + fmt_expr(*e->rhs);
        }
        if (auto* e = dynamic_cast<const CallExpr*>(&expr)) {
            std::string res = e->callee + "(";
            for (size_t i = 0; i < e->args.size(); ++i) {
                if (i > 0) res += ", ";
                res += fmt_expr(*e->args[i]);
            }
            return res + ")";
        }
        return "";
    }
};

} // namespace

std::string format_program(const Program& program) {
    Formatter f;
    return f.format(program);
}

} // namespace nesove
