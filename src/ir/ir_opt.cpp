#include <algorithm>
#include <cstdint>
#include <format>
#include <map>
#include <optional>
#include <ranges>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

#include "ast.hpp"
#include "ir_opt.hpp"
#include "quad_factory.hpp"
#include "temp_factory.hpp"

namespace ir {
namespace {

using enum IROp;
using sym::ValuePtr;
using type::TypeKind;
using Code = std::vector<IRQuadPtr>;
using Values = std::unordered_set<ValuePtr>;
using Copies = std::unordered_map<ValuePtr, ValuePtr>;

bool
conditional(IROp op)
{
  return op == BEQZ || op == BNEZ || op == BGE;
}

bool
binary(IROp op)
{
  switch (op) {
    case ADD: case SUB: case MUL: case DIV: case REM:
    case EQ: case NEQ: case GT: case GEQ: case LT: case LEQ:
      return true;
    default:
      return false;
  }
}

bool
scalar(TypeKind kind)
{
  return kind == TypeKind::I32 || kind == TypeKind::BOOL || kind == TypeKind::REF;
}

bool
trackable(const ValuePtr &value, const Values &places)
{
  return value && scalar(value->type->kind) && !places.contains(value);
}

// Access temporaries used as places hold addresses. A for-loop INDEX into
// a local instead copies the element, so its storage is independent.
Values
protectedPlaces(const Code &code)
{
  Values places, assigned;
  for (const auto &quad : code | std::views::reverse) {
    const auto &dst = quad->dst.value;
    if (quad->op == ADDR) {
      places.insert(quad->arg1.value);
    } else if (quad->op == ASSIGN && dst->kind == sym::Value::Kind::TEMP) {
      assigned.insert(dst);
    } else if ((quad->op == INDEX || quad->op == DOT)
               && dst->kind == sym::Value::Kind::TEMP
               && (assigned.contains(dst) || places.contains(dst))) {
      places.insert(dst);
      places.insert(quad->arg1.value);
    }
  }
  return places;
}

std::optional<int32_t>
literal(const ValuePtr &value)
{
  if (!value || !value->isConst()) {
    return std::nullopt;
  }
  const auto &constant = static_cast<const sym::Constant &>(*value);
  return std::visit([](auto v) { return static_cast<int32_t>(v); }, constant.val);
}

ValuePtr
constant(const ValuePtr &dst, auto value)
{
  auto result = std::make_shared<sym::Constant>();
  result->pos = dst->pos;
  result->mut = false;
  result->init = true;
  result->type = dst->type;
  result->val = value;
  ASSERT_MSG((dst->type->kind == TypeKind::BOOL) == std::holds_alternative<bool>(result->val),
             "folded constant type mismatch");
  result->name = std::format("{}", value);
  return result;
}

ValuePtr
simplify(IRQuad &quad)
{
  const auto &lhs = quad.arg1.value;
  const auto &rhs = quad.arg2.value;
  const auto &dst = quad.dst.value;
  auto a = literal(lhs);
  auto b = literal(rhs);

  if (dst->type->kind == TypeKind::BOOL && scalar(lhs->type->kind) && lhs->type == rhs->type) {
    if (lhs == rhs) {
      return constant(dst, quad.op == EQ || quad.op == LEQ || quad.op == GEQ);
    }
    if (a && b) {
      switch (quad.op) {
        case EQ:  return constant(dst, *a == *b);
        case NEQ: return constant(dst, *a != *b);
        case GT:  return constant(dst, *a > *b);
        case GEQ: return constant(dst, *a >= *b);
        case LT:  return constant(dst, *a < *b);
        case LEQ: return constant(dst, *a <= *b);
        default: break;
      }
    }
    return nullptr;
  }

  if (dst->type->kind != TypeKind::I32 || lhs->type != dst->type || rhs->type != dst->type) {
    return nullptr;
  }
  if (a && b) {
    // Widen before / and % so INT32_MIN and -1 cannot overflow.
    uint32_t x = *a, y = *b;
    switch (quad.op) {
      case ADD: return constant(dst, int32_t(x + y));
      case SUB: return constant(dst, int32_t(x - y));
      case MUL: return constant(dst, int32_t(x * y));
      case DIV: return constant(dst, *b == 0 ? -1 : int32_t(int64_t(*a) / *b));
      case REM: return constant(dst, *b == 0 ? *a : int32_t(int64_t(*a) % *b));
      default: break;
    }
  }
  switch (quad.op) {
    case ADD:
      if (a == 0) return rhs;
      if (b == 0) return lhs;
      break;
    case SUB:
      if (lhs == rhs) return constant(dst, 0);
      if (b == 0) return lhs;
      if (b && *b < 0 && *b != INT32_MIN) {
        quad.op = ADD;
        quad.arg2.value = constant(dst, -*b);
      }
      break;
    case MUL:
      if (a == 0 || b == 0) return constant(dst, 0);
      if (a == 1) return rhs;
      if (b == 1) return lhs;
      if (a == 2 || b == 2) {
        quad.op = ADD;
        if (a == 2) quad.arg1.value = rhs;
        else quad.arg2.value = lhs;
      } else if (a == -1 || b == -1) {
        quad.op = SUB;
        if (b == -1) quad.arg2.value = lhs;
        quad.arg1.value = constant(dst, 0);
      }
      break;
    case DIV:
      if (b == 1) return lhs;
      break;
    case REM:
      if (b == 0) return lhs;
      if (a == 0 || b == 1 || b == -1 || lhs == rhs) return constant(dst, 0);
      break;
    default: break;
  }
  return nullptr;
}

// STORE uses its pointer. Neither STORE nor CALL can mutate a mapping
// because both sides of every copy exclude address-taken storage.
void
recordCopy(Copies &copies, const IRQuad &quad, const Values &places)
{
  const auto &dst = quad.dst.value;
  const auto &src = quad.arg1.value;
  if (quad.op == STORE || !trackable(dst, places) || (quad.op == ASSIGN && dst == src)) {
    return;
  }
  std::erase_if(copies, [&](const auto &entry) {
    return entry.first == dst || entry.second == dst;
  });
  if (quad.op == ASSIGN && src && src->type == dst->type && !places.contains(src)) {
    copies.emplace(dst, src);
  }
}

struct Block {
  size_t first, end;
  std::vector<size_t> successors, predecessors;
  bool reachable = false;
  Values liveIn, liveOut;
};

std::vector<Block>
buildBlocks(const Code &code)
{
  std::vector<Block> blocks;
  std::unordered_map<std::string, size_t> labels;
  size_t first = 0;
  for (size_t i = 0; i < code.size(); ++i) {
    auto op = code[i]->op;
    if (op == LABEL) {
      labels.emplace(code[i]->label, blocks.size());
    }
    if (conditional(op) || op == GOTO || op == RETURN
        || i + 1 == code.size() || code[i + 1]->op == LABEL) {
      blocks.push_back({first, i + 1});
      first = i + 1;
    }
  }
  for (size_t i = 0; i < blocks.size(); ++i) {
    auto &block = blocks[i];
    const auto &tail = *code[block.end - 1];
    if (conditional(tail.op) || tail.op == GOTO) {
      block.successors.push_back(labels.at(tail.label));
    }
    if (tail.op != GOTO && tail.op != RETURN && i + 1 < blocks.size()) {
      block.successors.push_back(i + 1);
    }
  }

  std::vector<size_t> work{0};
  blocks.front().reachable = true;
  while (!work.empty()) {
    auto i = work.back();
    work.pop_back();
    for (auto next : blocks[i].successors) {
      blocks[next].predecessors.push_back(i);
      if (!blocks[next].reachable) {
        blocks[next].reachable = true;
        work.push_back(next);
      }
    }
  }
  return blocks;
}

// An absent input is Top. Each visited edge can only remove facts from
// its successor. Record direct copies so this transfer stays monotone.
std::vector<std::optional<Copies>>
availableCopies(const Code &code, const std::vector<Block> &blocks, const Values &places)
{
  std::vector<std::optional<Copies>> inputs(blocks.size());
  inputs.front().emplace();
  std::vector<size_t> work{0};
  while (!work.empty()) {
    auto i = work.back();
    work.pop_back();
    auto out = *inputs[i];
    for (auto k = blocks[i].first; k < blocks[i].end; ++k) {
      recordCopy(out, *code[k], places);
    }
    for (auto next : blocks[i].successors) {
      auto &in = inputs[next];
      if (!in) {
        in = out;
        work.push_back(next);
        continue;
      }
      auto disagrees = [&](const auto &entry) {
        const auto &[dst, src] = entry;
        auto it = out.find(dst);
        if (it == out.end()) return true;
        if (src == it->second) return false;
        return !src->isConst() || literal(src) != literal(it->second);
      };
      if (std::erase_if(*in, disagrees)) {
        work.push_back(next);
      }
    }
  }
  return inputs;
}

// Folded literals can have distinct symbol identities.
using OperandKey = std::pair<ValuePtr, int32_t>;
using Expression = std::tuple<IROp, OperandKey, OperandKey>;
using Expressions = std::map<Expression, ValuePtr>;

void
reuseExpression(Expressions &available, IRQuadPtr &quad, const Values &places)
{
  auto dst = quad->dst.value;
  std::erase_if(available, [&](const auto &entry) {
    const auto &[op, lhs, rhs] = entry.first;
    return lhs.first == dst || rhs.first == dst || entry.second == dst;
  });
  auto op = quad->op;
  const auto &a = quad->arg1.value;
  const auto &b = quad->arg2.value;
  if (!binary(op) || !trackable(a, places) || !trackable(b, places) || a == dst || b == dst) {
    return;
  }
  auto key = [](const ValuePtr &v) -> OperandKey {
    return v->isConst() ? OperandKey{nullptr, *literal(v)} : OperandKey{v, 0};
  };
  auto lhs = key(a), rhs = key(b);
  if ((op == ADD || op == MUL || op == EQ || op == NEQ) && rhs < lhs) {
    std::swap(lhs, rhs);
  }
  auto [it, inserted] = available.emplace(Expression{op, lhs, rhs}, dst);
  if (!inserted) {
    quad = QuadFactory::makeAssign(it->second, dst);
  }
}

bool
propagate(Code &code, const Values &places)
{
  auto blocks = buildBlocks(code);
  auto inputs = availableCopies(code, blocks, places);
  bool changed = false;
  for (size_t i = 0; i < blocks.size(); ++i) {
    if (!inputs[i]) continue;
    auto &copies = *inputs[i];
    Expressions available;
    auto substitute = [&](Operand &operand) {
      while (copies.contains(operand.value)) {
        operand.value = copies.at(operand.value);
        changed = true;
      }
    };
    for (auto k = blocks[i].first; k < blocks[i].end; ++k) {
      auto &quad = code[k];
      auto op = quad->op;
      auto dst = quad->dst.value;
      if (op != ADDR && op != INDEX && op != DOT && !(op == LOAD && places.contains(dst))) {
        substitute(quad->arg1);
      }
      substitute(quad->arg2);
      for (auto &elem : quad->elems) {
        substitute(elem);
      }
      if (op == STORE) {
        substitute(quad->dst);
        continue;
      }
      if (conditional(op)) {
        auto a = literal(quad->arg1.value);
        auto b = literal(quad->arg2.value);
        if (a && (op != BGE || b)) {
          bool taken = op == BGE ? *a >= *b : (op == BEQZ ? *a == 0 : *a != 0);
          quad = taken ? QuadFactory::makeGoto(quad->label) : nullptr;
          changed = true;
        }
        continue;
      }
      if (!trackable(dst, places)) continue;
      if (binary(op)) {
        if (auto result = simplify(*quad)) {
          quad = QuadFactory::makeAssign(result, dst);
        }
      }
      reuseExpression(available, quad, places);
      changed |= op != quad->op;
      if (quad->op == ASSIGN && dst == quad->arg1.value) {
        quad.reset();
        changed = true;
        continue;
      }
      recordCopy(copies, *quad, places);
    }
  }
  std::erase(code, nullptr);
  return changed;
}

bool
pure(IROp op)
{
  return binary(op) || op == ASSIGN || op == ADDR || op == LOAD
      || op == MAKE_ARR || op == MAKE_TUP;
}

// First solve liveness across back edges. Only the final walk deletes defs
// and skips their inputs. Keep INDEX (including its loop proof) and DOT intact.
Values
walkBackward(Code &code, const Block &block, const Values &places, bool eliminate)
{
  auto live = block.liveOut;
  auto use = [&](const ValuePtr &value) {
    if (value && !value->isConst()) {
      live.insert(value);
    }
  };
  for (size_t i = block.end; i > block.first; --i) {
    auto &quad = code[i - 1];
    const auto &dst = quad->dst.value;
    if (quad->op == STORE || (quad->op == ASSIGN && places.contains(dst))) {
      use(dst);
    } else if (dst) {
      if (eliminate && pure(quad->op) && !live.contains(dst) && !places.contains(dst)) {
        quad.reset();
        continue;
      }
      live.erase(dst);
    }
    use(quad->arg1.value);
    use(quad->arg2.value);
    for (const auto &elem : quad->elems) {
      use(elem.value);
    }
  }
  return live;
}

void
solveLiveness(Code &code, std::vector<Block> &blocks, const Values &places)
{
  bool changed;
  do {
    changed = false;
    for (auto &block : blocks | std::views::reverse) {
      if (!block.reachable) {
        continue;
      }
      for (auto next : block.successors) {
        block.liveOut.insert_range(blocks[next].liveIn);
      }
      auto live = walkBackward(code, block, places, false);
      if (live != block.liveIn) {
        block.liveIn = std::move(live);
        changed = true;
      }
    }
  } while (changed);
}

void
eliminateDeadCode(Code &code, const std::vector<Block> &blocks, const Values &places)
{
  for (const auto &block : blocks) {
    if (block.reachable) {
      walkBackward(code, block, places, true);
    } else {
      std::fill(code.begin() + block.first, code.begin() + block.end, nullptr);
    }
  }
  std::erase(code, nullptr);

  std::unordered_set<std::string> targets;
  for (size_t i = 0; i < code.size(); ++i) {
    auto &quad = code[i];
    if (quad->op != GOTO && !conditional(quad->op)) continue;
    // Propagation can leave several labels at the same fallthrough point.
    for (size_t j = i + 1; j < code.size() && code[j]->op == LABEL; ++j) {
      if (code[j]->label == quad->label) {
        quad.reset();
        break;
      }
    }
    if (quad) targets.insert(quad->label);
  }
  std::erase_if(code, [&](const auto &quad) {
    return !quad || (quad->op == LABEL && !targets.contains(quad->label));
  });
}

std::vector<std::vector<bool>>
dominators(const std::vector<Block> &blocks)
{
  auto n = blocks.size();
  std::vector dom(n, std::vector<bool>(n, true));
  dom[0].assign(n, false);
  dom[0][0] = true;
  bool changed;
  do {
    changed = false;
    for (size_t i = 1; i < n; ++i) {
      const auto &preds = blocks[i].predecessors;
      if (preds.empty()) continue;
      auto common = dom[preds.front()];
      for (auto p : preds | std::views::drop(1)) {
        for (size_t j = 0; j < n; ++j) {
          common[j] = common[j] && dom[p][j];
        }
      }
      common[i] = true;
      if (common != dom[i]) {
        dom[i] = std::move(common);
        changed = true;
      }
    }
  } while (changed);
  return dom;
}

// Merge all back edges to the same header, including continue statements.
std::vector<bool>
naturalLoop(const std::vector<Block> &blocks, const std::vector<std::vector<bool>> &dom, size_t h)
{
  std::vector<size_t> work;
  for (auto p : blocks[h].predecessors) {
    if (dom[p][h]) work.push_back(p);
  }
  if (work.empty()) return {};
  std::vector<bool> loop(blocks.size());
  loop[h] = true;
  while (!work.empty()) {
    auto i = work.back();
    work.pop_back();
    if (loop[i]) continue;
    loop[i] = true;
    work.append_range(blocks[i].predecessors);
  }
  return loop;
}

bool
hoistLoop(Code &code, const std::vector<Block> &blocks, const Values &places)
{
  bool backward = false;
  for (size_t i = 0; i < blocks.size(); ++i) {
    for (auto next : blocks[i].successors) backward |= next <= i;
  }
  if (!backward) return false;
  auto dom = dominators(blocks);
  for (size_t h = 1; h < blocks.size(); ++h) {
    auto loop = naturalLoop(blocks, dom, h);
    if (loop.empty()) continue;
    const auto &header = blocks[h];
    ASSERT_MSG(std::ranges::any_of(header.predecessors, [&](auto p) { return !loop[p]; }),
               "loop has no external entry");
    std::unordered_map<ValuePtr, size_t> definitions;
    std::vector<size_t> candidates;
    for (size_t i = 0; i < blocks.size(); ++i) {
      if (!loop[i]) continue;
      for (auto k = blocks[i].first; k < blocks[i].end; ++k) {
        const auto &quad = *code[k];
        const auto &dst = quad.dst.value;
        if (dst && quad.op != STORE) ++definitions[dst];
        if (quad.op == ASSIGN || binary(quad.op)) candidates.push_back(k);
      }
    }

    // Word arithmetic (including divw/remw) cannot trap. Even a zero-trip
    // loop is safe if the old destination is dead on entry to the header.
    Code moved;
    auto invariant = [&](const ValuePtr &v) {
      return trackable(v, places) && !definitions.contains(v);
    };
    for (auto k : candidates) {
      auto &quad = code[k];
      const auto &dst = quad->dst.value;
      if (trackable(dst, places) && definitions.at(dst) == 1 && !header.liveIn.contains(dst)
          && invariant(quad->arg1.value) && (quad->op == ASSIGN || invariant(quad->arg2.value))) {
        definitions.erase(dst);
        moved.push_back(std::move(quad));
      }
    }
    if (moved.empty()) continue;

    const auto &label = code[header.first]->label;
    std::string preheader;
    for (auto p : header.predecessors) {
      if (loop[p]) continue;
      auto &tail = *code[blocks[p].end - 1];
      if ((tail.op == GOTO || conditional(tail.op)) && tail.label == label) {
        if (preheader.empty()) preheader = ".Lpre." + label;
        tail.label = preheader;
      }
    }
    if (!preheader.empty()) moved.insert(moved.begin(), QuadFactory::makeLabel(preheader));
    if (loop[h - 1]) {
      moved.insert(moved.begin(), QuadFactory::makeGoto(label));
    }
    code.insert_range(code.begin() + header.first, moved);
    std::erase(code, nullptr);
    return true; // Rebuild the CFG before moving code from another loop.
  }
  return false;
}

struct Callee {
  const Code &code;
  std::vector<ValuePtr> params;
  bool unit, leaf;
};

// The AST stores the signature, but only IR operands carry the exact
// formal symbols. Unused parameters need no storage or argument move.
std::optional<Callee>
calleeInfo(const ast::FuncDecl &decl)
{
  const auto &code = decl.ircode;
  const auto &header = *decl.header;
  auto kind = header.type.type->kind;
  if ((!scalar(kind) && kind != TypeKind::UNIT)
      || std::ranges::any_of(header.argv, [](const auto &arg) { return !scalar(arg->type.type->kind); })
      || std::ranges::any_of(code, [](const auto &q) { return q->op == ADDR; })) {
    return std::nullopt;
  }

  std::vector<ValuePtr> params(header.argv.size());
  auto bind = [&](const ValuePtr &v) {
    if (!v || v->kind != sym::Value::Kind::LOCAL || !static_cast<const sym::Variable &>(*v).formal) {
      return;
    }
    auto it = std::ranges::find_if(header.argv, [&](const auto &arg) {
      return arg->pos.row == v->pos.row && arg->pos.col == v->pos.col;
    });
    CHECK(it != header.argv.end(), "missing formal parameter");
    params[it - header.argv.begin()] = v;
  };
  bool leaf = code.size() <= 12 && code.back()->op == RETURN;
  for (const auto &q : code) {
    bind(q->arg1.value);
    bind(q->arg2.value);
    bind(q->dst.value);
    for (const auto &elem : q->elems) bind(elem.value);
    if (leaf && q != code.front() && q != code.back()) {
      leaf = (binary(q->op) || q->op == ASSIGN || q->op == LOAD)
          && scalar(q->dst.value->type->kind);
    }
  }
  return Callee{code, std::move(params), kind == TypeKind::UNIT, leaf};
}

void
rewriteCalls(Code &code, const std::unordered_map<std::string, Callee> &callees)
{
  if (std::ranges::none_of(code, [](const auto &q) { return q->op == CALL; })) return;
  const auto &name = code.front()->label;
  bool labeled = code[1]->op == LABEL;
  auto entry = labeled ? code[1]->label : ".Ltail." + name;
  bool loop = false;
  TempFactory temps;
  Code out;
  for (size_t i = 0; i < code.size(); ++i) {
    const auto &call = *code[i];
    if (call.op != CALL || !callees.contains(call.label)) {
      out.push_back(code[i]);
      continue;
    }
    const auto &callee = callees.at(call.label);
    CHECK(call.elems.size() == callee.params.size(), "call arity mismatch");
    bool tail = call.label == name && i + 1 < code.size() && code[i + 1]->op == RETURN
             && (code[i + 1]->arg1.value == call.dst.value
                 || (callee.unit && !code[i + 1]->arg1.value));
    if (!tail && !callee.leaf) {
      out.push_back(code[i]);
      continue;
    }

    Copies locals;
    auto clone = [&](const ValuePtr &v) -> ValuePtr {
      if (!v || v->isConst()) return v;
      auto &temp = locals[v];
      if (!temp) {
        temp = temps.produce(v->pos, v->type);
        temp->name.insert(1, "opt");
      }
      return temp;
    };
    // Snapshot every actual before overwriting any formal (e.g. f(b, a)).
    for (const auto &[j, param] : std::views::enumerate(callee.params)) {
      if (param) out.push_back(QuadFactory::makeAssign(call.elems[j].value, clone(param)));
    }
    if (tail) {
      for (const auto &param : callee.params) {
        if (param) out.push_back(QuadFactory::makeAssign(clone(param), param));
      }
      out.push_back(QuadFactory::makeGoto(entry));
      loop = true;
      ++i; // Consume the return.
    } else {
      for (size_t j = 1; j + 1 < callee.code.size(); ++j) {
        const auto &q = *callee.code[j];
        out.push_back(QuadFactory::makeOperation(q.op, clone(q.arg1.value), clone(q.arg2.value),
                                                clone(q.dst.value)));
      }
      if (!callee.unit) {
        out.push_back(QuadFactory::makeAssign(clone(callee.code.back()->arg1.value), call.dst.value));
      }
    }
  }
  if (loop && !labeled) {
    out.insert(out.begin() + 1, QuadFactory::makeLabel(entry));
  }
  code = std::move(out);
}

} // namespace

void
optimize(ast::Prog &prog)
{
  prog.ircode.clear();
  std::unordered_map<std::string, Callee> callees;
  for (const auto &decl : prog.decls) {
    CHECK(!decl->ircode.empty() && decl->ircode.front()->op == FUNC, "expected function header");
    if (auto info = calleeInfo(static_cast<const ast::FuncDecl &>(*decl))) {
      callees.emplace(decl->ircode.front()->label, std::move(*info));
    }
  }
  for (const auto &decl : prog.decls) {
    rewriteCalls(decl->ircode, callees);
  }
  for (const auto &decl : prog.decls) {
    auto &code = decl->ircode;
    for (;;) {
      auto size = code.size();
      auto places = protectedPlaces(code);
      bool changed = propagate(code, places);
      auto blocks = buildBlocks(code);
      solveLiveness(code, blocks, places);
      eliminateDeadCode(code, blocks, places);
      if (changed || size != code.size()) continue;
      if (!hoistLoop(code, blocks, places)) break;
    }
    prog.ircode.append_range(code);
  }
}

} // namespace ir
