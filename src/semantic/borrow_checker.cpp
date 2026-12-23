#include <unordered_map>
#include <utility>

#include "semantic_checker.hpp"
#include "err_report.hpp"
#include "symbol.hpp"

namespace sem {
namespace {

// Copying a mutable reference, even inside an aggregate, reborrows it exclusively.
type::RefKind
containedRef(const type::TypePtr &type)
{
  if (type::TypeFactory::isArray(type)) {
    return containedRef(type->getElemType());
  }
  if (!type::TypeFactory::isTuple(type)) {
    return type->ref;
  }
  auto result = type::RefKind::NORMAL;
  for (int i = 0; i < type->size(); ++i) {
    auto elem = containedRef(type->getElemType(i));
    if (elem == type::RefKind::MUTABLE) {
      return elem;
    }
    if (elem == type::RefKind::IMMUTABLE) {
      result = elem;
    }
  }
  return result;
}

// Walk typed expressions so each projection knows whether it is read, written,
// or borrowed. Depth zero is the caller. A larger depth ends sooner.
class BorrowChecker : public ast::BaseVisitor {
  enum class Access { READ, WRITE, COPY, SHARED, EXCLUSIVE };
  struct Loan {
    sym::ValuePtr root;
    int end;
    bool exclusive;
  };

  struct Binding {
    int depth;
    int contents;
  };
  err::ErrReporter &reporter;
  const std::string &function;
  std::vector<Loan> loans;
  std::unordered_map<sym::ValuePtr, Binding> locals;
  std::unordered_map<sym::ValuePtr, int> localTargets;
  int origin = 0;
  int depth = 0;
  int destination = 0;
  int loopResult = 0;
  int writeDepth = -1; // An unknown destination cannot safely retain references.
  Access access = Access::READ;
  bool indirect = false;

public:
  BorrowChecker(err::ErrReporter &reporter, const std::string &function)
    : reporter(reporter), function(function) {}

private:
  void leaveScope() {
    std::erase_if(loans, [this](const Loan &loan) { return loan.end == depth; });
    --depth;
  }

  void evaluate(const ast::ExprPtr &expr, int end, Access mode, bool deref = false) {
    auto oldEnd = std::exchange(destination, end);
    auto oldMode = std::exchange(access, mode);
    auto oldIndirect = std::exchange(indirect, deref);
    expr->accept(*this);
    indirect = oldIndirect;
    access = oldMode;
    destination = oldEnd;
  }

  void value(const ast::ExprPtr &expr, int end) {
    switch (containedRef(expr->type.type)) {
      case type::RefKind::NORMAL:
        evaluate(expr, depth, Access::READ);
        break;
      case type::RefKind::IMMUTABLE:
        evaluate(expr, end, Access::COPY);
        break;
      case type::RefKind::MUTABLE:
        if (expr->place == ast::Expr::Place::SHARED) {
          reporter.report(err::SemErrType::BORROW_IMMUTABLE,
            "无法从共享引用中取出可变引用", expr->pos, function);
        }
        evaluate(expr, end, Access::EXCLUSIVE, true);
        break;
    }
  }

  void visit(ast::Variable &var) override {
    auto root = std::static_pointer_cast<sym::Variable>(var.symbol);
    bool exclusive = access == Access::EXCLUSIVE;
    for (const auto &loan : loans) {
      if (loan.root == root && (loan.exclusive || exclusive || access == Access::WRITE)) {
        reporter.report(err::SemErrType::BORROW_CONFLICT,
          std::format("变量 '{}' 的访问与已有借用冲突", root->name), var.pos, root->scopename);
        return;
      }
    }

    auto [local, contents] = root->formal ? Binding{1, 0} : locals.at(root);
    if (access == Access::WRITE) {
      if (!indirect) {
        writeDepth = contents;
      }
      return;
    }
    if (access == Access::READ) {
      return;
    }
    int source = indirect || access == Access::COPY ? contents : local;
    origin = std::max(origin, source);
    if (source > destination) {
      reporter.report(err::SemErrType::DANGLING_REF,
        std::format("变量 '{}' 的引用超出其作用域", root->name), var.pos, root->scopename);
    } else if (access != Access::COPY) {
      loans.emplace_back(root, destination, exclusive);
    }
  }

  void visit(ast::RefExpr &expr) override {
    using Op = ast::RefExpr::Op;
    if (expr.op == Op::DEREF) {
      // A reference stored through a pointer must live as long as its target.
      if (access == Access::WRITE && !indirect && localTargets.contains(expr.operand->symbol)) {
        writeDepth = localTargets.at(expr.operand->symbol);
      }
      evaluate(expr.operand, destination, access, true);
      return;
    }
    if (expr.op == Op::BORROW_MUT && expr.operand->is_var
        && locals.contains(expr.operand->symbol)) {
      localTargets[expr.symbol] = locals.at(expr.operand->symbol).depth;
    }
    evaluate(expr.operand, destination,
      expr.op == Op::BORROW_MUT ? Access::EXCLUSIVE : Access::SHARED);
  }

  void visit(ast::ArrAcc &expr) override {
    expr.base->accept(*this);
    value(expr.idx, depth);
  }
  void visit(ast::TupAcc &expr) override { expr.base->accept(*this); }
  void visit(ast::BracketExpr &expr) override {
    if (expr.expr) {
      (*expr.expr)->accept(*this);
    }
  }

  void visit(ast::AssignExpr &expr) override {
    auto saved = std::exchange(writeDepth, -1);
    evaluate(expr.lval, depth, Access::WRITE);
    value(expr.rval, writeDepth);
    writeDepth = saved;
  }
  void visit(ast::VarDeclStmt &stmt) override {
    auto &binding = locals[stmt.binding] = {depth, depth};
    if (auto init = stmt.rval.value_or(nullptr)) {
      auto saved = std::exchange(origin, 0);
      value(init, depth);
      if (!stmt.mut) {
        // An immutable alias can forward a parameter to the caller.
        if (depth == 1) {
          binding.contents = origin;
        }
        if (localTargets.contains(init->symbol)) {
          localTargets[stmt.binding] = localTargets.at(init->symbol);
        }
      }
      origin = saved;
    }
  }
  void visit(ast::StmtBlockExpr &block) override {
    ++depth;
    for (auto &stmt : block.stmts) {
      stmt->accept(*this);
    }
    leaveScope();
  }
  void visit(ast::ExprStmt &stmt) override {
    value(stmt.expr, stmt.is_last ? destination : depth);
  }
  void visit(ast::RetExpr &expr) override {
    if (expr.retval) {
      value(*expr.retval, 0);
    }
  }
  void visit(ast::BreakExpr &expr) override {
    if (expr.value) {
      value(*expr.value, loopResult);
    }
  }
  void visit(ast::CallExpr &expr) override {
    // Only reference-bearing results can keep an argument borrowed past the call.
    ++depth;
    int end = containedRef(expr.type.type) == type::RefKind::NORMAL ? depth : destination;
    for (auto &arg : expr.argv) {
      value(arg, end);
    }
    leaveScope();
  }
  void visit(ast::ArrElems &expr) override {
    for (auto &elem : expr.elems) {
      value(elem, destination);
    }
  }
  void visit(ast::TupElems &expr) override {
    for (auto &elem : expr.elems) {
      value(elem, destination);
    }
  }
  void visit(ast::UnaryExpr &expr) override {
    value(expr.operand, depth);
  }
  void visit(ast::LogicalExpr &expr) override {
    value(expr.lhs, depth);
    value(expr.rhs, depth);
  }
  void visit(ast::AriExpr &expr) override {
    value(expr.lhs, depth);
    value(expr.rhs, depth);
  }
  void visit(ast::CmpExpr &expr) override {
    value(expr.lhs, depth);
    value(expr.rhs, depth);
  }
  void visit(ast::IfExpr &expr) override {
    value(expr.cond, depth);
    // Branches are exclusive. Keep every escaping loan after the join.
    auto before = loans.size();
    std::vector<Loan> escaped;
    value(expr.body, destination);
    for (auto &clause : expr.elses) {
      escaped.insert(escaped.end(), loans.begin() + before, loans.end());
      loans.resize(before);
      if (clause->cond) {
        value(*clause->cond, depth);
      }
      value(clause->body, destination);
    }
    loans.append_range(escaped);
  }
  void visit(ast::WhileLoopExpr &expr) override {
    value(expr.cond, depth);
    value(expr.body, depth);
  }
  void visit(ast::LoopExpr &expr) override {
    auto saved = std::exchange(loopResult, destination);
    value(expr.body, depth);
    loopResult = saved;
  }
  void visit(ast::ForLoopExpr &expr) override {
    ++depth;
    locals[expr.binding] = {depth, depth};
    value(expr.iterexpr, depth);
    value(expr.body, depth);
    leaveScope();
  }
  void visit(ast::IterableVal &expr) override { value(expr.value, depth); }
  void visit(ast::RangeExpr &expr) override {
    value(expr.start, depth);
    value(expr.end, depth);
  }
};

} // namespace

void
SemanticChecker::checkBorrows(ast::FuncDecl &func)
{
  BorrowChecker checker(reporter, func.header->name);
  func.body->accept(checker);
}

} // namespace sem
