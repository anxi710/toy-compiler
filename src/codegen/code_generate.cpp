#include <bit>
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

// The load overwrites its address register, so the old address cannot escape.
static bool
foldStackLoad(std::string_view address, std::string &load)
{
  if (!address.starts_with("  addi ") || !(load.starts_with("  lw ") || load.starts_with("  ld "))) {
    return false;
  }
  auto comma = address.find(", sp, ");
  if (comma == std::string_view::npos) {
    return false;
  }
  auto reg = address.substr(7, comma - 7);
  if (reg == "sp" || std::string_view(load).substr(5) != std::format("{}, 0({})", reg, reg)) {
    return false;
  }
  // The emitter already checked that the addi offset fits a signed 12-bit field.
  load = std::format("{}{}, {}(sp)", load.substr(0, 5), reg, address.substr(comma + 6));
  return true;
}

static void
printFunction(std::ostream &output, std::string_view body)
{
  std::vector<std::string> lines;
  for (auto line : body | std::views::split('\n')) {
    if (!line.empty()) {
      lines.emplace_back(line.begin(), line.end());
    }
  }
  std::unordered_set<std::string_view> targets, following;
  std::string *next = nullptr;
  for (auto &text : lines | std::views::reverse) {
    std::string_view line = text;
    if (line.starts_with("  #")) {
      continue;
    }
    if (line.ends_with(':')) {
      following.insert(line.substr(0, line.size() - 1));
      next = nullptr;
      continue;
    }
    if (next && foldStackLoad(line, *next)) {
      text.clear();
      continue;
    }
    if (line.starts_with("  j ") || line.starts_with("  b") || line.starts_with(".global ")) {
      auto target = line.substr(line.rfind(' ') + 1);
      if (target == "1f" || target == "2b" || target == "3f") {
        target.remove_suffix(1);
      }
      if (line.starts_with("  j ") && following.contains(target)) {
        text.clear();
        continue;
      }
      targets.insert(target);
    }
    following.clear();
    next = &text;
  }

  std::string_view lastDst, lastSrc;
  for (std::string_view line : lines) {
    if (line.empty() || (line.ends_with(':') && !line.starts_with("  #")
                         && !targets.contains(line.substr(0, line.size() - 1)))) {
      continue;
    }
    if (line.starts_with("  mv ")) {
      auto comma = line.find(',');
      auto dst = line.substr(5, comma - 5);
      auto src = line.substr(comma + 2);
      if (dst == src || (dst == lastDst && src == lastSrc) || (dst == lastSrc && src == lastDst)) {
        continue;
      }
      lastDst = dst;
      lastSrc = src;
    } else if (!line.starts_with("  #")) {
      lastDst = lastSrc = {};
    }
    std::println(output, "{}", line);
  }
}

void
CodeGenerator::generate(const ast::Prog &prog)
{
  std::println(output, "  .text");
  std::println(output, "  .align 2\n");

  for (const auto &funcdecl : prog.decls) {
    generateFunc(funcdecl->ircode);
    printFunction(output, out.view());
    out.str({});
  }
}

void
CodeGenerator::generateFunc(const std::vector<ir::IRQuadPtr> &funccode)
{
  // Analysis and emission must see exactly the same instruction stream.
  std::vector<ir::IRQuadPtr> quads;
  bool terminated = false;
  for (const auto &code : funccode) {
    if (terminated && code->op != ir::IROp::LABEL) {
      continue;
    }
    quads.push_back(code);
    terminated = code->op == ir::IROp::RETURN || code->op == ir::IROp::GOTO;
  }

  CHECK(!quads.empty() && quads.front()->op == ir::IROp::FUNC, "expected function header");
  auto func = symtab.lookupFunc(quads.front()->label);
  CHECK(func.has_value(), "can't find function symbol");
  returnType = (*func)->type;
  memalloc.plan(quads, **func);

  for (const auto &code : quads) {
    DBG(out, "  # IR {}", code->str());

    switch (code->op) {
      case ir::IROp::ADD: case ir::IROp::SUB:
      case ir::IROp::MUL: case ir::IROp::DIV: case ir::IROp::REM:
      case ir::IROp::EQ:  case ir::IROp::NEQ:
      case ir::IROp::GT:  case ir::IROp::GEQ:
      case ir::IROp::LT:  case ir::IROp::LEQ: {
        auto dst = memalloc.destination(code->dst.value);
        emitBinary(code, dst);
        memalloc.write(code->dst.value, dst);
        break;
      }
      case ir::IROp::MAKE_ARR: case ir::IROp::MAKE_TUP:
        emitMake(code);
        break;
      case ir::IROp::INDEX: case ir::IROp::DOT:
        emitAccess(code);
        break;
      case ir::IROp::ADDR:
        if (code->arg1.value->type->kind != type::TypeKind::UNIT) {
          auto dst = memalloc.destination(code->dst.value);
          memalloc.address(dst, code->arg1.value);
          memalloc.write(code->dst.value, dst);
        }
        break;
      case ir::IROp::LOAD:
        if (code->dst.value->type->kind != type::TypeKind::UNIT) {
          memalloc.load(code->dst.value, memalloc.read(code->arg1.value, Register::T1));
        }
        break;
      case ir::IROp::STORE:
        if (code->arg1.value && code->arg1.value->type->kind != type::TypeKind::UNIT) {
          memalloc.storeThrough(code->arg1.value, memalloc.read(code->dst.value, Register::T0));
        }
        break;
      case ir::IROp::ASSIGN: emitAssign(code); break;
      case ir::IROp::GOTO:   emitGoto(code);   break;
      case ir::IROp::BEQZ:   emitBeqz(code);   break;
      case ir::IROp::BNEZ:   emitBnez(code);   break;
      case ir::IROp::BGE:    emitBge(code);    break;
      case ir::IROp::LABEL:  emitLabel(code);  break;
      case ir::IROp::CALL:   emitCall(code);   break;
      case ir::IROp::FUNC:
        std::println(out, ".global {}", code->label);
        std::println(out, "{}:", code->label);
        stackalloc.enterFunc(out);
        memalloc.allocArgv(**func);
        break;
      case ir::IROp::RETURN: emitRet(code);    break;
      default:
        UNREACHABLE(
          std::format("unsupport ir operator {}", ir::irop2str(code->op))
        );
    }
  }

  std::println(out, "1:");
  stackalloc.retFunc(out);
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
    auto reg = memalloc.read(src, memalloc.destination(dst));
    memalloc.write(dst, reg);
  }
}

void
CodeGenerator::emitMake(const ir::IRQuadPtr &code)
{
  const auto &type = code->dst.value->type;
  if (type->kind == type::TypeKind::ENUM) {
    memalloc.store(code->dst.value, code->elems[0].value);
    if (code->elems.size() > 1) {
      memalloc.store(code->dst.value, code->elems[1].value, payloadOffset(type));
    }
    return;
  }
  // The IR builds each literal in a fresh temporary before assignment.
  int offset = 0;
  for (const auto &elem : code->elems) {
    if (elem.value && elem.value->type->kind != type::TypeKind::UNIT) {
      offset = alignUp(offset, layoutAlign(elem.value->type));
      memalloc.store(code->dst.value, elem.value, offset);
      offset += layoutSize(elem.value->type);
    }
  }
  CHECK(alignUp(offset, layoutAlign(type)) == layoutSize(type), "inconsistent aggregate layout");
}

void
CodeGenerator::emitAccess(const ir::IRQuadPtr &code)
{
  const auto &base = code->arg1.value;
  const auto &index = code->arg2.value;
  const auto &dst = code->dst.value;
  if (code->op == ir::IROp::INDEX && base->type->size() != 0
      && base->type->getElemType() != dst->type) {
    throw std::runtime_error("Array element type does not match the index result");
  }
  const int size = layoutSize(dst->type);
  if (code->op == ir::IROp::INDEX && !index->isConst()) {
    memalloc.address(Register::T1, base);
    memalloc.moveTo(Register::T0, index);
    if (!code->unchecked) {
      std::println(out, "  li t6, {}", base->type->size());
      std::println(out, "  bltu t0, t6, 3f");
      std::println(out, "  ebreak");
      std::println(out, "3:");
    }
    std::println(out, "  li t6, {}", size);
    std::println(out, "  mul t0, t0, t6");
    std::println(out, "  add t1, t1, t0");
  } else {
    int idx = getConstantVal(index);
    int offset = 0;
    if (base->type->kind == type::TypeKind::ENUM) {
      offset = idx == 0 ? 0 : payloadOffset(base->type);
    } else if (idx < 0 || idx >= base->type->size()) {
      std::println(out, "  ebreak");
      return;
    } else if (code->op == ir::IROp::DOT) {
      offset = fieldOffset(base->type, idx);
    } else {
      offset = idx * size;
    }
    if (!memalloc.indirect(base)) {
      memalloc.loadLocal(dst, base, offset);
      return;
    }
    memalloc.address(Register::T1, base);
    if (offset && fitsImm(offset)) {
      std::println(out, "  addi t1, t1, {}", offset);
    } else if (offset) {
      std::println(out, "  li t6, {}", offset);
      std::println(out, "  add t1, t1, t6");
    }
  }

  memalloc.load(dst);
}

void
CodeGenerator::emitGoto(const ir::IRQuadPtr &code)
{
  std::println(out, "  j {}", code->label);
}

void
CodeGenerator::emitBeqz(const ir::IRQuadPtr &code)
{
  auto cond = memalloc.read(code->arg1.value, Register::T0);
  std::println(out, "  beq {}, x0, {}", cond, code->label);
}

void
CodeGenerator::emitBnez(const ir::IRQuadPtr &code)
{
  auto cond = memalloc.read(code->arg1.value, Register::T0);
  std::println(out, "  bne {}, x0, {}", cond, code->label);
}

void
CodeGenerator::emitBge(const ir::IRQuadPtr &code)
{
  auto lhs = memalloc.read(code->arg1.value, Register::T0);
  auto rhs = memalloc.read(code->arg2.value, Register::T1);
  std::println(out, "  bge {}, {}, {}", lhs, rhs, code->label);
}

void
CodeGenerator::emitLabel(const ir::IRQuadPtr &code)
{
  std::println(out, "{}:", code->label);
}

void
CodeGenerator::emitCall(const ir::IRQuadPtr &code)
{
  const auto &value = code->dst.value;
  memalloc.prepareParam(code->elems, value);
  std::println(out, "  call {}", code->label);
  memalloc.receiveResult(value);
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
    case ir::IROp::REM: return rhs == 0 ? lhs : lhs % rhs;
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
CodeGenerator::emitBinary(const ir::IRQuadPtr &code, Register dst)
{
  bool lhsConst = code->arg1.isConst();
  bool rhsConst = code->arg2.isConst();
  if (lhsConst && rhsConst) {
    auto res = calculateConst(code->op, code->arg1, code->arg2);
    std::println(out, "  li {}, {}", dst, res);
    return;
  }

  auto lhs = lhsConst ? Register::T6 : memalloc.read(code->arg1.value, Register::T0);
  auto rhs = rhsConst ? Register::T6 : memalloc.read(code->arg2.value, Register::T1);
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
    case ir::IROp::REM: emitRem(lhs, rhs, dst); return;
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
  if (op == MUL && std::has_single_bit(std::uint32_t(imm))) {
    std::println(out, "  slliw {}, {}, {}", dst, src, std::countr_zero(std::uint32_t(imm)));
    return true;
  }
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
CodeGenerator::emitRem(Register lhs, Register rhs, Register dst)
{
  std::println(out, "  remw {}, {}, {}", dst, lhs, rhs);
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
