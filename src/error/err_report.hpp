#pragma once

#include <print>
#include <set>
#include <string_view>
#include <vector>

#include "position.hpp"
#include "err_type.hpp"

namespace err {

struct WarningOptions {
  bool suppressAll = false;
  bool asErrors = false;
  std::set<WarningType> suppressed;
};

// 错误报告器
class ErrReporter {
public:
  ErrReporter(const std::string &t, const WarningOptions &options = {});
  ~ErrReporter() = default;

public:
  void warn(WarningType type, const std::string &msg, util::Position pos);
  void report(LexErrType type, const std::string &msg,
    util::Position pos, const std::string &token);
  void report(ParErrType type, const std::string &msg,
    util::Position pos, const std::string &token);
  void report(SemErrType type, const std::string &msg,
    util::Position pos, const std::string &scope_name);

public:
  void displayDiagnostics() const;
  void displayLexErr(const LexErr &err) const;
  void displayUnexpectedToken(const ParErr &err) const;
  void displaySemErr(const SemErr &err) const;

  [[nodiscard]] bool hasErrs() const;

private:
  void displaySrc(util::Position pos, std::string_view details = {}, std::string_view scope = {}) const;
  [[nodiscard]] size_t errorCount() const;

private:
  struct Warning {
    WarningType type;
    std::string msg;
    util::Position pos;
  };
  WarningOptions options;
  std::vector<Warning> warnings;
  std::vector<std::string> text; // 输入文件原始文本
  std::vector<ErrPtr>      errs; // 错误列表
};

/**
 * @brief 打印收集到的错误后终止程序
 */
[[noreturn]] inline void
terminate(err::ErrReporter &reporter) {
  if (reporter.hasErrs()) {
    reporter.displayDiagnostics();
  }

  std::println(stderr, "");
  std::println(stderr, "程序出错，终止运行！");
  exit(1);
}

} // namespace err
