#include "reg_alloc.hpp"
#include "stack_alloc.hpp"

namespace cg {

void
RegAllocator::reset()
{
  for (auto &owner : owners) {
    if (owner) {
      owner->reg.reset();
      owner->dirty = false;
      owner = nullptr;
    }
  }
  spill_reg = Register::A0;
}

Register
RegAllocator::choose(std::optional<Register> avoid)
{
  for (int i = 0; i < AVAILABLE_REG_CNT; ++i) {
    if (!owners[i] && toReg(i) != Register::T6) {
      return toReg(i);
    }
  }

  // Loading the second operand must leave the first operand intact.
  while (spill_reg == Register::T6 || spill_reg == avoid) {
    spill_reg = toReg((toIndex(spill_reg) + 1) % AVAILABLE_REG_CNT);
  }
  Register reg = spill_reg;
  spill_reg = toReg((toIndex(reg) + 1) % AVAILABLE_REG_CNT);
  spill(reg);
  return reg;
}

Register
RegAllocator::alloc(Symbol &symbol, std::optional<Register> avoid)
{
  Register reg = choose(avoid);
  if (isCallee(reg)) {
    stackalloc.useCallee(reg);
  }
  owners[toIndex(reg)] = &symbol;
  symbol.reg = reg;
  return reg;
}

void
RegAllocator::spill(Register reg)
{
  auto &owner = owners[toIndex(reg)];
  if (!owner) {
    return;
  }
  if (owner->stackloc < 0) {
    owner->stackloc = stackalloc.alloc(4);
  }
  if (owner->dirty) {
    stackalloc.access(out, "sw", reg, owner->stackloc);
    owner->dirty = false;
  }
  owner->reg.reset();
  owner = nullptr;
}

void
RegAllocator::spillCaller()
{
  for (auto reg : CALLER_SAVED_REGS) {
    spill(reg);
  }
}

void
RegAllocator::spillAll()
{
  spillCaller();
  for (auto reg : CALLEE_SAVED_REGS) {
    spill(reg);
  }
}

} // namespace cg
