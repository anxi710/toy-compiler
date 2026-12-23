#pragma once

#include "ast.hpp"
#include "err_report.hpp"
#include "oop_visitor.hpp"
#include "type_factory.hpp"
#include "semantic_context.hpp"

namespace sem {

// 检查 statement block expression 中是否含有 break 语句
// 并检查各 break 语句是否具有相同的返回值类型
// 存储检查结果以便外部直接访问
class BreakChecker : public ast::BaseVisitor {
public:
  BreakChecker(const sem::SemanticContext &ctx,
    err::ErrReporter &reporter) : ctx(ctx), reporter(reporter) {}
  ~BreakChecker() override = default;

public:
  void visit(ast::StmtBlockExpr &sbexpr) override;
  void visit(ast::VarDeclStmt &vdstmt) override;
  void visit(ast::ExprStmt &estmt) override;
  void visit(ast::RetExpr &rexpr) override;
  void visit(ast::BreakExpr &bexpr) override;
  void visit(ast::AssignExpr &aexpr) override;
  void visit(ast::BracketExpr &bexpr) override;
  void visit(ast::UnaryExpr &expr) override { expr.operand->accept(*this); }
  void visit(ast::RefExpr &expr) override { expr.operand->accept(*this); }
  void visit(ast::ArrAcc &expr) override { expr.base->accept(*this); expr.idx->accept(*this); }
  void visit(ast::TupAcc &expr) override { expr.base->accept(*this); }
  void visit(ast::AriExpr &expr) override { expr.lhs->accept(*this); expr.rhs->accept(*this); }
  void visit(ast::CmpExpr &expr) override { expr.lhs->accept(*this); expr.rhs->accept(*this); }
  void visit(ast::CallExpr &expr) override { for (auto &arg : expr.argv) arg->accept(*this); }
  void visit(ast::ArrElems &expr) override { for (auto &e : expr.elems) e->accept(*this); }
  void visit(ast::TupElems &expr) override { for (auto &e : expr.elems) e->accept(*this); }
  void visit(ast::LogicalExpr &expr) override {
    expr.lhs->accept(*this);
    expr.rhs->accept(*this);
  }
  void visit(ast::NamedExpr &expr) override {
    for (auto &field : expr.fields) field.value->accept(*this);
  }
  void visit(ast::MatchExpr &expr) override;
  void visit(ast::IfExpr &iexpr) override;
  void visit(ast::ElseClause &eclause) override;

public:
  const sem::SemanticContext &ctx;      // semantic context
  err::ErrReporter           &reporter; // error reporter

  bool has_break = false; // 是否含有 break expression
  // 存储 break 表达式携带的返回值类型
  type::TypePtr type = type::TypeFactory::UNKNOWN_TYPE;
};

} // namespace sem
