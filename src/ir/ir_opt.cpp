#include <algorithm>
#include <cstdint>
#include <format>
#include <optional>
#include <ranges>
#include <unordered_map>
#include <unordered_set>

#include "ast.hpp"
#include "ir_opt.hpp"
#include "quad_factory.hpp"

namespace ir {
namespace {

using enum IROp;
using sym::ValuePtr;
using type::TypeKind;
using Code = std::vector<IRQuadPtr>;
using Values = std::unordered_set<ValuePtr>;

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
scalar(const ValuePtr &value)
{
  if (!value) {
    return false;
  }
  auto kind = value->type->kind;
  return kind == TypeKind::I32 || kind == TypeKind::BOOL || kind == TypeKind::REF;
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
simplify(const IRQuad &quad)
{
  const auto &lhs = quad.arg1.value;
  const auto &rhs = quad.arg2.value;
  const auto &dst = quad.dst.value;
  auto a = literal(lhs);
  auto b = literal(rhs);

  if (dst->type->kind == TypeKind::BOOL && scalar(lhs) && lhs->type == rhs->type) {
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
      break;
    case MUL:
      if (a == 0 || b == 0) return constant(dst, 0);
      if (a == 1) return rhs;
      if (b == 1) return lhs;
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

bool
propagate(Code &code, const Values &places)
{
  bool changed = false;
  std::unordered_map<ValuePtr, ValuePtr> copies;
  auto substitute = [&](Operand &operand) {
    if (auto it = copies.find(operand.value); it != copies.end()) {
      operand.value = it->second;
      changed = true;
    }
  };
  for (auto &quad : code) {
    auto op = quad->op;
    auto dst = quad->dst.value;
    if (op != ADDR && op != INDEX && op != DOT && !(op == LOAD && places.contains(dst))) {
      substitute(quad->arg1);
    }
    substitute(quad->arg2);
    for (auto &elem : quad->elems) {
      substitute(elem);
    }

    if (op == LABEL || op == GOTO || op == RETURN || conditional(op)) {
      copies.clear();
      if (conditional(op)) {
        auto a = literal(quad->arg1.value);
        auto b = literal(quad->arg2.value);
        if (a && (op != BGE || b)) {
          bool taken = op == BGE ? *a >= *b : (op == BEQZ ? *a == 0 : *a != 0);
          quad = taken ? QuadFactory::makeGoto(quad->label) : nullptr;
          changed = true;
        }
      }
      continue;
    }

    // STORE uses its pointer. Neither STORE nor CALL can mutate a mapping
    // because both sides of every copy exclude address-taken storage.
    if (!dst || op == STORE) {
      continue;
    }
    if (binary(op)) {
      if (auto result = simplify(*quad)) {
        quad = QuadFactory::makeAssign(result, dst);
        changed = true;
      }
    }
    if (places.contains(dst)) {
      continue;
    }
    const auto &src = quad->arg1.value;
    if (quad->op == ASSIGN && dst == src) {
      quad.reset();
      changed = true;
      continue;
    }
    if (!scalar(dst)) {
      continue;
    }
    std::erase_if(copies, [&](const auto &entry) {
      return entry.first == dst || entry.second == dst;
    });
    if (quad->op == ASSIGN && src && src->type == dst->type && !places.contains(src)) {
      copies.emplace(dst, src);
    }
  }
  std::erase(code, nullptr);
  return changed;
}

struct Block {
  size_t first, end;
  std::vector<size_t> successors;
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
      if (!blocks[next].reachable) {
        blocks[next].reachable = true;
        work.push_back(next);
      }
    }
  }
  return blocks;
}

bool
pure(IROp op)
{
  return binary(op) || op == ASSIGN || op == ADDR || op == LOAD
      || op == MAKE_ARR || op == MAKE_TUP;
}

// First solve liveness across back edges. Only the final walk deletes defs
// and skips their inputs. INDEX and DOT always retain their bounds checks.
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
eliminateDeadCode(Code &code, const Values &places)
{
  auto blocks = buildBlocks(code);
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
    if (quad->op == GOTO && i + 1 < code.size() && code[i + 1]->op == LABEL
        && code[i + 1]->label == quad->label) {
      quad.reset();
    } else if (quad->op == GOTO || conditional(quad->op)) {
      targets.insert(quad->label);
    }
  }
  std::erase_if(code, [&](const auto &quad) {
    return !quad || (quad->op == LABEL && !targets.contains(quad->label));
  });
}

} // namespace

void
optimize(ast::Prog &prog)
{
  prog.ircode.clear();
  for (const auto &decl : prog.decls) {
    auto &code = decl->ircode;
    CHECK(!code.empty() && code.front()->op == FUNC, "expected function header");
    for (int iteration = 0; iteration < 10; ++iteration) {
      auto size = code.size();
      auto places = protectedPlaces(code);
      bool changed = propagate(code, places);
      eliminateDeadCode(code, places);
      if (!changed && size == code.size()) {
        break;
      }
    }
    prog.ircode.append_range(code);
  }
}

} // namespace ir
