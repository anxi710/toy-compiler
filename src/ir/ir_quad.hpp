#pragma once

#include <memory>

#include "symbol.hpp"

#define IROP_LIST(_) \
  _(ADD,      "+") \
  _(SUB,      "-") \
  _(MUL,      "*") \
  _(DIV,      "/") \
  _(REM,      "%") \
  _(EQ,       "==") \
  _(NEQ,      "!=") \
  _(GEQ,      ">=") \
  _(GT,       ">") \
  _(LEQ,      "<=") \
  _(LT,       "<") \
  _(ADDR,     "&") \
  _(LOAD,     "*") \
  _(STORE,    "store") \
  _(ASSIGN,   "=") \
  _(GOTO,     "goto") \
  _(BEQZ,     "beqz") \
  _(BNEZ,     "bnez") \
  _(BGE,      "bge") \
  _(LABEL,    "label") \
  _(FUNC,     "func") \
  _(RETURN,   "return") \
  _(CALL,     "call") \
  _(INDEX,    "[]") \
  _(DOT,      ".") \
  _(MAKE_ARR, "make_array") \
  _(MAKE_TUP, "make_tuple")

namespace ir {

struct Operand {
  sym::ValuePtr value;

  Operand() = default;
  explicit Operand(sym::ValuePtr val) : value(std::move(val)) {}

  [[nodiscard]] std::string str() const {
    if (value != nullptr) {
      return value->str();
    }
    return "-";
  }

  [[nodiscard]] bool isConst() const {
    return value->kind == sym::Value::Kind::CONST;
  }
};

enum class IROp : std::uint8_t {
#define DEFINE_ENUM(name, str) name,
  IROP_LIST(DEFINE_ENUM)
#undef DEFINE_ENUM
};

[[nodiscard]] auto irop2str(const IROp &op) -> std::string;

// ADDR: dst = &arg1. Take the address of the original place, never a copy.
// LOAD: dst = *arg1. Read the entire target value, including aggregates.
// STORE: *dst = arg1. Write the entire value. dst is a pointer use, not a def.
// All three leave arg2 empty. INDEX/DOT on a path to ADDR.arg1 or ASSIGN.dst
// must preserve the place through base projections, including a base LOAD.
// INDEX into a for-loop local always copies the element.
struct IRQuad {
  IROp    op;
  Operand arg1;
  Operand arg2;
  Operand dst;

  std::vector<Operand> elems;
  std::string label; // 仅在跳转指令中有效！

  bool unchecked = false; // INDEX guarded by the array iteration header
  [[nodiscard]] std::string str() const;
};
using IRQuadPtr = std::shared_ptr<IRQuad>;

} // namespace ir
