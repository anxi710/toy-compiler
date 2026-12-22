#pragma once

#include <map>
#include <ostream>
#include <string_view>

#include "riscv_reg.hpp"

namespace cg {

// RV64IM: offsets start at the fixed, 16-byte aligned sp. ra occupies 0..7.
// Callee saves use aligned doublewords. Both i32 and bool spill as aligned words.
class StackAllocator {
public:
  void reset();
  int spill();
  void useCallee(Register reg);

  void enterFunc(std::ostream &out) const;
  void retFunc(std::ostream &out) const;
  void access(std::ostream &out, std::string_view op, Register reg, int offset) const;

private:
  int alloc(int size);
  void spMove(std::ostream &out, int sign) const;

  int usage = REG_SIZE;
  std::map<Register, int> saved;
};

} // namespace cg
