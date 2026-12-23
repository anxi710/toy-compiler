#pragma once

#include "ast.hpp"
#include "oop_visitor.hpp"

namespace sem {

class ReturnChecker : public ast::BaseVisitor {
public:
  ~ReturnChecker() override = default;

public:
  void visit(ast::StmtBlockExpr &sbexpr) override;
  void visit(ast::VarDeclStmt &vdstmt) override;
  void visit(ast::ExprStmt &estmt) override;
  void visit(ast::RetExpr &rexpr) override;
  void visit(ast::BreakExpr &bexpr) override;
  void visit(ast::ContinueExpr &) override { jumps = true; }
  void visit(ast::AssignExpr &aexpr) override;
  void visit(ast::BracketExpr &bexpr) override;
  void visit(ast::UnaryExpr &expr) override { expr.operand->accept(*this); }
  // Only the left operand runs on every path.
  void visit(ast::LogicalExpr &expr) override { expr.lhs->accept(*this); }
  void visit(ast::NamedExpr &expr) override {
    for (auto &field : expr.fields) field.value->accept(*this);
  }
  void visit(ast::MatchExpr &expr) override;
  void visit(ast::IfExpr &iexpr) override;
  void visit(ast::ElseClause &eclause) override;
  void visit(ast::WhileLoopExpr&wlexpr) override;
  void visit(ast::ForLoopExpr &flexpr) override;
  void visit(ast::LoopExpr&lexpr) override;

public:
  bool stops() const { return has_ret || jumps; }
  bool has_ret = false;
  bool may_break = false;

private:
  bool jumps = false; // break or continue ends this path only inside the loop
};

} // namespace sem
