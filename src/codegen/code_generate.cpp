#include <print>
#include <ranges>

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
  memalloc.allocArgv((*func)->argv);
}

void
CodeGenerator::emitRet(const ir::IRQuadPtr &code)
{
  if (auto value = code->arg1.value; value && value->type->kind != type::TypeKind::UNIT) {
    memalloc.moveTo(Register::A0, value);
  }
  std::println(out, "  j 1f");
  regalloc.reset(); // No values flow from a return to the next label.
}

void
CodeGenerator::emitAssign(const ir::IRQuadPtr &code)
{
  const auto &dst = code->dst.value;
  if (dst->type->kind != type::TypeKind::UNIT && dst != code->arg1.value) {
    memalloc.moveTo(memalloc.write(dst), code->arg1.value);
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
  memalloc.prepareParam(params);

  std::println(out, "  call {}", code->label);
  if (auto value = code->dst.value; value && value->type->kind != type::TypeKind::UNIT) {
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
