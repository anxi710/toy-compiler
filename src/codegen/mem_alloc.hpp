#pragma once

#include <vector>

#include "reg_alloc.hpp"
#include "stack_alloc.hpp"

namespace cg {

bool isRef(const type::TypePtr &type);
bool isAggregate(const type::TypePtr &type);
int layoutAlign(const type::TypePtr &type);
int payloadOffset(const type::TypePtr &type);
int fieldOffset(const type::TypePtr &tuple, int index);
int layoutSize(const type::TypePtr &type);
bool byReference(const type::TypePtr &type);
int argumentSlots(const sym::ValuePtr &value);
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
  void receiveResult(const sym::ValuePtr &result);
  void returnAggregate(const sym::ValuePtr &value);

  void address(Register dst, const sym::ValuePtr &value, int offset = 0);
  void load(const sym::ValuePtr &dst, Register base = Register::T1);
  void loadLocal(const sym::ValuePtr &dst, const sym::ValuePtr &base, int offset);
  void store(const sym::ValuePtr &dst, const sym::ValuePtr &src, int offset = 0);
  void storeThrough(const sym::ValuePtr &src, Register base = Register::T0);
  bool indirect(const sym::ValuePtr &value) const;

private:
  void aggregateSlot(const sym::ValuePtr &value, int part, Register reg, bool store);
  void copy(const type::TypePtr &type);
  std::ostream &out;
  StackAllocator &stackalloc;
  Locations symtab;
  int resultSlot = -1;
};

} // namespace cg
