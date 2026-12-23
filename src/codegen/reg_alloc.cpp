#include <algorithm>
#include <ranges>
#include <set>
#include <unordered_set>

#include "mem_alloc.hpp"
#include "type.hpp"

namespace cg {
namespace {

using Values = std::unordered_set<sym::ValuePtr>;

struct Block {
  size_t first, last;
  std::vector<size_t> successors;
  Values use, def, liveIn, liveOut;
};

bool
conditional(ir::IROp op)
{
  using enum ir::IROp;
  return op == BEQZ || op == BNEZ || op == BGE;
}

std::vector<Block>
buildBlocks(const std::vector<ir::IRQuadPtr> &code)
{
  using enum ir::IROp;
  std::vector<Block> blocks;
  std::unordered_map<std::string, size_t> labels;
  size_t first = 0;
  for (size_t i = 0; i < code.size(); ++i) {
    auto op = code[i]->op;
    if (op == LABEL) {
      labels.emplace(code[i]->label, blocks.size());
    }
    if (conditional(op) || op == GOTO || op == RETURN
        || i + 1 == code.size() || code[i + 1]->op == LABEL) {
      blocks.push_back({first, i});
      first = i + 1;
    }
  }
  for (size_t i = 0; i < blocks.size(); ++i) {
    auto &block = blocks[i];
    const auto &tail = *code[block.last];
    if (conditional(tail.op) || tail.op == GOTO) {
      block.successors.push_back(labels.at(tail.label));
    }
    if (tail.op != GOTO && tail.op != RETURN && i + 1 < blocks.size()) {
      block.successors.push_back(i + 1);
    }
  }
  return blocks;
}

void
liveness(std::vector<Block> &blocks)
{
  // Starting from empty sets, out = union(in[succ]) and
  // in = use U (out - def) can only grow.
  for (auto &block : blocks) {
    block.liveIn = block.use;
  }
  bool changed;
  do {
    changed = false;
    for (auto &block : blocks | std::views::reverse) {
      for (auto succ : block.successors) {
        for (const auto &value : blocks[succ].liveIn) {
          if (block.liveOut.insert(value).second && !block.def.contains(value)) {
            changed |= block.liveIn.insert(value).second;
          }
        }
      }
    }
  } while (changed);
}

struct Interval {
  Symbol &home;
  size_t start, end;
  int width;

  void spill(StackAllocator &stack) {
    home.stackloc = stack.alloc(width, width);
  }
};

// Poletto & Sarkar, Fig. 1. Fix each home before emission, including any
// evicted interval's entire lifetime, so all edges agree without repair moves.
void
linearScan(std::vector<Interval *> &order, const std::vector<size_t> &calls, StackAllocator &stack)
{
  // a0..a7 are exclusively for argument/result moves. Reserve
  // t0..t2 for operands and copies, and t6 for large offsets and literals.
  std::set<Register> free{Register::T3, Register::T4, Register::T5};
  free.insert_range(CALLEE_SAVED_REGS);
  std::vector<Interval *> active;
  std::ranges::stable_sort(order, {}, &Interval::start);
  for (auto *cur : order) {
    while (!active.empty() && active.front()->end < cur->start) {
      free.insert(*active.front()->home.reg);
      active.erase(active.begin());
    }
    auto call = std::ranges::upper_bound(calls, cur->start);
    bool crosses = call != calls.end() && *call < cur->end;
    auto available = crosses ? free.lower_bound(Register::S0) : free.begin();
    if (available != free.end()) {
      cur->home.reg = *available;
      free.erase(available);
    } else {
      // For a call-crossing interval, only a callee-saved victim is eligible.
      auto victim = std::find_if(active.rbegin(), active.rend(), [crosses](auto *item) {
        return !crosses || isCallee(*item->home.reg);
      });
      if (victim == active.rend() || (*victim)->end <= cur->end) {
        cur->spill(stack);
        continue;
      }
      cur->home.reg = (*victim)->home.reg;
      (*victim)->home.reg.reset();
      (*victim)->spill(stack);
      active.erase(std::next(victim).base());
    }
    ASSERT_MSG(!crosses || isCallee(*cur->home.reg), "caller-saved value spans a call");
    ASSERT_MSG(std::ranges::none_of(active, [&](auto *item) {
      return item->home.reg == cur->home.reg;
    }), "overlapping intervals share a register");
    if (isCallee(*cur->home.reg)) {
      stack.useCallee(*cur->home.reg);
    }
    active.insert(std::ranges::upper_bound(active, cur->end, {}, &Interval::end), cur);
  }
}

} // namespace

void
allocateRegisters(const std::vector<ir::IRQuadPtr> &code, const sym::Function &func,
                  Locations &locations, StackAllocator &stack)
{
  auto blocks = buildBlocks(code);
  std::unordered_map<sym::ValuePtr, Interval> intervals;
  std::vector<Interval *> order;
  std::vector<size_t> calls;
  for (auto &block : blocks) {
    for (size_t i = block.first; i <= block.last; ++i) {
      // Use layout order, with distinct boundary points so live-out values
      // span a call even when it is the last instruction before a label.
      size_t pos = 2 * i + 1;
      auto visit = [&](const sym::ValuePtr &value, bool def) {
        if (!value || value->isConst()) {
          return;
        }
        auto &home = locations[value];
        if (home.indirect || home.addressTaken || isAggregate(value->type)) {
          if (home.stackloc < 0) {
            home.stackloc = home.indirect ? stack.alloc(REG_SIZE, REG_SIZE)
                                          : stack.alloc(layoutSize(value->type), layoutAlign(value->type));
          }
          return;
        }
        if (value->type->kind == type::TypeKind::UNIT) {
          return;
        }
        auto [it, inserted] = intervals.try_emplace(value, home, pos, pos, layoutSize(value->type));
        if (inserted) {
          order.push_back(&it->second);
        }
        it->second.end = pos;
        if (def) {
          block.def.insert(value);
        } else if (!block.def.contains(value)) {
          block.use.insert(value);
        }
      };
      const auto &quad = *code[i];
      if (quad.op == ir::IROp::FUNC) {
        for (const auto &arg : func.argv) {
          visit(arg, true);
        }
      } else if (quad.op == ir::IROp::CALL) {
        calls.push_back(pos);
      }
      visit(quad.arg1.value, false);
      visit(quad.arg2.value, false);
      for (const auto &elem : quad.elems) {
        visit(elem.value, false);
      }
      visit(quad.dst.value, quad.op != ir::IROp::STORE);
    }
  }

  liveness(blocks);
  for (const auto &block : blocks) {
    for (const auto &value : block.liveIn) {
      auto &interval = intervals.at(value);
      interval.start = std::min(interval.start, 2 * block.first);
    }
    for (const auto &value : block.liveOut) {
      auto &interval = intervals.at(value);
      interval.end = std::max(interval.end, 2 * (block.last + 1));
    }
  }
  linearScan(order, calls, stack);
}

} // namespace cg
