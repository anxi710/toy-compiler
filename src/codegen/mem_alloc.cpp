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
  using enum type::TypeKind;
  return type && (type->kind == ARRAY || type->kind == TUPLE || type->kind == STRUCT || type->kind == ENUM);
}

int
layoutAlign(const type::TypePtr &type)
{
  if (type->kind == type::TypeKind::ARRAY) {
    return layoutAlign(type->getElemType());
  }
  if (isAggregate(type)) {
    int alignment = type->kind == type::TypeKind::ENUM ? 4 : 1;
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

int
payloadOffset(const type::TypePtr &type)
{
  return alignUp(4, layoutAlign(type));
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
  if (type->kind == type::TypeKind::ENUM) {
    int payload = 0;
    for (int i = 0; i < type->size(); ++i) {
      payload = std::max(payload, layoutSize(type->getElemType(i)));
    }
    return checkedSize(alignUp(std::int64_t(payloadOffset(type)) + payload, layoutAlign(type)));
  }
  if (type->kind == type::TypeKind::TUPLE || type->kind == type::TypeKind::STRUCT) {
    return fieldOffset(type, type->size());
  }
  return type->kind == type::TypeKind::UNIT ? 0 : layoutAlign(type);
}

bool
byReference(const type::TypePtr &type)
{
  return isAggregate(type) && layoutSize(type) > 2 * REG_SIZE;
}

// Every supported type has alignment <= XLEN. A pair can straddle a7 and sp.
int
argumentSlots(const sym::ValuePtr &value)
{
  if (!value) {
    return 0;
  }
  int bytes = layoutSize(value->type);
  return bytes > 2 * REG_SIZE ? 1 : (bytes + REG_SIZE - 1) / REG_SIZE;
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
      size_t slots = dst && byReference(dst->type);
      for (const auto &[arg] : quad->elems) {
        slots += argumentSlots(arg);
      }
      maxArgs = std::max(maxArgs, slots);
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
  resultSlot = byReference(func.type) ? stackalloc.alloc(REG_SIZE, REG_SIZE) : -1;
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
MemAllocator::load(const sym::ValuePtr &dst, Register base)
{
  if (indirect(dst)) {
    stackalloc.access(out, "sd", base, symtab.at(dst).stackloc);
  } else if (isAggregate(dst->type)) {
    if (base != Register::T1) {
      std::println(out, "  mv t1, {}", base);
    }
    address(Register::T0, dst);
    copy(dst->type);
  } else if (dst->type->kind != type::TypeKind::UNIT) {
    auto reg = destination(dst);
    std::println(out, "  {} {}, 0({})", isRef(dst->type) ? "ld" : "lw", reg, base);
    write(dst, reg);
  }
}

void
MemAllocator::loadLocal(const sym::ValuePtr &dst, const sym::ValuePtr &base, int offset)
{
  if (indirect(dst) || isAggregate(dst->type)) {
    address(Register::T1, base, offset);
    load(dst);
  } else if (dst->type->kind != type::TypeKind::UNIT) {
    auto reg = destination(dst);
    stackalloc.access(out, isRef(dst->type) ? "ld" : "lw", reg, symtab.at(base).stackloc + offset);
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
  if (!indirect(dst)) {
    int target = symtab.at(dst).stackloc + offset;
    if (!isAggregate(src->type)) {
      auto reg = read(src, Register::T1);
      stackalloc.access(out, isRef(src->type) ? "sd" : "sw", reg, target);
      return;
    }
    int bytes = layoutSize(src->type);
    if (bytes <= 2 * REG_SIZE && !indirect(src)) {
      int source = symtab.at(src).stackloc;
      int width = layoutAlign(src->type);
      for (int i = 0; i < bytes; i += width) {
        stackalloc.access(out, width == REG_SIZE ? "ld" : "lw", Register::T2, source + i);
        stackalloc.access(out, width == REG_SIZE ? "sd" : "sw", Register::T2, target + i);
      }
      return;
    }
  }
  address(Register::T0, dst, offset);
  storeThrough(src);
}

void
MemAllocator::storeThrough(const sym::ValuePtr &src, Register base)
{
  if (isAggregate(src->type)) {
    if (base != Register::T0) {
      std::println(out, "  mv t0, {}", base);
    }
    address(Register::T1, src);
    copy(src->type);
  } else {
    auto reg = read(src, Register::T1);
    std::println(out, "  {} {}, 0({})", isRef(src->type) ? "sd" : "sw", reg, base);
  }
}

// Use a word for a four-byte tail so we never access the next object.
void
MemAllocator::aggregateSlot(const sym::ValuePtr &value, int part, Register reg, bool store)
{
  const auto &home = symtab.at(value);
  CHECK(!home.indirect && home.stackloc >= 0, "expected an aggregate value");
  int offset = part * REG_SIZE;
  bool full = layoutSize(value->type) - offset >= REG_SIZE;
  auto op = store ? (full ? "sd" : "sw") : (full ? "ld" : "lw");
  stackalloc.access(out, op, reg, home.stackloc + offset);
}

void
MemAllocator::allocArgv(const sym::Function &func)
{
  size_t slot = 0;
  if (resultSlot >= 0) {
    stackalloc.access(out, "sd", Register::A0, resultSlot);
    ++slot;
  }
  for (const auto &arg : func.argv) {
    int count = argumentSlots(arg);
    for (int part = 0; part < count; ++part, ++slot) {
      auto home = symtab.at(arg).reg;
      auto src = slot < ARG_REGS ? toReg(slot) : home.value_or(Register::T1);
      if (slot >= ARG_REGS) {
        stackalloc.loadArg(out, src, slot);
      } else {
        // Formals are allocated in ABI order, before any other definitions.
        CHECK(!home || *home == src || isCallee(*home), "incoming argument register conflict");
      }
      if (byReference(arg->type)) {
        address(Register::T0, arg);
        if (src != Register::T1) {
          std::println(out, "  mv t1, {}", src);
        }
        copy(arg->type);
      } else if (isAggregate(arg->type)) {
        aggregateSlot(arg, part, src, true);
      } else {
        write(arg, src);
      }
    }
  }
}

void
MemAllocator::prepareParam(const std::vector<ir::Operand> &params, const sym::ValuePtr &result)
{
  struct Argument {
    Register dst;
    sym::ValuePtr value;
    int part;
    std::optional<Register> src;
  };
  auto emit = [&](const Argument &arg) {
    if (arg.src) {
      std::println(out, "  mv {}, {}", arg.dst, *arg.src);
    } else if (byReference(arg.value->type)) {
      address(arg.dst, arg.value);
    } else if (isAggregate(arg.value->type)) {
      aggregateSlot(arg.value, arg.part, arg.dst, false);
    } else {
      moveTo(arg.dst, arg.value);
    }
  };

  // Finish stack arguments before clobbering any of their register sources.
  std::vector<Argument> pending;
  bool sret = result && byReference(result->type);
  size_t slot = sret;
  for (const auto &[param] : params) {
    int count = argumentSlots(param);
    for (int part = 0; part < count; ++part, ++slot) {
      auto src = param->isConst() ? std::nullopt : symtab.at(param).reg;
      Argument arg{slot < ARG_REGS ? toReg(slot) : Register::T0, param, part, src};
      if (slot >= ARG_REGS) {
        if (!src) {
          emit(arg);
        }
        stackalloc.access(out, "sd", src.value_or(arg.dst), (slot - ARG_REGS) * REG_SIZE);
      } else if (src != arg.dst) {
        pending.push_back(arg);
      }
    }
  }

  // A destination is safe once all reads of its old value are complete.
  // Break cycles with t2, which no argument load or address calculation uses.
  while (!pending.empty()) {
    auto ready = std::ranges::find_if(pending, [&](const Argument &arg) {
      return std::ranges::none_of(pending, [&](const Argument &other) { return other.src == arg.dst; });
    });
    if (ready == pending.end()) {
      auto &src = pending.front().src;
      std::println(out, "  mv t2, {}", *src);
      src = Register::T2;
    } else {
      emit(*ready);
      pending.erase(ready);
    }
  }
  if (sret) {
    address(Register::A0, result);
  }
}

void
MemAllocator::receiveResult(const sym::ValuePtr &result)
{
  if (!result || result->type->kind == type::TypeKind::UNIT || byReference(result->type)) {
    return;
  }
  if (!isAggregate(result->type)) {
    write(result, Register::A0);
    return;
  }
  for (int i = 0; i < argumentSlots(result); ++i) {
    aggregateSlot(result, i, toReg(i), true);
  }
}

void
MemAllocator::returnAggregate(const sym::ValuePtr &value)
{
  if (resultSlot >= 0) {
    stackalloc.access(out, "ld", Register::A0, resultSlot);
    std::println(out, "  mv t0, a0");
    address(Register::T1, value);
    copy(value->type);
  } else {
    for (int i = 0; i < argumentSlots(value); ++i) {
      aggregateSlot(value, i, toReg(i), false);
    }
  }
}

} // namespace cg
