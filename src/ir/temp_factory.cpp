#include "type.hpp"
#include "symbol.hpp"
#include "position.hpp"
#include "temp_factory.hpp"

namespace ir {

/**
 * @brief 生成一个临时变量
 *
 * @param pos  临时变量声明时的位置
 * @param type 临时变量类型
 * @return sym::TempPtr 生成的临时变量指针
 */
sym::TempPtr
TempFactory::produce(util::Position pos, type::TypePtr type)
{
  auto temp = std::make_shared<sym::Temp>();
  temp->name = std::format("%{}", cnt++);
  temp->pos = pos;
  temp->mut = false; // mut 表示源语言绑定的可变性，不限制 IR 更新循环下标等临时变量
  temp->init = true;
  temp->type = std::move(type);

  return temp;
}

} // namespace ir
