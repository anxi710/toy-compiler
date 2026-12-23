#pragma once

#include <map>
#include <ostream>
#include <string_view>

#include "riscv_reg.hpp"

namespace cg {

constexpr std::int64_t
alignUp(std::int64_t size, int alignment)
{
  return (size + alignment - 1) / alignment * alignment;
}

// The fixed, 16-byte aligned frame starts with outgoing stack arguments.
// ra occupies 0..7 unless an outgoing area precedes it.
// Callee saves use aligned doublewords. Both i32 and bool spill as aligned words.
class StackAllocator {
public:
  void reset(size_t maxArgs);
  int alloc(int size, int alignment = 4);
  void useCallee(Register reg);

  void loadArg(std::ostream &out, Register dst, size_t index) const;
  void enterFunc(std::ostream &out) const;
  void retFunc(std::ostream &out) const;
  void access(std::ostream &out, std::string_view op, Register reg, int offset) const;

private:
  void spMove(std::ostream &out, int sign) const;

  int raOffset = 0;
  int usage = 0;
  std::map<Register, int> saved;
};

} // namespace cg
