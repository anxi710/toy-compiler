#include <climits>
#include <print>
#include <ranges>
#include <stdexcept>

#include "mem_alloc.hpp"
#include "type.hpp"
#include "stack_alloc.hpp"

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

Register
MemAllocator::read(const sym::ValuePtr &val, std::optional<Register> avoid)
{
  auto &symbol = symtab.at(val);
  if (!symbol.reg) {
    CHECK(symbol.stackloc >= 0, "missing spill slot");
    Register reg = regalloc.alloc(symbol, avoid);
    stackalloc.access(out, "lw", reg, symbol.stackloc);
  }
  return *symbol.reg;
}

Register
MemAllocator::write(const sym::ValuePtr &val)
{
  CHECK(!val->isConst(), "cannot assign to a constant");
  auto &symbol = symtab[val];
  symbol.dirty = true;
  return symbol.reg ? *symbol.reg : regalloc.alloc(symbol);
}

void
MemAllocator::moveTo(Register dst, const sym::ValuePtr &val)
{
  if (val->isConst()) {
    std::println(out, "  li {}, {}", dst, getConstantVal(val));
    return;
  }

  const auto &symbol = symtab.at(val);
  if (!symbol.reg) {
    CHECK(symbol.stackloc >= 0, "missing spill slot");
    stackalloc.access(out, "lw", dst, symbol.stackloc);
  } else if (*symbol.reg != dst) {
    std::println(out, "  mv {}, {}", dst, *symbol.reg);
  }
}

bool
MemAllocator::indirect(const sym::ValuePtr &value) const
{
  auto it = symtab.find(value);
  return it != symtab.end() && it->second.indirect;
}

void
MemAllocator::saveAddress(const sym::ValuePtr &value, Register src)
{
  auto &symbol = symtab[value];
  symbol.indirect = true;
  symbol.stackloc = stackalloc.alloc(REG_SIZE, REG_SIZE);
  stackalloc.access(out, "sd", src, symbol.stackloc);
}

void
MemAllocator::address(Register dst, const sym::ValuePtr &value, int offset)
{
  regalloc.spill(dst);
  auto &symbol = symtab[value];
  if (symbol.indirect) {
    CHECK(offset == 0, "unexpected offset on an element address");
    stackalloc.access(out, "ld", dst, symbol.stackloc);
    return;
  }
  if (symbol.stackloc < 0) {
    symbol.stackloc = stackalloc.alloc(layoutSize(value->type));
  }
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
  regalloc.spill(Register::T2);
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
    moveTo(Register::T6, src);
    std::println(out, "  sw t6, 0(t0)");
  }
}

// Private ABI: a0..a7 carry scalar values or addresses of aggregate inputs.
// Copy inputs here so mutations stay local. t3 passes the caller's result
// buffer separately to preserve all eight argument registers.
void
MemAllocator::allocArgv(const sym::Function &func)
{
  CHECK(func.argv.size() <= 8, "argument > 8");
  if (isAggregate(func.type)) {
    resultSlot = stackalloc.alloc(REG_SIZE, REG_SIZE);
    stackalloc.access(out, "sd", Register::T3, resultSlot);
  }
  for (const auto &[idx, arg] : std::views::enumerate(func.argv)) {
    if (arg->type->kind == type::TypeKind::UNIT) {
      continue;
    }
    auto src = toReg(idx);
    if (isAggregate(arg->type)) {
      address(Register::T0, arg);
      std::println(out, "  mv t1, {}", src);
      copy(layoutSize(arg->type));
    } else if (auto dst = write(arg); dst != src) {
      std::println(out, "  mv {}, {}", dst, src);
    }
  }
}

void
MemAllocator::prepareParam(const std::vector<sym::ValuePtr> &params, const sym::ValuePtr &result)
{
  CHECK(params.size() <= 8, "parameter > 8");
  regalloc.spillCaller();
  for (const auto &[idx, param] : std::views::enumerate(params)) {
    if (!param || param->type->kind == type::TypeKind::UNIT) {
      continue;
    }
    if (isAggregate(param->type)) {
      address(toReg(idx), param);
    } else {
      moveTo(toReg(idx), param);
    }
  }
  if (result && isAggregate(result->type)) {
    address(Register::T3, result);
  }
}

void
MemAllocator::returnAggregate(const sym::ValuePtr &value)
{
  stackalloc.access(out, "ld", Register::T0, resultSlot);
  address(Register::T1, value);
  copy(layoutSize(value->type));
}

} // namespace cg
