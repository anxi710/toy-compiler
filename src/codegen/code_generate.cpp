#include <print>
#include <ranges>
#include <stdexcept>
#include <unordered_set>

#include "ast.hpp"
#include "type.hpp"
#include "panic.hpp"
#include "asm_dbg.hpp"
#include "ir_quad.hpp"
#include "symbol_table.hpp"
#include "code_generate.hpp"

namespace cg {

CodeGenerator::CodeGenerator(std::ostream &output, sym::SymbolTable &symtab)
  : output(output), symtab(symtab) {}

void
CodeGenerator::generate(const ast::Prog &prog)
{
  std::println(output, "  .text");
  std::println(output, "  .align 2\n");

  for (const auto &funcdecl : prog.decls) {
    generateFunc(funcdecl->ircode);
  }
}

void
CodeGenerator::generateFunc(const std::vector<ir::IRQuadPtr> &funccode)
{
  // ASSIGN to an access temporary writes through it. Follow nested accesses
  // backwards so a[i].field keeps the address of the original element.
  std::unordered_set<sym::ValuePtr> lvalues;
  for (const auto &code : funccode | std::views::reverse) {
    if (!code->dst.value || code->dst.value->kind != sym::Value::Kind::TEMP) {
      continue; // An INDEX into a for-loop variable copies the element.
    }
    if (code->op == ir::IROp::ASSIGN) {
      lvalues.insert(code->dst.value);
    } else if ((code->op == ir::IROp::INDEX || code->op == ir::IROp::DOT)
               && lvalues.contains(code->dst.value)) {
      lvalues.insert(code->arg1.value);
    }
  }

  out.str({});
  bool terminated = false;
  for (const auto &code : funccode) {
    if (terminated && code->op != ir::IROp::LABEL) {
      continue;
    }
    terminated = code->op == ir::IROp::RETURN || code->op == ir::IROp::GOTO;
    DBG(out, "  # {}", code->str());

    switch (code->op) {
      case ir::IROp::ADD: case ir::IROp::SUB:
      case ir::IROp::MUL: case ir::IROp::DIV:
      case ir::IROp::EQ:  case ir::IROp::NEQ:
      case ir::IROp::GT:  case ir::IROp::GEQ:
      case ir::IROp::LT:  case ir::IROp::LEQ:
        emitBinary(code);
        break;
      case ir::IROp::MAKE_ARR: case ir::IROp::MAKE_TUP:
        emitMake(code);
        break;
      case ir::IROp::INDEX: case ir::IROp::DOT:
        emitAccess(code, lvalues.contains(code->dst.value));
        break;
      case ir::IROp::ASSIGN: emitAssign(code); break;
      case ir::IROp::GOTO:   emitGoto(code);   break;
      case ir::IROp::BEQZ:   emitBeqz(code);   break;
      case ir::IROp::BNEZ:   emitBnez(code);   break;
      case ir::IROp::BGE:    emitBge(code);    break;
      case ir::IROp::LABEL:  emitLabel(code);  break;
      case ir::IROp::CALL:   emitCall(code);   break;
      case ir::IROp::FUNC:   emitFunc(code);   break;
      case ir::IROp::RETURN: emitRet(code);    break;
      default:
        UNREACHABLE(
          std::format("unsupport ir operator {}", ir::irop2str(code->op))
        );
    }

    DBG(out, "");
  }

  stackalloc.enterFunc(output);
  output << out.view();
  std::println(output, "1:");
  stackalloc.retFunc(output);
}

void
CodeGenerator::emitFunc(const ir::IRQuadPtr &code)
{
  std::println(output, ".global {}", code->label);
  std::println(output, "{}:", code->label);
  stackalloc.reset();
  regalloc.reset();
  memalloc.reset();

  auto func = symtab.lookupFunc(code->label);
  CHECK(func.has_value(), "can't find function symbol");
  returnType = (*func)->type;
  memalloc.allocArgv(**func);
}

void
CodeGenerator::emitRet(const ir::IRQuadPtr &code)
{
  const auto &value = code->arg1.value;
  if (isAggregate(returnType) || (value && isAggregate(value->type))) {
    // An unchecked implicit return must never overrun the caller's buffer.
    if (!value || value->type != returnType) {
      throw std::runtime_error(std::format("Aggregate return type mismatch in {}", code->label));
    }
    memalloc.returnAggregate(value);
  } else if (value && value->type->kind != type::TypeKind::UNIT) {
    memalloc.moveTo(Register::A0, value);
  }
  std::println(out, "  j 1f");
  regalloc.reset(); // No values flow from a return to the next label.
}

void
CodeGenerator::emitAssign(const ir::IRQuadPtr &code)
{
  const auto &dst = code->dst.value;
  const auto &src = code->arg1.value;
  if (dst->type->kind == type::TypeKind::UNIT || dst == src) {
    return;
  }
  if (isAggregate(dst->type) || memalloc.indirect(dst)) {
    memalloc.store(dst, src);
  } else {
    memalloc.moveTo(memalloc.write(dst), src);
  }
}

void
CodeGenerator::emitMake(const ir::IRQuadPtr &code)
{
  // The IR builds each literal in a fresh temporary before assignment.
  int offset = 0;
  for (const auto &elem : code->elems) {
    if (elem.value && elem.value->type->kind != type::TypeKind::UNIT) {
      memalloc.store(code->dst.value, elem.value, offset);
      offset += layoutSize(elem.value->type);
    }
  }
  CHECK(offset == layoutSize(code->dst.value->type), "inconsistent aggregate layout");
}

void
CodeGenerator::emitAccess(const ir::IRQuadPtr &code, bool lvalue)
{
  const auto &base = code->arg1.value;
  const auto &index = code->arg2.value;
  const auto &dst = code->dst.value;
  if (code->op == ir::IROp::INDEX && base->type->size() != 0
      && base->type->getElemType() != dst->type) {
    throw std::runtime_error("Array element type does not match the index result");
  }
  const int size = layoutSize(dst->type);
  memalloc.address(Register::T1, base);
  if (code->op == ir::IROp::INDEX && !index->isConst()) {
    regalloc.spill(Register::T0);
    memalloc.moveTo(Register::T0, index);
    std::println(out, "  li t6, {}", base->type->size());
    std::println(out, "  bltu t0, t6, 3f");
    std::println(out, "  ebreak");
    std::println(out, "3:");
    std::println(out, "  li t6, {}", size);
    std::println(out, "  mul t0, t0, t6");
    std::println(out, "  add t1, t1, t0");
  } else {
    int idx = getConstantVal(index);
    int offset = 0;
    if (idx < 0 || idx >= base->type->size()) {
      std::println(out, "  ebreak");
    } else if (code->op == ir::IROp::DOT) {
      for (int i = 0; i < idx; ++i) {
        offset += layoutSize(base->type->getElemType(i));
      }
    } else {
      offset = idx * size;
    }
    if (offset && fitsImm(offset)) {
      std::println(out, "  addi t1, t1, {}", offset);
    } else if (offset) {
      std::println(out, "  li t6, {}", offset);
      std::println(out, "  add t1, t1, t6");
    }
  }

  if (lvalue) {
    memalloc.saveAddress(dst, Register::T1);
  } else if (isAggregate(dst->type)) {
    memalloc.address(Register::T0, dst);
    memalloc.copy(size);
  } else if (size) {
    std::println(out, "  lw {}, 0(t1)", memalloc.write(dst));
  }
}

// Every edge into a basic block must agree on the locations of live values.
void
CodeGenerator::emitGoto(const ir::IRQuadPtr &code)
{
  regalloc.spillAll();
  std::println(out, "  j {}", code->label);
}

void
CodeGenerator::emitBeqz(const ir::IRQuadPtr &code)
{
  regalloc.spillAll();
  memalloc.moveTo(Register::A0, code->arg1.value);
  std::println(out, "  beq a0, x0, {}", code->label);
}

void
CodeGenerator::emitBnez(const ir::IRQuadPtr &code)
{
  regalloc.spillAll();
  memalloc.moveTo(Register::A0, code->arg1.value);
  std::println(out, "  bne a0, x0, {}", code->label);
}

void
CodeGenerator::emitBge(const ir::IRQuadPtr &code)
{
  regalloc.spillAll();
  memalloc.moveTo(Register::A0, code->arg1.value);
  memalloc.moveTo(Register::A1, code->arg2.value);
  std::println(out, "  bge a0, a1, {}", code->label);
}

void
CodeGenerator::emitLabel(const ir::IRQuadPtr &code)
{
  regalloc.spillAll();
  std::println(out, "{}:", code->label);
}

void
CodeGenerator::emitCall(const ir::IRQuadPtr &code)
{
  auto params = code->elems
    | std::views::transform(&ir::Operand::value)
    | std::ranges::to<std::vector>();
  memalloc.prepareParam(params, code->dst.value);

  std::println(out, "  call {}", code->label);
  const auto &value = code->dst.value;
  if (value && !isAggregate(value->type) && value->type->kind != type::TypeKind::UNIT) {
    auto dst = memalloc.write(value);
    if (dst != Register::A0) {
      std::println(out, "  mv {}, a0", dst);
    }
  }
}

static int
calculateConst(ir::IROp op, const ir::Operand &arg1, const ir::Operand &arg2)
{
  std::int64_t lhs = getConstantVal(arg1.value);
  std::int64_t rhs = getConstantVal(arg2.value);

  switch (op) {
    case ir::IROp::ADD: return lhs  + rhs;
    case ir::IROp::SUB: return lhs  - rhs;
    case ir::IROp::MUL: return lhs  * rhs;
    case ir::IROp::DIV: return rhs == 0 ? -1 : lhs / rhs; // Match RV64IM divw.
    case ir::IROp::EQ:  return static_cast<int>(lhs == rhs);
    case ir::IROp::NEQ: return static_cast<int>(lhs != rhs);
    case ir::IROp::GT:  return static_cast<int>(lhs  > rhs);
    case ir::IROp::GEQ: return static_cast<int>(lhs >= rhs);
    case ir::IROp::LT:  return static_cast<int>(lhs  < rhs);
    case ir::IROp::LEQ: return static_cast<int>(lhs <= rhs);
    default:
      UNREACHABLE(
        std::format("invalid operator {}", ir::irop2str(op))
      );
  }
}

void
CodeGenerator::emitBinary(const ir::IRQuadPtr &code)
{
  bool lhsConst = code->arg1.isConst();
  bool rhsConst = code->arg2.isConst();
  if (lhsConst && rhsConst) {
    auto res = calculateConst(code->op, code->arg1, code->arg2);
    std::println(out, "  li {}, {}", memalloc.write(code->dst.value), res);
    return;
  }

  auto lhs = lhsConst ? Register::T6 : memalloc.read(code->arg1.value);
  auto rhs = rhsConst ? Register::T6 : memalloc.read(code->arg2.value, lhs);
  // Spilling a source for dst is safe because write does not reload its old value.
  auto dst = memalloc.write(code->dst.value);
  if (lhsConst || rhsConst) {
    if (emitImmBinary(code, lhsConst ? rhs : lhs, dst)) {
      return;
    }
    auto literal = lhsConst ? code->arg1.value : code->arg2.value;
    memalloc.moveTo(Register::T6, literal);
  }

  switch (code->op) {
    case ir::IROp::ADD: emitAdd(lhs, rhs, dst); return;
    case ir::IROp::SUB: emitSub(lhs, rhs, dst); return;
    case ir::IROp::MUL: emitMul(lhs, rhs, dst); return;
    case ir::IROp::DIV: emitDiv(lhs, rhs, dst); return;
    case ir::IROp::EQ:  emitEq(lhs, rhs, dst);  return;
    case ir::IROp::NEQ: emitNeq(lhs, rhs, dst); return;
    case ir::IROp::GT:  emitGt(lhs, rhs, dst);  return;
    case ir::IROp::GEQ: emitGeq(lhs, rhs, dst); return;
    case ir::IROp::LT:  emitLt(lhs, rhs, dst);  return;
    case ir::IROp::LEQ: emitLeq(lhs, rhs, dst); return;
    default:
      UNREACHABLE(
        std::format("invalid operator {}", ir::irop2str(code->op))
      );
  }
}

bool
CodeGenerator::emitImmBinary(const ir::IRQuadPtr &code, Register src, Register dst)
{
  using enum ir::IROp;
  bool left = code->arg1.isConst();
  std::int64_t imm = getConstantVal(left ? code->arg1.value : code->arg2.value);
  auto op = code->op;
  if (op == SUB && !left) {
    imm = -imm;
    op = ADD;
  }
  if (!fitsImm(imm)) {
    return false;
  }

  if (op == ADD) {
    std::println(out, "  addiw {}, {}, {}", dst, src, imm);
  } else if (op == EQ || op == NEQ) {
    std::println(out, "  xori {}, {}, {}", dst, src, imm);
    if (op == EQ) {
      std::println(out, "  sltiu {}, {}, 1", dst, dst);
    } else {
      std::println(out, "  sltu {}, x0, {}", dst, dst);
    }
  } else if (left ? (op == GT || op == LEQ) : (op == LT || op == GEQ)) {
    std::println(out, "  slti {}, {}, {}", dst, src, imm);
    if (op == LEQ || op == GEQ) {
      std::println(out, "  xori {}, {}, 1", dst, dst);
    }
  } else {
    return false;
  }
  return true;
}

void
CodeGenerator::emitAdd(Register lhs, Register rhs, Register dst)
{
  std::println(out, "  addw {}, {}, {}", dst, lhs, rhs);
}

void
CodeGenerator::emitSub(Register lhs, Register rhs, Register dst)
{
  std::println(out, "  subw {}, {}, {}", dst, lhs, rhs);
}

void
CodeGenerator::emitMul(Register lhs, Register rhs, Register dst)
{
  std::println(out, "  mulw {}, {}, {}", dst, lhs, rhs);
}

void
CodeGenerator::emitDiv(Register lhs, Register rhs, Register dst)
{
  std::println(out, "  divw {}, {}, {}", dst, lhs, rhs);
}

void
CodeGenerator::emitEq(Register lhs, Register rhs, Register dst)
{
  std::println(out, "  xor {}, {}, {}", dst, lhs, rhs);
  std::println(out, "  sltiu {}, {}, 1", dst, dst);
}

void
CodeGenerator::emitNeq(Register lhs, Register rhs, Register dst)
{
  std::println(out, "  xor {}, {}, {}", dst, lhs, rhs);
  std::println(out, "  sltu {}, x0, {}", dst, dst);
}

void
CodeGenerator::emitGt(Register lhs, Register rhs, Register dst)
{
  std::println(out, "  slt {}, {}, {}", dst, rhs, lhs);
}

void
CodeGenerator::emitGeq(Register lhs, Register rhs, Register dst)
{
  std::println(out, "  slt {}, {}, {}", dst, lhs, rhs);
  std::println(out, "  xori {}, {}, 1", dst, dst);
}

void
CodeGenerator::emitLt(Register lhs, Register rhs, Register dst)
{
  std::println(out, "  slt {}, {}, {}", dst, lhs, rhs);
}

void
CodeGenerator::emitLeq(Register lhs, Register rhs, Register dst)
{
  std::println(out, "  slt {}, {}, {}", dst, rhs, lhs);
  std::println(out, "  xori {}, {}, 1", dst, dst);
}

} // namespace cg
