#include <print>
#include <cassert>
#include <sstream>
#include <iostream>

#include "err_report.hpp"
#include "panic.hpp"

namespace err {

// 控制字符
static inline constexpr std::string BOLD   = "\033[1m";
static inline constexpr std::string RESET  = "\033[0m";
static inline constexpr std::string RED    = "\033[1;31m";
static inline constexpr std::string BLUE   = "\033[1;34m";
static inline constexpr std::string YELLOW = "\033[1;33m";

/**
 * @brief 打印指定位置处的源代码
 *
 * @param pos 指定的位置
 */
void
ErrReporter::displaySrc(util::Position pos, std::string_view details, std::string_view scope) const
{
  // The lexer advances to the next row even when the file ends without a newline.
  if (pos.row >= text.size()) {
    pos = {text.size() - 1, text.back().size()};
  }

  const auto &source = text[pos.row];
  std::string line;
  size_t col = 0;
  for (size_t i = 0; i < source.size(); ++i) {
    if (source[i] == '\t') line.append(4 - line.size() % 4, ' ');
    else line += source[i];
    if (i < pos.col) col = line.size();
  }

  auto number = std::format("{:<3}", pos.row + 1);
  std::string gutter(number.size(), ' ');
  std::print(stderr, "{}  --> {}", BLUE, RESET);
  if (!scope.empty()) std::print(stderr, "scope: {} ", scope);
  std::println(stderr, "{}", util::Position{pos.row + 1, col + 1});
  std::println(stderr, "{}{}|", BLUE, gutter);
  std::println(stderr, "{}| {}{}", number, RESET, line);
  std::println(stderr, "{}{}| {}^{}", BLUE, gutter, std::string(col, ' '), RESET);
  if (!details.empty()) {
    std::println(stderr, "{}{}|", BLUE, gutter);
    std::println(stderr, "{}={} Details: {}\n", gutter, RESET, details);
  }
}

/*---------------- LexErr ----------------*/

/**
 * @brief 打印词法错误
 * @param err 词法错误实例
 */
void
ErrReporter::displayLexErr(const LexErr &err) const
{
  switch (err.type) {
    case LexErrType::UNKNOWN_TOKEN:
      std::cerr << BOLD << RED << "Lexer Error[UnknownToken]" << RESET << BOLD
        << std::format(": 识别到未知 token '{}'", err.token) << RESET << std::endl;
      break;
    case LexErrType::UNTERMINATED_BLOCK_COMMENT:
      std::cerr << BOLD << RED << "Lexer Error[UnterminatedBlockComment]" << RESET << BOLD
        << ": " << err.msg << RESET << std::endl;
      break;
  }

  displaySrc(err.pos);
}

/**
 * @brief 分发处理词法错误
 * @param reporter 错误处理器实例
 */
void
LexErr::display(const ErrReporter &reporter) const
{
  reporter.displayLexErr(*this);
}

/*---------------- LexErr ----------------*/

/*---------------- ParErr ----------------*/

/**
 * @brief 打印 unexpected token 错误
 * @param err 语法错误实例
 */
void
ErrReporter::displayUnexpectedToken(const ParErr &err) const
{
  std::cerr << BOLD << RED << "Parser Error[UnexpectedToken]" << RESET << BOLD
    << (err.token == "#" ? ": 意料之外的文件末尾" : std::format(": 意料之外的 token '{}'", err.token))
    << RESET << std::endl;
  displaySrc(err.pos, err.msg);
}

/**
 * @brief 分发打印不同的语法错误
 * @param reporter 错误报告器实例
 */
void
ParErr::display(const ErrReporter &reporter) const
{
  reporter.displayUnexpectedToken(*this);
}

/*---------------- ParErr ----------------*/

/*---------------- SemErr ----------------*/

/**
 * @brief  分发处理不同的语义错误
 * @param  type 语义错误类型
 * @return 根据 type 返回特定的错误报告提示
 */
std::pair<std::string, std::string>
displaySemErrType(SemErrType type)
{
  switch (type) {
#define CASE_ERR(name, en_msg, zh_msg) case SemErrType::name: return {en_msg, zh_msg};
    SEMANTIC_ERROR_LIST(CASE_ERR)
#undef CASE_ERR
  }
  UNREACHABLE("unknown semantic error type");
}

/**
 * @brief 打印语义错误
 * @param err 语义错误实例
 */
void
ErrReporter::displaySemErr(const SemErr &err) const
{
  auto pair = displaySemErrType(err.type);
  std::cerr << BOLD << RED << std::format("Semantic Error[{}]", pair.first) << RESET << BOLD
    << ": " << pair.second << RESET << std::endl;

  displaySrc(err.pos, err.msg, err.scope_name);
}

/**
 * @brief 打印语义错误
 * @param reporter 错误报告器实例
 */
void
SemErr::display(const ErrReporter &reporter) const
{
  reporter.displaySemErr(*this);
}

/*---------------- SemErr ----------------*/

/*---------------- ErrReporter ----------------*/

ErrReporter::ErrReporter(const std::string &t, const WarningOptions &options)
  : options(options)
{
  std::istringstream iss{t};

  std::string line{};
  while (std::getline(iss, line)) {
    if (line.ends_with('\r')) line.pop_back();
    this->text.push_back(line);
  }
  if (t.empty() || t.ends_with('\n')) text.emplace_back();

  assert(iss.eof());
}

/**
 * @brief 报告词法错误
 * @param type  词法错误类型
 * @param msg   错误信息
 * @param pos   错误发生的位置
 * @param token 错误发生的 token
 */
void
ErrReporter::report(LexErrType type, const std::string &msg,
  util::Position pos, const std::string &token)
{
  auto lexerr = std::make_shared<LexErr>(type, msg, pos, token);
  errs.push_back(lexerr);
}

/**
 * @brief 报告语法错误
 * @param type  语法错误类型
 * @param msg   错误信息
 * @param pos   错误发生的位置
 * @param token 错误发生的 token
 */
void
ErrReporter::report(ParErrType type, const std::string &msg,
  util::Position pos, const std::string &token)
{
  auto parerr = std::make_shared<ParErr>(type, msg, pos, token);
  errs.push_back(parerr);
}

/**
 * @brief 报告语义错误
 * @param type       语义错误类型
 * @param msg        错误信息
 * @param pos        错误发生的位置
 * @param scope_name 作用域
 */
void
ErrReporter::report(SemErrType type, const std::string &msg,
  util::Position pos, const std::string &scope_name)
{
  auto semerr = std::make_shared<SemErr>(type, msg, pos, scope_name);
  errs.push_back(semerr);
}

void
ErrReporter::warn(WarningType type, const std::string &msg, util::Position pos)
{
  if (options.suppressAll || options.suppressed.contains(type)) return;
  warnings.emplace_back(type, msg, pos);
}

static std::string_view
warningName(WarningType type)
{
  switch (type) {
    case WarningType::UNREACHABLE_CODE: return "UnreachableCode";
    case WarningType::UNUSED_VARIABLE: return "UnusedVariable";
    case WarningType::DIVISION_BY_ZERO: return "DivisionByZero";
  }
  UNREACHABLE("unknown warning type");
}

void
ErrReporter::displayDiagnostics() const
{
  for (const auto &warning : warnings) {
    std::println(stderr, "{}{}[{}]{}: {}{}", options.asErrors ? RED : YELLOW,
      options.asErrors ? "Error" : "Warning", warningName(warning.type), RESET, warning.msg,
      options.asErrors ? " [-Werror]" : "");
    displaySrc(warning.pos);
  }
  if (!hasErrs()) return;

  for (const auto &err : errs) {
    err->display(*this);
  }

  // 输出错误总数
  std::cerr << RED << "Error" << RESET;
  auto count = errorCount();
  std::println(stderr, ": {} error{} emitted", count, count == 1 ? "" : "s");
}

size_t
ErrReporter::errorCount() const
{
  return errs.size() + (options.asErrors ? warnings.size() : 0);
}

/**
 * @brief 是否检测出错误
 */
bool
ErrReporter::hasErrs() const
{
  return errorCount() != 0;
}

/*---------------- ErrReporter ----------------*/

} // namespace err
