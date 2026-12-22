#pragma once

#include <array>
#include <optional>
#include <ostream>

#include "riscv_reg.hpp"

namespace cg {

class StackAllocator;

struct Symbol {
  std::optional<Register> reg;
  int stackloc = -1;
  bool dirty = false;
  bool indirect = false; // A saved element address occupies a doubleword.
};

class RegAllocator {
public:
  RegAllocator(std::ostream &out, StackAllocator &stackalloc)
    : out(out), stackalloc(stackalloc) {}

  void reset();
  Register alloc(Symbol &symbol, std::optional<Register> avoid = {});
  void spill(Register reg);
  void spillCaller();
  void spillAll();

private:
  Register choose(std::optional<Register> avoid);

  std::ostream &out;
  StackAllocator &stackalloc;

  // Assignments copy values, so each register has at most one owner.
  std::array<Symbol *, AVAILABLE_REG_CNT> owners{};
  Register spill_reg = Register::A0;
};

} // namespace cg
