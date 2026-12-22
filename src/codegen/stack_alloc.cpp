#include <climits>
#include <print>
#include <stdexcept>

#include "stack_alloc.hpp"

namespace cg {

static int
alignUp(int size, int alignment)
{
  return (size + alignment - 1) / alignment * alignment;
}

void
StackAllocator::reset()
{
  usage = REG_SIZE;
  saved.clear();
}

int
StackAllocator::alloc(int size, int alignment)
{
  int offset = alignUp(usage, alignment);
  if (size < 0 || size > INT_MAX - 15 - offset) {
    throw std::runtime_error("Stack frame is too large");
  }
  usage = offset + size;
  return offset;
}

void
StackAllocator::useCallee(Register reg)
{
  if (!saved.contains(reg)) {
    saved[reg] = alloc(REG_SIZE, REG_SIZE);
  }
}

void
StackAllocator::spMove(std::ostream &out, int sign) const
{
  int delta = sign * alignUp(usage, 16);
  if (fitsImm(delta)) {
    std::println(out, "  addi sp, sp, {}", delta);
  } else {
    std::println(out, "  li t6, {}", delta);
    std::println(out, "  add sp, sp, t6");
  }
}

void
StackAllocator::access(std::ostream &out, std::string_view op, Register reg, int offset) const
{
  const int size = (op == "ld" || op == "sd") ? REG_SIZE : 4;
  CHECK(offset >= 0 && offset % size == 0 && offset + size <= usage, "invalid stack slot");
  if (fitsImm(offset)) {
    std::println(out, "  {} {}, {}(sp)", op, reg, offset);
  } else {
    std::println(out, "  li t6, {}", offset);
    std::println(out, "  add t6, sp, t6");
    std::println(out, "  {} {}, 0(t6)", op, reg);
  }
}

void
StackAllocator::enterFunc(std::ostream &out) const
{
  spMove(out, -1);
  std::println(out, "  sd ra, 0(sp)");
  for (auto [reg, offset] : saved) {
    access(out, "sd", reg, offset);
  }
}

void
StackAllocator::retFunc(std::ostream &out) const
{
  for (auto [reg, offset] : saved) {
    access(out, "ld", reg, offset);
  }
  std::println(out, "  ld ra, 0(sp)");
  spMove(out, 1);
  std::println(out, "  ret");
}

} // namespace cg
