#pragma once

#include <vector>

#include "reg_alloc.hpp"
#include "stack_alloc.hpp"

namespace cg {

bool isAggregate(const type::TypePtr &type);
int layoutSize(const type::TypePtr &type);
int getConstantVal(const sym::ValuePtr &val);

class MemAllocator {
public:
  MemAllocator(std::ostream &out, StackAllocator &stackalloc)
    : out(out), stackalloc(stackalloc) {}

  void plan(const std::vector<ir::IRQuadPtr> &code, const sym::Function &func);

  Register read(const sym::ValuePtr &val, Register scratch);
  Register destination(const sym::ValuePtr &val) const;
  void write(const sym::ValuePtr &val, Register src);
  void moveTo(Register dst, const sym::ValuePtr &val);
  void allocArgv(const sym::Function &func);
  void prepareParam(const std::vector<ir::Operand> &params, const sym::ValuePtr &result);
  void returnAggregate(const sym::ValuePtr &value);

  void address(Register dst, const sym::ValuePtr &value, int offset = 0);
  void saveAddress(const sym::ValuePtr &value, Register src);
  void store(const sym::ValuePtr &dst, const sym::ValuePtr &src, int offset = 0);
  void copy(int bytes);
  bool indirect(const sym::ValuePtr &value) const;

private:
  std::ostream &out;
  StackAllocator &stackalloc;
  Locations symtab;
  int resultSlot = -1;
};

} // namespace cg
