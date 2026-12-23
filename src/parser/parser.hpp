/**
 * @file parser.hpp
 * @brief Defines the Parser class for syntactic and semantic analysis of source code.
 *
 * The Parser class is responsible for parsing tokens produced by the lexer,
 * constructing the abstract syntax tree (AST), and building the semantic intermediate representation (IR).
 * It provides methods for parsing various language constructs such as programs, functions, statements, and expressions.
 *
 * Dependencies:
 * - ast.hpp: Abstract Syntax Tree node definitions.
 * - lexer.hpp: Tokenizer for source code.
 * - position.hpp: Source code position tracking.
 * - err_report.hpp: Error reporting utilities.
 * - semantic_ir_builder.hpp: Semantic IR construction.
 *
 * Namespace: par
 */
#pragma once

#include <deque>
#include <unordered_map>
#include <optional>

#include "ast.hpp"
#include "lexer.hpp"
#include "position.hpp"
#include "err_report.hpp"
#include "semantic_ir_builder.hpp"

namespace par {

/// @class Parser
/// @brief Implements a recursive descent parser for the language.
///
/// The Parser consumes tokens from a Lexer, reports errors via ErrReporter,
/// and builds semantic IR using SemanticIRBuilder. It supports lookahead and
/// provides methods for parsing all major syntactic constructs.
///
/// Usage:
///   - Construct with references to a Lexer, SemanticIRBuilder, and ErrReporter.
///   - Call parseProgram() to parse the entire program.
///
/// Member Functions:
///   - parseProgram: Parse the top-level program.
///   - Various parse* methods: Parse specific constructs (functions, statements, expressions, etc.).
///   - Utility methods: Token management (advance, match, check, consume, etc.).
///
/// Member Variables:
///   - cur: The current token.
///   - la: Buffered lookahead tokens.
///   - lexer: Reference to the token source.
///   - builder: Reference to the semantic IR builder.
///   - reporter: Reference to the error reporter.
class Parser {
public:
  Parser(lex::Lexer &lexer, SemanticIRBuilder &builder,
    err::ErrReporter &reporter
  ) : lexer(lexer), builder(builder), reporter(reporter) {}
  ~Parser() = default;

public:
  auto parseProgram() -> ast::ProgPtr;

private:
  auto nextToken() -> lex::Token;
  void advance();
  bool match(lex::TokenType type);
  bool matchAmp();
  bool check(lex::TokenType type) const;
  bool checkAhead(lex::TokenType type, size_t distance = 1);
  [[noreturn]] void unexpected(const std::string &msg);
  void consume(lex::TokenType type, const std::string &msg);
  bool atItem() const;
  void parseTypeDecl();
  auto namedType(const std::string &name, util::Position pos) -> std::shared_ptr<type::NamedType>;
  void validateTypes();
  auto parseNamedExpr(const std::string &name, util::Position pos) -> ast::ExprPtr;
  auto parseMatchExpr() -> ast::ExprPtr;
  auto parsePattern() -> ast::MatchArm;
  void synchronizeStmt();
  void synchronizeItem();
  int parseInt();

  auto parseID() -> std::pair<std::string, util::Position>;
  auto parseInnerVarDecl() -> std::tuple<bool, std::string, util::Position>;
  auto parseFuncHeaderDecl() -> ast::FuncHeaderDeclPtr;
  auto parseArg() -> ast::ArgPtr;
  auto parseType() -> ast::Type;
  auto parseStmtBlockExpr() -> ast::StmtBlockExprPtr;
  auto parseBranchBody() -> ast::StmtBlockExprPtr;
  auto parseStmt() -> ast::StmtPtr;
  auto parseVarDeclStmt() -> ast::VarDeclStmtPtr;
  auto parseExprStmt() -> ast::ExprStmtPtr;
  auto parseExpr() -> ast::ExprPtr;
  auto parseRetExpr() -> ast::RetExprPtr;
  auto parseBreakExpr() -> ast::BreakExprPtr;
  auto parseContinueExpr() -> ast::ContinueExprPtr;
  auto parseAssignExpr(ast::ExprPtr lval) -> ast::AssignExprPtr;
  auto parseArrAcc(ast::ExprPtr val) -> ast::ArrAccPtr;
  auto parseTupAcc(ast::ExprPtr val) -> ast::TupAccPtr;
  auto parseLogicalExpr(ast::LogicalExpr::Op op) -> ast::ExprPtr;
  auto parseCmpExpr() -> ast::ExprPtr;
  auto parseAddExpr() -> ast::ExprPtr;
  auto parseMulExpr() -> ast::ExprPtr;
  auto parseFactor() -> ast::ExprPtr;
  auto parseArrElems() -> ast::ExprPtr;
  auto parseTupElems() -> ast::ExprPtr;
  auto parseElement() -> ast::ExprPtr;
  auto parseCallExpr() -> ast::CallExprPtr;
  auto parseIfExpr() -> ast::IfExprPtr;
  auto parseElseClause() -> ast::ElseClausePtr;
  auto parseForLoopExpr() -> ast::ForLoopExprPtr;
  auto parseWhileLoopExpr() -> ast::WhileLoopExprPtr;
  auto parseLoopExpr() -> ast::LoopExprPtr;

private:
  struct TypeEntry {
    std::shared_ptr<type::NamedType> type;
    util::Position pos;
  };
  std::unordered_map<std::string, TypeEntry> types;
  bool parsingBodies = false;

  lex::Token                cur;  // current token
  std::deque<lex::Token>    la;

  lex::Lexer        &lexer;
  SemanticIRBuilder &builder;  // semantic ir builder
  err::ErrReporter  &reporter; // error reporter
};

} // namespace par
