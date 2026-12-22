#pragma once

#include <string>

#include "err_report.hpp"

namespace preproc {

/**
 * @brief  删除输入字符流中的注释
 * @param  text 输入字符串
 * @param  reporter 错误报告器
 * @return 删除后的字符串
 */
std::string removeAnnotations(const std::string &text, err::ErrReporter &reporter) {
  std::string result{}; // 删除注释后的字符串
  std::size_t i{};      // index
  std::size_t depth{};  // 嵌套深度
  std::size_t row{}, line_start{};
  util::Position comment_start;

  while (i < text.length()) {
    if (text[i] == '\n') {
      ++row;
      result += text[i++];
      line_start = i;
    } else if (depth == 0 && text[i] == '/' && i + 1 < text.length()) {
      if (text[i + 1] == '/') {
        // 单行注释，跳过直到换行
        i += 2;
        while (i < text.length() && text[i] != '\n') {
          i++;
        }
      } else if (text[i + 1] == '*') {
        // 块注释开始
        comment_start = {row, i - line_start};
        depth++;
        i += 2;
      } else {
        result += text[i++];
      }
    } else if (depth > 0) {
      if (text[i] == '/' && i + 1 < text.length() && text[i + 1] == '*') {
        // 嵌套块注释
        depth++;
        i += 2;
      } else if (text[i] == '*' && i + 1 < text.length() && text[i + 1] == '/') {
        // 块注释结束
        depth--;
        i += 2;
      } else {
        i++;
      }
    } else {
      result += text[i++];
    }
  } // end while

  if (depth > 0) {
    reporter.report(err::LexErrType::UNTERMINATED_BLOCK_COMMENT,
      "块注释缺少结束标记 '*/'", comment_start, "/*");
  }
  return result;
}

} // namespace preproc
