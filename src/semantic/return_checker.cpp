#include "return_checker.hpp"

namespace sem {

void
ReturnChecker::visit(ast::StmtBlockExpr &sbexpr)
{
  for (const auto &stmt : sbexpr.stmts) {
    stmt->unreachable = has_ret || jumps;
    if (!stmt->unreachable) {
      stmt->accept(*this);
    }
  }
}

void
ReturnChecker::visit(ast::VarDeclStmt &vdstmt)
{
  if (vdstmt.rval.has_value()) {
    vdstmt.rval.value()->accept(*this);
  }
}

void
ReturnChecker::visit(ast::ExprStmt &estmt)
{
  estmt.expr->accept(*this);
}

void
ReturnChecker::visit(ast::RetExpr &rexpr)
{
  if (rexpr.retval) (*rexpr.retval)->accept(*this);
  if (!jumps) has_ret = true;
}

void
ReturnChecker::visit(ast::BreakExpr &bexpr)
{
  if (bexpr.value.has_value()) {
    bexpr.value.value()->accept(*this);
  }
  jumps = true;
  may_break = true;
}

void
ReturnChecker::visit(ast::AssignExpr &aexpr)
{
  aexpr.rval->accept(*this);
}

void
ReturnChecker::visit(ast::BracketExpr &bexpr)
{
  if (bexpr.expr.has_value()) {
    bexpr.expr.value()->accept(*this);
  }
}

void
ReturnChecker::visit(ast::MatchExpr &expr)
{
  expr.scrutinee->accept(*this);
  if (stops()) return;
  bool allStop = true;
  has_ret = true;
  for (auto &arm : expr.arms) {
    ReturnChecker branch;
    arm.body->accept(branch);
    may_break |= branch.may_break;
    has_ret &= branch.has_ret;
    allStop &= branch.stops();
  }
  jumps = allStop && !has_ret;
}

void
ReturnChecker::visit(ast::IfExpr &iexpr)
{
  bool exhaustive = !iexpr.elses.empty() && !iexpr.elses.back()->cond.has_value();
  ReturnChecker first;
  iexpr.body->accept(first);
  may_break |= first.may_break;
  has_ret = exhaustive && first.has_ret;
  bool stops = exhaustive && (first.has_ret || first.jumps);
  for (const auto &clause : iexpr.elses) {
    ReturnChecker branch;
    clause->accept(branch);
    may_break |= branch.may_break;
    has_ret &= branch.has_ret;
    stops &= branch.has_ret || branch.jumps;
  }
  jumps = stops && !has_ret;
}

void
ReturnChecker::visit(ast::ElseClause &eclause)
{
  eclause.body->accept(*this);
}

void
ReturnChecker::visit(ast::WhileLoopExpr &wlexpr)
{
  // 认为 while 表达式可能不会执行
  has_ret = false;
}

void
ReturnChecker::visit(ast::ForLoopExpr &flexpr)
{
  // 认为 for 表达式可能不会执行
  has_ret = false;
}

void
ReturnChecker::visit(ast::LoopExpr &lexpr)
{
  // 认为 loop 表达式一定会执行
  has_ret = lexpr.body->has_ret;
}

} // namespace sem
