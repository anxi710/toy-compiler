#pragma once

namespace ast {
struct Prog;
}

namespace ir {

// Optimize the function bodies in place and rebuild the program's flat IR.
void optimize(ast::Prog &prog);

} // namespace ir
