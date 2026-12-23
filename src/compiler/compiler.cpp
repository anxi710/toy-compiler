#include <print>
#include <fstream>
#include <iterator>
#include <sstream>
#include <stdexcept>

#include "preproc.hpp"
#include "ir_quad.hpp"
#include "ir_opt.hpp"
#include "compiler.hpp"
#include "code_generate.hpp"

namespace cpr {

Compiler::Compiler(const std::string &file, const err::WarningOptions &warnings)
{
  // 读取输入文件
  std::ifstream in(file);
  if (!in) {
    throw std::runtime_error(std::format("无法打开输入文件: {}", file));
  }

  std::string source{std::istreambuf_iterator<char>(in), {}};

  // 初始化错误报告器
  reporter = std::make_unique<err::ErrReporter>(source, warnings); // 保留原始文本信息

  // 删除注释
  std::istringstream iss{preproc::removeAnnotations(source, *reporter)};
  if (reporter->hasErrs()) {
    return;
  }

  std::string line{};
  std::vector<std::string> text{};
  while (std::getline(iss, line)) {
    text.push_back(std::move(line)); // 逐行读取待分析代码
  }

  if (!iss.eof()) {
    throw std::runtime_error("编译器初始化时，文件读取错误");
  }

  // 初始化各组件
  this->lexer   = std::make_unique<lex::Lexer>(text, *reporter);
  this->symtab  = std::make_unique<sym::SymbolTable>();
  this->builder = std::make_unique<par::SemanticIRBuilder>(*symtab, *reporter);
  this->parser  = std::make_unique<par::Parser>(*lexer, *builder, *reporter);
}

static bool
finishOutput(std::ofstream &out, const std::string &filename)
{
  out.close();
  if (!out) {
    std::println(stderr, "无法写入输出文件: {}", filename);
  }
  return out.good();
}

bool
Compiler::analyze()
{
  // 先收集类型和函数签名，再解析函数体并生成中间代码
  if (!ast_root && !reporter->hasErrs()) {
    ast_root = parser->parseProgram();
  }
  reporter->displayDiagnostics();
  return !reporter->hasErrs();
}

/**
 * @brief 生成中间代码
 * @param file 输出文件名（不带后缀）
 */
bool
Compiler::generateIR(const std::string &file, bool print, bool optimize)
{
  if (!analyze()) {
    return false;
  }

#ifdef DEBUG
  std::ofstream out_sym("symbol.txt");
  if (!out_sym) {
    std::println(stderr, "无法打开输出文件: symbol.txt");
    return false;
  }
  symtab->dump(out_sym);
  if (!finishOutput(out_sym, "symbol.txt")) {
    return false;
  }
#endif

  if (optimize && !optimized) {
    ir::optimize(*ast_root);
    optimized = true;
  }

  if (!print) {
    return true;
  }

  std::string filename = (file.empty() ? "output" : file) + ".ir";
  std::ofstream out(filename);
  if (!out) {
    std::println(stderr, "无法打开输出文件: {}", filename);
    return false;
  }

  for (const auto &code : ast_root->ircode) {
    std::string idxstr =
      (code->op == ir::IROp::LABEL || code->op == ir::IROp::FUNC)
      ? "" : "  ";
    std::println(out, "{}{}", idxstr, code->str());
  }
  return finishOutput(out, filename);
}

bool
Compiler::generateAssemble(const std::string &file, bool optimize)
{
  bool needIR = !ast_root || (optimize && !optimized);
  if ((needIR && !generateIR(file, false, optimize)) || reporter->hasErrs()) {
    return false;
  }

  std::string filename = (file.empty() ? "output" : file) + ".s";
  std::ofstream out(filename);
  if (!out) {
    std::println(stderr, "无法打开输出文件: {}", filename);
    return false;
  }

  cg::CodeGenerator codegen{out, *symtab};
  codegen.generate(*ast_root);
  return finishOutput(out, filename);
}

} // namespace cpr
