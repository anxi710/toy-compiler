#pragma once

#include <unordered_map>
#include <vector>

#include "reg_alloc.hpp"
#include "symbol.hpp"

namespace cg {

bool isAggregate(const type::TypePtr &type);
int layoutSize(const type::TypePtr &type);
int getConstantVal(const sym::ValuePtr &val);

class MemAllocator {
public:
  MemAllocator(std::ostream &out, RegAllocator &regalloc, StackAllocator &stackalloc)
    : out(out), regalloc(regalloc), stackalloc(stackalloc) {}

  void reset() { symtab.clear(); }

  Register read(const sym::ValuePtr &val, std::optional<Register> avoid = {});
  Register write(const sym::ValuePtr &val);
  void moveTo(Register dst, const sym::ValuePtr &val);
  void allocArgv(const sym::Function &func);
  void prepareParam(const std::vector<sym::ValuePtr> &params, const sym::ValuePtr &result);
  void returnAggregate(const sym::ValuePtr &value);

  void address(Register dst, const sym::ValuePtr &value, int offset = 0);
  void saveAddress(const sym::ValuePtr &value, Register src);
  void store(const sym::ValuePtr &dst, const sym::ValuePtr &src, int offset = 0);
  void copy(int bytes);
  bool indirect(const sym::ValuePtr &value) const;

private:
  std::ostream &out;
  RegAllocator &regalloc;
  StackAllocator &stackalloc;
  std::unordered_map<sym::ValuePtr, Symbol> symtab;
  int resultSlot = -1;
};

} // namespace cg
