#include <algorithm>
#include <climits>
#include <print>
#include <ranges>
#include <stdexcept>
#include <unordered_set>

#include "mem_alloc.hpp"
#include "type.hpp"

namespace cg {

bool
isRef(const type::TypePtr &type)
{
  return type && type->kind == type::TypeKind::REF;
}

bool
isAggregate(const type::TypePtr &type)
{
  return type && (type->kind == type::TypeKind::ARRAY || type->kind == type::TypeKind::TUPLE);
}

int
layoutAlign(const type::TypePtr &type)
{
  if (type->kind == type::TypeKind::ARRAY) {
    return layoutAlign(type->getElemType());
  }
  if (type->kind == type::TypeKind::TUPLE) {
    int alignment = 1;
    for (int i = 0; i < type->size(); ++i) {
      alignment = std::max(alignment, layoutAlign(type->getElemType(i)));
    }
    return alignment;
  }
  if (type->kind == type::TypeKind::UNIT) {
    return 1;
  }
  return isRef(type) ? REG_SIZE : 4;
}

static int
checkedSize(std::int64_t bytes)
{
  if (bytes < 0 || bytes > INT_MAX) {
    throw std::runtime_error("Aggregate is too large for a stack frame");
  }
  return bytes;
}

// The end offset includes tail padding so the next array element stays aligned.
int
fieldOffset(const type::TypePtr &tuple, int index)
{
  std::int64_t offset = 0;
  for (int i = 0; i < index; ++i) {
    auto field = tuple->getElemType(i);
    offset = alignUp(offset, layoutAlign(field)) + layoutSize(field);
  }
  auto next = index == tuple->size() ? tuple : tuple->getElemType(index);
  return checkedSize(alignUp(offset, layoutAlign(next)));
}

int
layoutSize(const type::TypePtr &type)
{
  if (type->kind == type::TypeKind::ARRAY) {
    return checkedSize(std::int64_t(type->size()) * layoutSize(type->getElemType()));
  }
  if (type->kind == type::TypeKind::TUPLE) {
    return fieldOffset(type, type->size());
  }
  return type->kind == type::TypeKind::UNIT ? 0 : layoutAlign(type);
}

int
getConstantVal(const sym::ValuePtr &val)
{
  CHECK(val->isConst(), "expected a constant");
  const auto &constant = static_cast<const sym::Constant &>(*val);
  return std::visit([](auto value) { return static_cast<int>(value); }, constant.val);
}

void
MemAllocator::plan(const std::vector<ir::IRQuadPtr> &code, const sym::Function &func)
{
  symtab.clear();
  size_t maxArgs = 0;
  // Trace places through projection temps only. A for-loop INDEX defines a local
  // copy, and a LOAD ends the path because its input is already a pointer.
  std::unordered_set<sym::ValuePtr> lvalues;
  for (const auto &quad : code | std::views::reverse) {
    const auto &dst = quad->dst.value;
    if (quad->op == ir::IROp::CALL) {
      maxArgs = std::max(maxArgs, quad->elems.size() + (dst && isAggregate(dst->type)));
    }
    if (quad->op == ir::IROp::ADDR) {
      symtab[quad->arg1.value].addressTaken = true;
      lvalues.insert(quad->arg1.value);
    }
    if (!dst || dst->kind != sym::Value::Kind::TEMP) {
      continue;
    }
    if (quad->op == ir::IROp::ASSIGN) {
      lvalues.insert(dst);
    } else if (!lvalues.contains(dst)) {
      continue;
    } else if (quad->op == ir::IROp::INDEX || quad->op == ir::IROp::DOT) {
      symtab[dst].indirect = true;
      lvalues.insert(quad->arg1.value);
    } else if (quad->op == ir::IROp::LOAD) {
      symtab[dst].indirect = true;
    }
  }
  stackalloc.reset(maxArgs);
  resultSlot = isAggregate(func.type) ? stackalloc.alloc(REG_SIZE, REG_SIZE) : -1;
  allocateRegisters(code, func, symtab, stackalloc);
}

Register
MemAllocator::read(const sym::ValuePtr &val, Register scratch)
{
  if (val->isConst()) {
    std::println(out, "  li {}, {}", scratch, getConstantVal(val));
  } else {
    const auto &symbol = symtab.at(val);
    if (symbol.reg) {
      return *symbol.reg;
    }
    CHECK(!symbol.indirect && !isAggregate(val->type), "expected a scalar source");
    stackalloc.access(out, isRef(val->type) ? "ld" : "lw", scratch, symbol.stackloc);
  }
  return scratch;
}

Register
MemAllocator::destination(const sym::ValuePtr &val) const
{
  return symtab.at(val).reg.value_or(Register::T2);
}

void
MemAllocator::write(const sym::ValuePtr &val, Register src)
{
  const auto &symbol = symtab.at(val);
  CHECK(!symbol.indirect && !isAggregate(val->type), "expected a scalar destination");
  if (!symbol.reg) {
    stackalloc.access(out, isRef(val->type) ? "sd" : "sw", src, symbol.stackloc);
  } else if (*symbol.reg != src) {
    std::println(out, "  mv {}, {}", *symbol.reg, src);
  }
}

void
MemAllocator::moveTo(Register dst, const sym::ValuePtr &val)
{
  if (auto src = read(val, dst); src != dst) {
    std::println(out, "  mv {}, {}", dst, src);
  }
}

bool
MemAllocator::indirect(const sym::ValuePtr &value) const
{
  return symtab.at(value).indirect;
}

void
MemAllocator::load(const sym::ValuePtr &dst)
{
  if (indirect(dst)) {
    stackalloc.access(out, "sd", Register::T1, symtab.at(dst).stackloc);
  } else if (isAggregate(dst->type)) {
    address(Register::T0, dst);
    copy(dst->type);
  } else if (dst->type->kind != type::TypeKind::UNIT) {
    auto reg = destination(dst);
    std::println(out, "  {} {}, 0(t1)", isRef(dst->type) ? "ld" : "lw", reg);
    write(dst, reg);
  }
}

void
MemAllocator::address(Register dst, const sym::ValuePtr &value, int offset)
{
  const auto &symbol = symtab.at(value);
  if (symbol.indirect) {
    CHECK(offset == 0, "unexpected offset on an element address");
    stackalloc.access(out, "ld", dst, symbol.stackloc);
    return;
  }
  CHECK(symbol.stackloc >= 0, "expected a stack slot");
  offset += symbol.stackloc;
  if (fitsImm(offset)) {
    std::println(out, "  addi {}, sp, {}", dst, offset);
  } else {
    std::println(out, "  li t6, {}", offset);
    std::println(out, "  add {}, sp, t6", dst);
  }
}

// t0 and t1 hold the destination and source addresses. Equal-sized typed
// subobjects are either identical or disjoint, so forward copies are safe.
void
MemAllocator::copy(const type::TypePtr &type)
{
  int bytes = layoutSize(type);
  int width = layoutAlign(type);
  const auto loadOp = width == REG_SIZE ? "ld" : "lw";
  const auto storeOp = width == REG_SIZE ? "sd" : "sw";
  if (bytes <= 16) {
    for (int i = 0; i < bytes; i += width) {
      std::println(out, "  {} t6, {}(t1)", loadOp, i);
      std::println(out, "  {} t6, {}(t0)", storeOp, i);
    }
    return;
  }
  std::println(out, "  li t2, {}", bytes);
  std::println(out, "2:");
  std::println(out, "  {} t6, 0(t1)", loadOp);
  std::println(out, "  {} t6, 0(t0)", storeOp);
  std::println(out, "  addi t1, t1, {}", width);
  std::println(out, "  addi t0, t0, {}", width);
  std::println(out, "  addi t2, t2, -{}", width);
  std::println(out, "  bnez t2, 2b");
}

void
MemAllocator::store(const sym::ValuePtr &dst, const sym::ValuePtr &src, int offset)
{
  address(Register::T0, dst, offset);
  storeThrough(src);
}

void
MemAllocator::storeThrough(const sym::ValuePtr &src)
{
  if (isAggregate(src->type)) {
    address(Register::T1, src);
    copy(src->type);
  } else {
    auto reg = read(src, Register::T1);
    std::println(out, "  {} {}, 0(t0)", isRef(src->type) ? "sd" : "sw", reg);
  }
}

// Use the RV64 LP64 indirect return convention for *every* array and tuple,
// even small ones that C normally returns in registers. C wrappers must pass
// an explicit output pointer in a0 for those returns. User arguments follow
// in a1..a7, then on the stack. Copy aggregate inputs from their pointers
// on entry so mutations stay local.
void
MemAllocator::allocArgv(const sym::Function &func)
{
  size_t slot = 0;
  if (isAggregate(func.type)) {
    stackalloc.access(out, "sd", Register::A0, resultSlot);
    ++slot;
  }
  for (const auto &arg : func.argv) {
    if (arg->type->kind == type::TypeKind::UNIT) {
      continue;
    }
    auto src = slot < 8 ? toReg(slot) : Register::T1;
    if (slot >= 8) {
      stackalloc.loadArg(out, src, slot);
    }
    if (isAggregate(arg->type)) {
      address(Register::T0, arg);
      if (src != Register::T1) {
        std::println(out, "  mv t1, {}", src);
      }
      copy(arg->type);
    } else {
      write(arg, src);
    }
    ++slot;
  }
}

void
MemAllocator::prepareParam(const std::vector<ir::Operand> &params, const sym::ValuePtr &result)
{
  size_t slot = 0;
  if (result && isAggregate(result->type)) {
    address(Register::A0, result);
    ++slot;
  }
  for (const auto &[param] : params) {
    if (!param || param->type->kind == type::TypeKind::UNIT) {
      continue;
    }
    auto dst = slot < 8 ? toReg(slot) : Register::T0;
    if (isAggregate(param->type)) {
      address(dst, param);
    } else {
      moveTo(dst, param);
    }
    if (slot >= 8) {
      stackalloc.access(out, "sd", dst, (slot - 8) * REG_SIZE);
    }
    ++slot;
  }
}

void
MemAllocator::returnAggregate(const sym::ValuePtr &value)
{
  stackalloc.access(out, "ld", Register::A0, resultSlot);
  std::println(out, "  mv t0, a0");
  address(Register::T1, value);
  copy(value->type);
}

} // namespace cg
