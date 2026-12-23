#pragma once

#include <vector>
#include <ostream>
#include <sstream>

#include "mem_alloc.hpp"

namespace ast { struct Prog; }

namespace sym { class SymbolTable; }

namespace cg {

class CodeGenerator {
public:
  CodeGenerator(std::ostream &output, sym::SymbolTable &symtab);

public:
  void generate(const ast::Prog &prog);

private:
  void generateFunc(const std::vector<ir::IRQuadPtr> &funccode);

  void emitRet(const ir::IRQuadPtr &code);
  void emitMake(const ir::IRQuadPtr &code);
  void emitAccess(const ir::IRQuadPtr &code);
  void emitAssign(const ir::IRQuadPtr &code);
  void emitGoto(const ir::IRQuadPtr &code);
  void emitBeqz(const ir::IRQuadPtr &code);
  void emitBnez(const ir::IRQuadPtr &code);
  void emitBge(const ir::IRQuadPtr &code);
  void emitLabel(const ir::IRQuadPtr &code);
  void emitCall(const ir::IRQuadPtr &code);

  void emitBinary(const ir::IRQuadPtr &code, Register dst);
  bool emitImmBinary(const ir::IRQuadPtr &code, Register src, Register dst);
  inline void emitAdd(Register lhs, Register rhs, Register dst);
  inline void emitSub(Register lhs, Register rhs, Register dst);
  inline void emitMul(Register lhs, Register rhs, Register dst);
  inline void emitDiv(Register lhs, Register rhs, Register dst);
  inline void emitRem(Register lhs, Register rhs, Register dst);
  inline void emitEq(Register lhs, Register rhs, Register dst);
  inline void emitNeq(Register lhs, Register rhs, Register dst);
  inline void emitGt(Register lhs, Register rhs, Register dst);
  inline void emitGeq(Register lhs, Register rhs, Register dst);
  inline void emitLt(Register lhs, Register rhs, Register dst);
  inline void emitLeq(Register lhs, Register rhs, Register dst);

private:
  std::ostream &output;
  std::ostringstream out;
  sym::SymbolTable &symtab;
  type::TypePtr returnType;
  StackAllocator stackalloc;
  MemAllocator memalloc{out, stackalloc};
};

} // namespace cg
