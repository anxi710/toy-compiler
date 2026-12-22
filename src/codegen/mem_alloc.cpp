#include <print>
#include <ranges>

#include "mem_alloc.hpp"
#include "stack_alloc.hpp"

namespace cg {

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
  auto &symbol = symtab.at(val->str());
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
  auto &symbol = symtab[val->str()];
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

  const auto &symbol = symtab.at(val->str());
  if (!symbol.reg) {
    CHECK(symbol.stackloc >= 0, "missing spill slot");
    stackalloc.access(out, "lw", dst, symbol.stackloc);
  } else if (*symbol.reg != dst) {
    std::println(out, "  mv {}, {}", dst, *symbol.reg);
  }
}

void
MemAllocator::allocArgv(const std::vector<sym::ValuePtr> &argv)
{
  CHECK(argv.size() <= 8, "argument > 8");
  for (const auto &[idx, arg] : std::views::enumerate(argv)) {
    CHECK(write(arg) == toReg(idx), "argument register error");
  }
}

void
MemAllocator::prepareParam(const std::vector<sym::ValuePtr> &params)
{
  CHECK(params.size() <= 8, "parameter > 8");
  regalloc.spillCaller();
  for (const auto &[idx, param] : std::views::enumerate(params)) {
    moveTo(toReg(idx), param);
  }
}

} // namespace cg
