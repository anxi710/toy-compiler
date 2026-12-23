#pragma once

namespace ast {
struct Prog;
}

namespace ir {

void optimize(ast::Prog &prog);

} // namespace ir
