#pragma once

#include <optional>
#include <unordered_map>

#include "ir_quad.hpp"
#include "riscv_reg.hpp"

namespace cg {

class StackAllocator;

struct Symbol {
  std::optional<Register> reg;
  int stackloc = -1;
  bool addressTaken = false;
  bool indirect = false; // A saved element address occupies a doubleword.
};

using Locations = std::unordered_map<sym::ValuePtr, Symbol>;

void allocateRegisters(const std::vector<ir::IRQuadPtr> &code, const sym::Function &func,
                       Locations &locations, StackAllocator &stack);

} // namespace cg
