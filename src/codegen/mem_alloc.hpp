#pragma once

#include <unordered_map>
#include <vector>

#include "reg_alloc.hpp"
#include "symbol.hpp"

namespace cg {

int getConstantVal(const sym::ValuePtr &val);

class MemAllocator {
public:
  MemAllocator(std::ostream &out, RegAllocator &regalloc, StackAllocator &stackalloc)
    : out(out), regalloc(regalloc), stackalloc(stackalloc) {}

  void reset() { symtab.clear(); }

  Register read(const sym::ValuePtr &val, std::optional<Register> avoid = {});
  Register write(const sym::ValuePtr &val);
  void moveTo(Register dst, const sym::ValuePtr &val);
  void allocArgv(const std::vector<sym::ValuePtr> &argv);
  void prepareParam(const std::vector<sym::ValuePtr> &params);

private:
  std::ostream &out;
  RegAllocator &regalloc;
  StackAllocator &stackalloc;
  std::unordered_map<std::string, Symbol> symtab;
};

} // namespace cg
