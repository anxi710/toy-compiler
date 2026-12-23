#include <algorithm>
#include <climits>
#include <print>
#include <ranges>
#include <stdexcept>
#include <unordered_set>

#include "mem_alloc.hpp"
#include "type.hpp"

namespace cg {

bool
isAggregate(const type::TypePtr &type)
{
  return type && (type->kind == type::TypeKind::ARRAY || type->kind == type::TypeKind::TUPLE);
}

// Scalars, including bool, occupy one word. Aggregates concatenate their
// elements recursively, so every field and array stride is word aligned.
int
layoutSize(const type::TypePtr &type)
{
  std::int64_t bytes = 0;
  if (type->kind == type::TypeKind::ARRAY) {
    bytes = std::int64_t(type->size()) * layoutSize(type->getElemType());
  } else if (type->kind == type::TypeKind::TUPLE) {
    for (int i = 0; i < type->size(); ++i) {
      bytes += layoutSize(type->getElemType(i));
    }
  } else if (type->kind != type::TypeKind::UNIT) {
    return 4;
  }
  if (bytes < 0 || bytes > INT_MAX) {
    throw std::runtime_error("Aggregate is too large for a stack frame");
  }
  return bytes;
}

int
getConstantVal(const sym::ValuePtr &val)
{
  CHECK(val->isConst(), "expected a constant");
  const auto &constant = static_cast<const sym::Constant &>(*val);
  return std::visit([](auto value) { return static_cast<int>(value); }, constant.val);
}

void
MemAllocator::plan(const std::vector<ir::IRQuadPtr> &code, const sym::Function &func)
{
  symtab.clear();
  size_t maxArgs = 0;
  // Only access temporaries on the path to an assignment hold addresses.
  // Other ASSIGN targets (e.g. if results) and for-loop elements hold values.
  std::unordered_set<sym::ValuePtr> lvalues;
  for (const auto &quad : code | std::views::reverse) {
    const auto &dst = quad->dst.value;
    if (quad->op == ir::IROp::CALL) {
      maxArgs = std::max(maxArgs, quad->elems.size() + (dst && isAggregate(dst->type)));
    }
    if (!dst || dst->kind != sym::Value::Kind::TEMP) {
      continue;
    }
    if (quad->op == ir::IROp::ASSIGN) {
      lvalues.insert(dst);
    } else if ((quad->op == ir::IROp::INDEX || quad->op == ir::IROp::DOT)
               && lvalues.contains(dst)) {
      symtab[dst].indirect = true;
      lvalues.insert(quad->arg1.value);
    }
  }
  stackalloc.reset(maxArgs);
  resultSlot = isAggregate(func.type) ? stackalloc.alloc(REG_SIZE, REG_SIZE) : -1;
  allocateRegisters(code, func, symtab, stackalloc);
}

Register
MemAllocator::read(const sym::ValuePtr &val, Register scratch)
{
  if (val->isConst()) {
    std::println(out, "  li {}, {}", scratch, getConstantVal(val));
  } else {
    const auto &symbol = symtab.at(val);
    if (symbol.reg) {
      return *symbol.reg;
    }
    CHECK(!symbol.indirect && !isAggregate(val->type), "expected a scalar source");
    stackalloc.access(out, "lw", scratch, symbol.stackloc);
  }
  return scratch;
}

Register
MemAllocator::destination(const sym::ValuePtr &val) const
{
  return symtab.at(val).reg.value_or(Register::T2);
}

void
MemAllocator::write(const sym::ValuePtr &val, Register src)
{
  const auto &symbol = symtab.at(val);
  CHECK(!symbol.indirect && !isAggregate(val->type), "expected a scalar destination");
  if (!symbol.reg) {
    stackalloc.access(out, "sw", src, symbol.stackloc);
  } else if (*symbol.reg != src) {
    std::println(out, "  mv {}, {}", *symbol.reg, src);
  }
}

void
MemAllocator::moveTo(Register dst, const sym::ValuePtr &val)
{
  if (auto src = read(val, dst); src != dst) {
    std::println(out, "  mv {}, {}", dst, src);
  }
}

bool
MemAllocator::indirect(const sym::ValuePtr &value) const
{
  return symtab.at(value).indirect;
}

void
MemAllocator::saveAddress(const sym::ValuePtr &value, Register src)
{
  const auto &symbol = symtab.at(value);
  CHECK(symbol.indirect, "expected an address slot");
  stackalloc.access(out, "sd", src, symbol.stackloc);
}

void
MemAllocator::address(Register dst, const sym::ValuePtr &value, int offset)
{
  const auto &symbol = symtab.at(value);
  if (symbol.indirect) {
    CHECK(offset == 0, "unexpected offset on an element address");
    stackalloc.access(out, "ld", dst, symbol.stackloc);
    return;
  }
  CHECK(isAggregate(value->type), "expected an aggregate");
  offset += symbol.stackloc;
  if (fitsImm(offset)) {
    std::println(out, "  addi {}, sp, {}", dst, offset);
  } else {
    std::println(out, "  li t6, {}", offset);
    std::println(out, "  add {}, sp, t6", dst);
  }
}

// t0 and t1 hold the destination and source addresses. Equal-sized typed
// subobjects are either identical or disjoint, so forward copies are safe.
void
MemAllocator::copy(int bytes)
{
  if (bytes <= 16) {
    for (int i = 0; i < bytes; i += 4) {
      std::println(out, "  lw t6, {}(t1)", i);
      std::println(out, "  sw t6, {}(t0)", i);
    }
    return;
  }
  std::println(out, "  li t2, {}", bytes);
  std::println(out, "2:");
  std::println(out, "  lw t6, 0(t1)");
  std::println(out, "  sw t6, 0(t0)");
  std::println(out, "  addi t1, t1, 4");
  std::println(out, "  addi t0, t0, 4");
  std::println(out, "  addi t2, t2, -4");
  std::println(out, "  bnez t2, 2b");
}

void
MemAllocator::store(const sym::ValuePtr &dst, const sym::ValuePtr &src, int offset)
{
  address(Register::T0, dst, offset);
  if (isAggregate(src->type)) {
    address(Register::T1, src);
    copy(layoutSize(src->type));
  } else {
    auto reg = read(src, Register::T1);
    std::println(out, "  sw {}, 0(t0)", reg);
  }
}

// Use the RV64 LP64 indirect return convention for *every* array and tuple,
// even small ones that C normally returns in registers. C wrappers must pass
// an explicit output pointer in a0 for those returns. User arguments follow
// in a1..a7, then on the stack. Copy aggregate inputs from their pointers
// on entry so mutations stay local.
void
MemAllocator::allocArgv(const sym::Function &func)
{
  size_t slot = 0;
  if (isAggregate(func.type)) {
    stackalloc.access(out, "sd", Register::A0, resultSlot);
    ++slot;
  }
  for (const auto &arg : func.argv) {
    if (arg->type->kind == type::TypeKind::UNIT) {
      continue;
    }
    auto src = slot < 8 ? toReg(slot) : Register::T1;
    if (slot >= 8) {
      stackalloc.loadArg(out, src, slot);
    }
    if (isAggregate(arg->type)) {
      address(Register::T0, arg);
      if (src != Register::T1) {
        std::println(out, "  mv t1, {}", src);
      }
      copy(layoutSize(arg->type));
    } else {
      write(arg, src);
    }
    ++slot;
  }
}

void
MemAllocator::prepareParam(const std::vector<ir::Operand> &params, const sym::ValuePtr &result)
{
  size_t slot = 0;
  if (result && isAggregate(result->type)) {
    address(Register::A0, result);
    ++slot;
  }
  for (const auto &[param] : params) {
    if (!param || param->type->kind == type::TypeKind::UNIT) {
      continue;
    }
    auto dst = slot < 8 ? toReg(slot) : Register::T0;
    if (isAggregate(param->type)) {
      address(dst, param);
    } else {
      moveTo(dst, param);
    }
    if (slot >= 8) {
      stackalloc.access(out, "sd", dst, (slot - 8) * REG_SIZE);
    }
    ++slot;
  }
}

void
MemAllocator::returnAggregate(const sym::ValuePtr &value)
{
  stackalloc.access(out, "ld", Register::A0, resultSlot);
  std::println(out, "  mv t0, a0");
  address(Register::T1, value);
  copy(layoutSize(value->type));
}

} // namespace cg
