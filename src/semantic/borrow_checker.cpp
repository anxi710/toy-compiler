#include <unordered_map>
#include <utility>

#include "semantic_checker.hpp"
#include "err_report.hpp"
#include "symbol.hpp"

namespace sem {
namespace {

// The strongest permission carried by a value, including its elements.
type::RefKind
containedRef(const type::TypePtr &type)
{
  if (type::TypeFactory::isArray(type)) {
    return containedRef(type->getElemType());
  }
  if (!type::TypeFactory::isTuple(type) && type->kind != type::TypeKind::STRUCT
      && type->kind != type::TypeKind::ENUM) {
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
    sym::ValuePtr borrower;
  };

  struct Binding {
    int depth;
    int contents;
    bool payload = false;
  };
  SemanticContext &ctx;
  err::ErrReporter &reporter;
  std::unordered_map<sym::ValuePtr, size_t> &uses;
  sym::ValuePtr borrower;
  const ast::Expr *temporaryArg = nullptr;
  const std::string &function;
  type::TypePtr expected;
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
  BorrowChecker(SemanticContext &ctx, err::ErrReporter &reporter, decltype(uses) uses,
                const std::string &function)
    : ctx(ctx), reporter(reporter), uses(uses), function(function),
      expected(ctx.getCurFuncType()) {}

private:
  void leaveScope() {
    std::erase_if(loans, [this](const Loan &loan) { return loan.end == depth; });
    --depth;
  }

  void evaluate(const ast::ExprPtr &expr, int end, Access mode, bool deref = false,
                type::TypePtr target = nullptr) {
    auto oldType = std::exchange(expected, target ? target : expr->type.type);
    auto oldEnd = std::exchange(destination, end);
    auto oldMode = std::exchange(access, mode);
    auto oldIndirect = std::exchange(indirect, deref);
    expr->accept(*this);
    indirect = oldIndirect;
    access = oldMode;
    destination = oldEnd;
    expected = oldType;
  }

  void value(const ast::ExprPtr &expr, int end, type::TypePtr target = nullptr,
             sym::ValuePtr owner = nullptr) {
    // Only the reference produced by this initializer belongs to its binding.
    // Nested expressions (indices, call arguments, etc.) have their own loans.
    auto saved = std::exchange(borrower, owner);
    switch (containedRef(expr->type.type)) {
      case type::RefKind::NORMAL:
        evaluate(expr, depth, Access::READ);
        break;
      case type::RefKind::IMMUTABLE:
        evaluate(expr, end, Access::COPY, false, target);
        break;
      case type::RefKind::MUTABLE:
        if (target && containedRef(target) == type::RefKind::IMMUTABLE) {
          evaluate(expr, end, Access::SHARED, true, target);
          break;
        }
        if (expr->place == ast::Expr::Place::SHARED) {
          reporter.report(err::SemErrType::BORROW_IMMUTABLE,
            "无法从共享引用中取出可变引用", expr->pos, function);
        }
        evaluate(expr, end, Access::EXCLUSIVE, true, target);
        break;
    }
    borrower = saved;
  }

  void visit(ast::Variable &var) override {
    auto root = std::static_pointer_cast<sym::Variable>(var.symbol);
    // A copied or escaping reference leaves a use outstanding. A tracked
    // reborrow consumes its parent's use only when the child loan ends.
    if ((indirect && (access == Access::READ || access == Access::WRITE))
        || temporaryArg == &var) {
      --uses.at(root);
    }
    bool exclusive = access == Access::EXCLUSIVE;
    for (const auto &loan : loans) {
      if (loan.root == root && (loan.exclusive || exclusive || access == Access::WRITE)) {
        reporter.report(err::SemErrType::BORROW_CONFLICT,
          std::format("变量 '{}' 的访问与已有借用冲突", root->name), var.pos, root->scopename);
        return;
      }
    }

    auto [local, contents, payload] = root->formal ? Binding{1, 0} : locals.at(root);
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
    // A reference copied out of a temporary variant can outlive the match.
    if (payload && (indirect || access == Access::COPY) && destination != local - 1) {
      for (size_t i = loans.size(); i > 0; --i) {
        auto loan = loans[i - 1];
        if (loan.end == local - 1) {
          loan.end = destination;
          loans.push_back(loan);
        }
      }
    }
    origin = std::max(origin, source);
    if (source > destination) {
      reporter.report(err::SemErrType::DANGLING_REF,
        std::format("变量 '{}' 的引用超出其作用域", root->name), var.pos, root->scopename);
    } else if (access != Access::COPY) {
      loans.emplace_back(root, destination, exclusive, borrower);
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
    evaluate(expr.base, destination, access, indirect);
    value(expr.idx, depth);
  }
  void visit(ast::TupAcc &expr) override {
    evaluate(expr.base, destination, access, indirect);
  }
  void visit(ast::BracketExpr &expr) override {
    if (expr.expr) {
      (*expr.expr)->accept(*this);
    }
  }

  void visit(ast::AssignExpr &expr) override {
    auto saved = std::exchange(writeDepth, -1);
    evaluate(expr.lval, depth, Access::WRITE);
    value(expr.rval, writeDepth, expr.lval->type.type);
    writeDepth = saved;
  }
  void visit(ast::VarDeclStmt &stmt) override {
    auto &binding = locals[stmt.binding] = {depth, depth};
    if (auto init = stmt.rval.value_or(nullptr)) {
      auto saved = std::exchange(origin, 0);
      const auto &type = stmt.binding->type;
      // Keep unused loans and references to other references lexical.
      bool tracked = uses.contains(stmt.binding) && type->kind == type::TypeKind::REF
        && containedRef(type->getElemType()) == type::RefKind::NORMAL;
      value(init, depth, type, tracked ? stmt.binding : nullptr);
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
      // Retire children before parents, never partway through an outer loan's
      // branch or loop. A later access in the same statement still conflicts.
      for (size_t i = loans.size(); i > 0; --i) {
        const auto &loan = loans[i - 1];
        if (loan.end == depth && loan.borrower && uses.at(loan.borrower) == 0) {
          --uses.at(loan.root);
          loans.erase(loans.begin() + (i - 1));
        }
      }
    }
    leaveScope();
  }
  void visit(ast::ExprStmt &stmt) override {
    bool result = stmt.is_last && !stmt.unreachable;
    value(stmt.expr, result ? destination : depth, result ? expected : nullptr);
  }
  void visit(ast::RetExpr &expr) override {
    if (expr.retval) {
      value(*expr.retval, 0, ctx.getCurFuncType());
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
    const auto &params = ctx.lookupFunc(expr.callee).value()->argv;
    for (size_t i = 0; i < expr.argv.size(); ++i) {
      auto saved = std::exchange(temporaryArg, end == depth ? expr.argv[i].get() : nullptr);
      value(expr.argv[i], end, params[i]->type);
      temporaryArg = saved;
    }
    leaveScope();
  }
  void visit(ast::ArrElems &expr) override {
    for (auto &elem : expr.elems) {
      value(elem, destination, expected->getElemType());
    }
  }
  void visit(ast::NamedExpr &expr) override {
    auto fields = expr.type.type;
    if (expr.tag >= 0) fields = fields->getElemType(expr.tag);
    for (auto &field : expr.fields) {
      value(field.value, destination, fields->getElemType(field.index));
    }
  }
  void visit(ast::MatchExpr &expr) override {
    // Payload copies inherit the source lifetime. The bindings themselves are arm-local.
    ++depth;
    auto saved = std::exchange(origin, 0);
    value(expr.scrutinee, depth);
    int contents = std::exchange(origin, saved);
    auto before = loans.size();
    std::vector<Loan> escaped;
    for (auto &arm : expr.arms) {
      ++depth;
      for (auto &binding : arm.bindings) {
        if (binding.symbol) locals[binding.symbol] = {depth, binding.mut ? depth : contents, true};
      }
      value(arm.body, destination, expected);
      leaveScope();
      escaped.insert(escaped.end(), loans.begin() + before, loans.end());
      loans.resize(before);
    }
    loans.append_range(escaped);
    leaveScope();
  }
  void visit(ast::TupElems &expr) override {
    for (size_t i = 0; i < expr.elems.size(); ++i) {
      value(expr.elems[i], destination, expected->getElemType(i));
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
    value(expr.body, destination, expected);
    for (auto &clause : expr.elses) {
      escaped.insert(escaped.end(), loans.begin() + before, loans.end());
      loans.resize(before);
      if (clause->cond) {
        value(*clause->cond, depth);
      }
      value(clause->body, destination, expected);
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
  BorrowChecker checker(ctx, reporter, uses, func.header->name);
  func.body->accept(checker);
}

} // namespace sem
