#include "opt.hpp"
#include <cmath>

namespace nesove {

namespace {

class Optimizer {
public:
    OptStats run(Program& prog, int level) {
        if (level <= 0) return stats_;
        for (auto& fn : prog.functions) {
            opt_block(fn.body);
        }
        if (prog.entry.has_value()) {
            opt_block(prog.entry->body);
        }
        return stats_;
    }

private:
    OptStats stats_;

    void opt_block(std::vector<StmtPtr>& stmts) {
        std::vector<StmtPtr> out;
        out.reserve(stmts.size());
        bool terminated = false;

        for (auto& s : stmts) {
            if (terminated) {
                stats_.dead_stmts_removed++;
                continue;
            }
            if (auto* vd = dynamic_cast<VarDeclStmt*>(s.get())) {
                vd->init = fold_expr(std::move(vd->init));
                out.push_back(std::move(s));
            } else if (auto* as = dynamic_cast<AssignStmt*>(s.get())) {
                as->value = fold_expr(std::move(as->value));
                out.push_back(std::move(s));
            } else if (auto* ret = dynamic_cast<ReturnStmt*>(s.get())) {
                if (ret->value) ret->value = fold_expr(std::move(ret->value));
                out.push_back(std::move(s));
                terminated = true;
            } else if (auto* ifs = dynamic_cast<IfStmt*>(s.get())) {
                ifs->condition = fold_expr(std::move(ifs->condition));
                opt_block(ifs->then_body);
                opt_block(ifs->else_body);
                if (auto* b = dynamic_cast<BoolLitExpr*>(ifs->condition.get())) {
                    stats_.branches_simplified++;
                    auto& chosen = b->value ? ifs->then_body : ifs->else_body;
                    for (auto& cs : chosen) {
                        if (dynamic_cast<ReturnStmt*>(cs.get())) terminated = true;
                        out.push_back(std::move(cs));
                    }
                } else {
                    out.push_back(std::move(s));
                }
            } else if (auto* rep = dynamic_cast<RepeatStmt*>(s.get())) {
                rep->count = fold_expr(std::move(rep->count));
                opt_block(rep->body);
                if (auto* cnt = dynamic_cast<IntLitExpr*>(rep->count.get()); cnt && cnt->value <= 0) {
                    stats_.dead_stmts_removed++;
                } else {
                    out.push_back(std::move(s));
                }
            } else if (auto* wh = dynamic_cast<WhileStmt*>(s.get())) {
                wh->condition = fold_expr(std::move(wh->condition));
                opt_block(wh->body);
                if (auto* b = dynamic_cast<BoolLitExpr*>(wh->condition.get()); b && !b->value) {
                    stats_.dead_stmts_removed++;
                } else {
                    out.push_back(std::move(s));
                }
            } else if (auto* mb = dynamic_cast<MemoryBlockStmt*>(s.get())) {
                opt_block(mb->body);
                out.push_back(std::move(s));
            } else if (auto* es = dynamic_cast<ExprStmt*>(s.get())) {
                es->expr = fold_expr(std::move(es->expr));
                out.push_back(std::move(s));
            } else {
                out.push_back(std::move(s));
            }
        }
        stmts = std::move(out);
    }

    ExprPtr fold_expr(ExprPtr expr) {
        if (!expr) return nullptr;

        if (auto* u = dynamic_cast<UnaryExpr*>(expr.get())) {
            u->operand = fold_expr(std::move(u->operand));
            if (auto* il = dynamic_cast<IntLitExpr*>(u->operand.get()); il && u->op == TokenKind::Minus) {
                auto res = std::make_unique<IntLitExpr>();
                res->loc = u->loc;
                res->inferred_type = u->inferred_type;
                res->value = -il->value;
                stats_.constants_folded++;
                return res;
            }
            if (auto* fl = dynamic_cast<FloatLitExpr*>(u->operand.get()); fl && u->op == TokenKind::Minus) {
                auto res = std::make_unique<FloatLitExpr>();
                res->loc = u->loc;
                res->inferred_type = u->inferred_type;
                res->value = -fl->value;
                stats_.constants_folded++;
                return res;
            }
            if (auto* bl = dynamic_cast<BoolLitExpr*>(u->operand.get()); bl && u->op == TokenKind::Bang) {
                auto res = std::make_unique<BoolLitExpr>();
                res->loc = u->loc;
                res->inferred_type = u->inferred_type;
                res->value = !bl->value;
                stats_.constants_folded++;
                return res;
            }
            return expr;
        }

        if (auto* b = dynamic_cast<BinaryExpr*>(expr.get())) {
            b->lhs = fold_expr(std::move(b->lhs));
            b->rhs = fold_expr(std::move(b->rhs));

            // Integer constant folding
            if (auto* li = dynamic_cast<IntLitExpr*>(b->lhs.get())) {
                if (auto* ri = dynamic_cast<IntLitExpr*>(b->rhs.get())) {
                    int64_t l = li->value, r = ri->value;
                    switch (b->op) {
                        case TokenKind::Plus:
                        case TokenKind::Minus:
                        case TokenKind::Star:
                        case TokenKind::Slash:
                        case TokenKind::Percent: {
                            if ((b->op == TokenKind::Slash || b->op == TokenKind::Percent) && r == 0) break;
                            int64_t v = 0;
                            if (b->op == TokenKind::Plus) v = static_cast<int64_t>(static_cast<uint64_t>(l) + static_cast<uint64_t>(r));
                            else if (b->op == TokenKind::Minus) v = static_cast<int64_t>(static_cast<uint64_t>(l) - static_cast<uint64_t>(r));
                            else if (b->op == TokenKind::Star) v = static_cast<int64_t>(static_cast<uint64_t>(l) * static_cast<uint64_t>(r));
                            else if (b->op == TokenKind::Slash) v = l / r;
                            else if (b->op == TokenKind::Percent) v = l % r;
                            auto res = std::make_unique<IntLitExpr>();
                            res->loc = b->loc; res->inferred_type = b->inferred_type; res->value = v;
                            stats_.constants_folded++;
                            return res;
                        }
                        case TokenKind::EqEq: case TokenKind::BangEq:
                        case TokenKind::Lt: case TokenKind::Gt:
                        case TokenKind::LtEq: case TokenKind::GtEq: {
                            bool v = false;
                            if (b->op == TokenKind::EqEq) v = (l == r);
                            else if (b->op == TokenKind::BangEq) v = (l != r);
                            else if (b->op == TokenKind::Lt) v = (l < r);
                            else if (b->op == TokenKind::Gt) v = (l > r);
                            else if (b->op == TokenKind::LtEq) v = (l <= r);
                            else if (b->op == TokenKind::GtEq) v = (l >= r);
                            auto res = std::make_unique<BoolLitExpr>();
                            res->loc = b->loc; res->inferred_type = b->inferred_type; res->value = v;
                            stats_.constants_folded++;
                            return res;
                        }
                        default: break;
                    }
                }
            }

            // Float constant folding
            if (auto* lf = dynamic_cast<FloatLitExpr*>(b->lhs.get())) {
                if (auto* rf = dynamic_cast<FloatLitExpr*>(b->rhs.get())) {
                    double l = lf->value, r = rf->value;
                    if (b->op == TokenKind::Plus || b->op == TokenKind::Minus ||
                        b->op == TokenKind::Star || b->op == TokenKind::Slash) {
                        double v = 0.0;
                        if (b->op == TokenKind::Plus) v = l + r;
                        else if (b->op == TokenKind::Minus) v = l - r;
                        else if (b->op == TokenKind::Star) v = l * r;
                        else if (b->op == TokenKind::Slash) v = l / r;
                        auto res = std::make_unique<FloatLitExpr>();
                        res->loc = b->loc; res->inferred_type = b->inferred_type; res->value = v;
                        stats_.constants_folded++;
                        return res;
                    }
                }
            }

            // Boolean constant folding
            if (auto* lb = dynamic_cast<BoolLitExpr*>(b->lhs.get())) {
                if (auto* rb = dynamic_cast<BoolLitExpr*>(b->rhs.get())) {
                    if (b->op == TokenKind::AmpAmp || b->op == TokenKind::PipePipe) {
                        auto res = std::make_unique<BoolLitExpr>();
                        res->loc = b->loc; res->inferred_type = b->inferred_type;
                        res->value = (b->op == TokenKind::AmpAmp) ? (lb->value && rb->value) : (lb->value || rb->value);
                        stats_.constants_folded++;
                        return res;
                    }
                }
            }
            return expr;
        }

        if (auto* c = dynamic_cast<CallExpr*>(expr.get())) {
            for (auto& arg : c->args) arg = fold_expr(std::move(arg));
            return expr;
        }
        if (auto* fa = dynamic_cast<FieldAccessExpr*>(expr.get())) {
            fa->object = fold_expr(std::move(fa->object));
            return expr;
        }
        if (auto* mc = dynamic_cast<MethodCallExpr*>(expr.get())) {
            mc->object = fold_expr(std::move(mc->object));
            for (auto& a : mc->args) a = fold_expr(std::move(a));
            return expr;
        }
        if (auto* is = dynamic_cast<InterpStringExpr*>(expr.get())) {
            for (auto& p : is->parts) {
                if (p.is_expr && p.expr) p.expr = fold_expr(std::move(p.expr));
            }
            return expr;
        }
        return expr;
    }
};

} // namespace

OptStats optimize(Program& program, int opt_level) {
    Optimizer opt;
    return opt.run(program, opt_level);
}

} // namespace nesove
