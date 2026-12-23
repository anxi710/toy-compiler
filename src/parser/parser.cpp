/**
 * @file parser.cpp
 * @brief Implementation of the Parser class.
 *
 * This file contains the implementation of the Parser class,
 * which is responsible for syntactic analysis (parsing)
 * of the input token stream produced by the lexer. The parser
 * constructs an Abstract Syntax Tree (AST) representing
 * the structure of the source program.
 *
 * The parser supports parsing of:
 *   - Programs consisting of function declarations
 *   - Function headers and bodies
 *   - Variable declarations (including mutability and type annotations)
 *   - Expressions (arithmetic, assignment, control flow, etc.)
 *   - Statements (empty, variable declaration, expression statements)
 *   - Control flow constructs (if, else, while, for, loop, break, continue, return)
 *   - Composite types (arrays, tuples)
 *   - Array and tuple element access
 *
 * The parser uses recursive descent parsing techniques
 * and provides error reporting for unexpected tokens and syntactic errors.
 *
 * Key classes and concepts:
 *   - Token: Represents a lexical token from the lexer.
 *   - TokenType: Enum for different types of tokens.
 *   - ast::*: Namespace containing AST node types.
 *   - builder: Responsible for building and annotating AST nodes.
 *   - reporter: Used for error reporting during parsing.
 *   - util::Position: Represents source code positions for error messages.
 *
 * The parser maintains lookahead tokens and supports context-sensitive parsing
 * for constructs such as function arguments, block expressions, and control flow.
 */
#include <charconv>
#include <experimental/scope>

#include "panic.hpp"
#include "parser.hpp"

using namespace lex;

namespace par {

using std::experimental::scope_exit;

struct ParseError {};
struct LexError {};

/**
 * @brief  获取下一个 token
 * @return next token
 */
Token
Parser::nextToken()
{
  // 检查了是否有值，所以可以直接返回一个 Token，
  // 而不是 std::optional<Token>
  if (auto token = lexer.nextToken(); token.has_value()) {
    return token.value();
  }
  throw LexError{};
}

/**
 * @brief 向前扫描一个 token
 */
void
Parser::advance()
{
  // look ahead 是通过调用 next token
  // 获取下一个 token 实现的，因此需要检查 la 是否有值
  // 若有值直接调用 nextToken() 获取到的是下一个的下一个
  if (la.has_value()) {
    cur = la.value();
    la.reset(); // 清除 la 中的值
  } else {
    cur = nextToken();
  }
}

/**
 * @brief  按指定的 type 匹配一个 token
 * @param  type TokenType（指定的 token 类型）
 * @return 是否匹配成功
 */
bool
Parser::match(TokenType type)
{
  if (check(type)) { // 检查当前 token 是否是指定类型
    advance();
    return true;
  }
  return false;
}

bool
Parser::matchAmp()
{
  // In prefix position, && starts two borrows or reference types.
  if (check(TokenType::ANDAND)) {
    cur = Token{TokenType::AMP, "&", cur.pos + util::Position{0, 1}};
    return true;
  }
  return match(TokenType::AMP);
}

/**
 * @brief  检查当前 token 是否为指定类型
 * @param  type TokenType（指定的 token 类型）
 * @return 是否是指定类型
 */
bool
Parser::check(TokenType type) const
{
  return cur.type == type;
}

/**
 * @brief  向前检查一个 token 是否为指定类型
 * @param  type TokenType（指定的 token 类型）
 * @return 是否是指定类型
 */
bool
Parser::checkAhead(TokenType type)
{
  // 向前看一个 token，如果 la 已经有值则无需获取！
  if (!la.has_value()) {
    la = nextToken();
  }
  return la.has_value() && la.value().type == type;
}

void
Parser::unexpected(const std::string &msg)
{
  reporter.report(err::ParErrType::UNEXPECT_TOKEN, msg, cur.pos, cur.value);
  throw ParseError{};
}

/**
 * @brief 按指定类型消耗一个 token
 * @param type TokenType（指定的 token 类型）
 * @param msg  错误信息（如果当前 token 不是指定的类型，则报错）
 */
void
Parser::consume(TokenType type, const std::string &msg)
{
  if (!match(type)) {
    unexpected(msg);
  }
}

int
Parser::parseInt()
{
  if (!check(TokenType::INT)) {
    unexpected("Expect an integer");
  }
  int value;
  auto first = cur.value.data();
  if (std::from_chars(first, first + cur.value.size(), value).ec != std::errc{}) {
    unexpected("Integer out of range");
  }
  advance();
  return value;
}

void
Parser::synchronizeStmt()
{
  // Leave the closing brace for the block and a new function for the item pass.
  while (!check(TokenType::END) && !check(TokenType::RBRACE) && !check(TokenType::FN)) {
    if (match(TokenType::SEMICOLON)) return;
    advance();
  }
}

void
Parser::synchronizeItem()
{
  while (!check(TokenType::END) && !check(TokenType::FN)) {
    advance();
  }
}

/**
 * @brief  解析输入程序
 * @return 解析到的 ast::Prog 结点指针
 */
ast::ProgPtr
Parser::parseProgram() try
{
  advance();
  // Prog -> (FuncDecl)*

  // Body parsing also checks types and emits IR, so collect every signature first.
  struct PendingFunction {
    util::Position pos;
    ast::FuncHeaderDeclPtr header;
    util::Position body;
  };
  std::vector<PendingFunction> functions;
  while (!check(TokenType::END)) {
    try {
      auto pos = cur.pos;
      auto header = parseFuncHeaderDecl();
      if (!header) return nullptr; // duplicate definition
      auto body = cur.pos;
      consume(TokenType::LBRACE, "Expect '{'");
      functions.push_back({pos, header, body});
      // A missing closing brace is diagnosed when parsing this body below.
      int depth = 1;
      while (depth && !check(TokenType::END) && !check(TokenType::FN)) {
        if (check(TokenType::LBRACE)) ++depth;
        if (check(TokenType::RBRACE)) --depth;
        advance();
      }
    } catch (const ParseError &) {
      synchronizeItem();
    }
  }

  std::vector<ast::DeclPtr> decls;
  for (const auto &[pos, header, body] : functions) {
    lexer.reset(body);
    la.reset();
    advance();
    builder.ctx->enterFunc(header->name);
    scope_exit leave([this] { builder.ctx->exitScope(); });
    try {
      auto func = std::make_shared<ast::FuncDecl>(header, parseStmtBlockExpr());
      func->pos = pos;
      builder.build(*func);
      decls.push_back(func);
    } catch (const ParseError &) {
      synchronizeItem();
    }
  }

  // 检查 Prog 的语义、拼接各函数的中间代码
  auto prog = std::make_shared<ast::Prog>(decls);
  builder.build(*prog);
  return prog;
} catch (const LexError &) {
  return nullptr;
}

/**
 * @brief  解析标识符
 * @return 解析到的标识符名和声明位置
 */
std::pair<std::string, util::Position>
Parser::parseID()
{
  std::string id = cur.value;
  util::Position declpos = cur.pos;
  consume(TokenType::ID, "Expect '<ID>'");
  return {id, declpos};
}

/**
 * @brief  解析变量声明内部
 * @return 解析到的 mutable & variable name
 */
std::tuple<bool, std::string, util::Position>
Parser::parseInnerVarDecl()
{
  // InnerVarDecl -> (mut)? <ID>

  // (mut)?
  bool varmutable = false;
  if (check(TokenType::MUT)) {
    varmutable = true;
    advance();
  }

  // <ID>
  auto [id, declpos] = parseID(); // 参数解包

  return {varmutable, id, declpos};
}

/**
 * @brief  解析函数头声明
 * @return 解析到的 ast::FuncHeaderDecl 结点指针
 */
ast::FuncHeaderDeclPtr
Parser::parseFuncHeaderDecl()
{
  // FuncHeaderDecl -> fn <ID> ( (arg)? (, arg)* ) (-> Type)?

  consume(TokenType::FN, "Expect 'fn'");

  auto [funcname, declpos] = parseID();

  consume(TokenType::LPAREN, "Expect '('");

  // (arg)? (, arg)*
  std::vector<ast::ArgPtr> argv{};
  while (!check(TokenType::RPAREN)) {
    argv.push_back(parseArg());

    if (check(TokenType::RPAREN)) {
      break;
    }

    util::Position comma_pos = cur.pos;
    consume(TokenType::COMMA, "Expect ','");
    if (check(TokenType::RPAREN)) {
      // (arg, ..., ) => 多了一个 ,
      reporter.report(
        err::ParErrType::UNEXPECT_TOKEN,
        "考虑删除这个 ','",
        comma_pos,
        ","
      );
      break;
    }
  }
  advance(); // consume ) !

  // (-> Type)?
  ast::Type rettype{type::TypeFactory::UNIT_TYPE};
  if (check(TokenType::ARROW)) {
    advance();
    rettype = parseType();
  }

  // Publish only complete signatures. A later body may call this function.
  if (!builder.ctx->declareFunc(funcname, declpos)) {
    reporter.report(
      err::SemErrType::DUPLICATE_FUNC,
      std::format("函数 '{}' 已定义", funcname),
      declpos, "global"
    );
    return nullptr;
  }

  for (auto &arg : argv) {
    builder.build(*arg);
  }
  auto funcheaderdecl =
    std::make_shared<ast::FuncHeaderDecl>(funcname, argv, rettype);
  funcheaderdecl->pos = declpos;
  builder.build(*funcheaderdecl);
  return funcheaderdecl;
}

/**
 * @brief  解析参数
 * @return 解析到的 ast::Arg 结点指针
 */
ast::ArgPtr
Parser::parseArg()
{
  // arg -> (mut)? <ID> : Type
  auto [varmutable, id, declpos] = parseInnerVarDecl();

  consume(TokenType::COLON, "Expect ':'");

  auto vartype = parseType();

  auto arg = std::make_shared<ast::Arg>(varmutable, id, vartype);
  arg->pos = declpos;
  return arg;
}

/**
 * @brief  解析类型
 * @return 解析到的 ast::Type 结点
 */
ast::Type
Parser::parseType()
{
  // Type -> i32 | bool
  //       | [ Type ; <NUM> ]
  //       | ( Type (, Type)* )

  ast::Type type;
  type.pos = cur.pos; // 避免在类型系统中引入 util::Position

  if (matchAmp()) {
    bool mut = match(TokenType::MUT);
    type.type = builder.ctx->produceRefType(parseType().type, mut);
    return type;
  }

  if (match(TokenType::I32)) {
    type.type = type::TypeFactory::INT_TYPE;
    return type;
  }

  if (match(TokenType::BOOL)) {
    type.type = type::TypeFactory::BOOL_TYPE;
    return type;
  }

  // [ Type ; <NUM> ]
  if (check(TokenType::LBRACK)) {
    advance();
    auto elemtype = parseType().type;

    consume(TokenType::SEMICOLON, "Expect ';'");

    int elemcnt = parseInt();
    consume(TokenType::RBRACK, "Expect ']'");

    type.type = builder.ctx->produceArrType(elemcnt, elemtype);
    return type;
  }

  // ( Type (, Type)* )
  if (check(TokenType::LPAREN)) {
    advance();

    bool is_tuple = false;
    std::vector<type::TypePtr> elemtypes;
    while (!check(TokenType::RPAREN)) {
      elemtypes.push_back(parseType().type);

      util::Position comma_pos = cur.pos;
      if (!check(TokenType::COMMA)) {
        break;
      }
      advance();
      is_tuple = true;

      if (elemtypes.size() > 1 && check(TokenType::RPAREN)) {
        reporter.report(
          err::ParErrType::UNEXPECT_TOKEN,
          "考虑删除这个 ','",
          comma_pos,
          ","
        );
      }
    }

    consume(TokenType::RPAREN, "Expect ')'");

    if (0 == elemtypes.size()) {
      // ()
      type.type = type::TypeFactory::UNIT_TYPE;
      return type;
    }
    if (is_tuple) {
      // ( Type , (Type (, Type)*)? )
      type.type = builder.ctx->produceTupType(elemtypes);
      return type;
    }
    // ( Type )
    type.type = elemtypes[0];
    return type;
  }

  unexpected("Expect a type");
}

/**
 * @brief  解析语句块表达式
 * @return 解析到的 ast::StmtBlockExpr 结点指针
 */
ast::StmtBlockExprPtr
Parser::parseStmtBlockExpr()
{
  // StmtBlockExpr -> { (Stmt)* }

  util::Position declpos = cur.pos;
  consume(TokenType::LBRACE, "Expect '{'");

  // (stmt)*
  std::vector<ast::StmtPtr> stmts;
  while (!check(TokenType::RBRACE) && !check(TokenType::END) && !check(TokenType::FN)) {
    try {
      stmts.push_back(parseStmt());
    } catch (const ParseError &) {
      synchronizeStmt();
    }
  }

  consume(TokenType::RBRACE, "Expect '}'");

  auto stmt_block = std::make_shared<ast::StmtBlockExpr>(stmts);
  stmt_block->pos = declpos;
  builder.build(*stmt_block);
  return stmt_block;
}

/**
 * @brief  解析语句
 * @return 解析到的 ast::Stmt 结点指针
 */
ast::StmtPtr
Parser::parseStmt()
{
  // Stmt -> EmptyStmt
  //       | VarDeclStmt
  //       | ExprStmt

  util::Position declpos = cur.pos;
  if (check(TokenType::SEMICOLON)) {
    // EmptyStmt -> ;
    advance();
    auto emptystmt = std::make_shared<ast::EmptyStmt>();
    emptystmt->pos = declpos;
    builder.build(*emptystmt);
    return emptystmt;
  }

  if (check(TokenType::LET)) {
    // VarDeclStmt -> let ...
    return parseVarDeclStmt();
  }

  // other case
  return parseExprStmt();
}

/**
 * @brief  解析变量声明语句
 * @return 解析到的 ast::VarDeclStmt 结点指针
 */
ast::VarDeclStmtPtr
Parser::parseVarDeclStmt()
{
  // VarDeclStmt -> let (mut)? <ID> (: Type)? (= Expr)? ;

  consume(TokenType::LET, "Expect 'let'");

  // (mut)? <ID>
  auto [varmutable, id, declpos] = parseInnerVarDecl();

  // (: Type)?
  ast::Type vartype{type::TypeFactory::UNKNOWN_TYPE};
  if (check(TokenType::COLON)) {
    advance();
    vartype = parseType();
  }

  // (= Expr)?
  std::optional<ast::ExprPtr> initval = std::nullopt;
  if (check(TokenType::ASSIGN)) {
    advance();
    initval = parseExpr();
  }

  consume(TokenType::SEMICOLON, "Expect ';'");

  auto vardeclstmt = std::make_shared<ast::VarDeclStmt>(
    varmutable, id, vartype, initval
  );
  vardeclstmt->pos = declpos;
  builder.build(*vardeclstmt);
  return vardeclstmt;
}

/**
 * @brief  解析表达式语句
 * @return 解析到的 ast::ExprStmt 结点指针
 */
ast::ExprStmtPtr
Parser::parseExprStmt()
{
  // ExprStmt -> Expr (;)?

  // 表达式语句贪婪匹配一个 ;
  // 若有则匹配，若没有则不匹配
  util::Position declpos = cur.pos;
  auto expr = parseExpr();
  auto expr_stmt = std::make_shared<ast::ExprStmt>(expr);

  // 一个表达式只有在两种情况下被用作表达式且需要设置
  // 1. 后面有一个 semicolon
  // 2. 位于语句块的最后
  // 其余情况参考上下文
  if (check(TokenType::SEMICOLON)) {
    expr->used_as_stmt = false;
    advance();
  } else {
    if (check(TokenType::RBRACE) || check(TokenType::END)) {
      expr_stmt->is_last = true;
      expr->used_as_stmt = false;
    } else {
      if (expr->is_ctlflow) {
        expr->used_as_stmt = true;
      } else {
        reporter.report(err::ParErrType::UNEXPECT_TOKEN, "Expect ';'", cur.pos, cur.value);
        expr->used_as_stmt = false;
      }
    }
  }

  expr_stmt->pos = declpos;
  builder.build(*expr_stmt);
  return expr_stmt;
}

/**
 * @brief  解析表达式
 * @return 解析到的 ast::Expr 结点指针
 */
ast::ExprPtr
Parser::parseExpr()
{
  // Expr -> RetExpr
  //       | BreakExpr
  //       | ContinueExpr
  //       | IfExpr
  //       | LoopExpr
  //       | WhileLoopExpr
  //       | ForLoopExpr
  //       | StmtBlockExpr
  //       | AssignExpr
  //       | LogicalExpr

  switch (cur.type) {
    case TokenType::RETURN:   return parseRetExpr();
    case TokenType::BREAK:    return parseBreakExpr();
    case TokenType::CONTINUE: return parseContinueExpr();
    case TokenType::IF:       return parseIfExpr();
    case TokenType::WHILE:    return parseWhileLoopExpr();
    case TokenType::FOR:      return parseForLoopExpr();
    case TokenType::LOOP:     return parseLoopExpr();
    case TokenType::LBRACE: {
      // StmtBlocKExpr -> { (Stmt)* }
      builder.ctx->enterBlockExpr();
      scope_exit leave([this] { builder.ctx->exitScope(); });
      auto expr = parseStmtBlockExpr();
      expr->is_ctlflow = true;
      return expr;
    }
    case TokenType::ID:
    case TokenType::AMP:
    case TokenType::ANDAND:
    case TokenType::MINUS:
    case TokenType::BANG:
    case TokenType::MUL:
    case TokenType::INT:
    case TokenType::TRUE:
    case TokenType::FALSE:
    case TokenType::LPAREN:
    case TokenType::LBRACK: {
      auto expr = parseLogicalExpr(ast::LogicalExpr::Op::OR);
      if (check(TokenType::ASSIGN)) {
        if (expr->place == ast::Expr::Place::NONE) {
          unexpected("Expect an assignable place");
        }
        return parseAssignExpr(std::move(expr));
      }
      return expr;
    }
    default: unexpected("Expect an expression");
  }
}

/**
 * @brief  解析 return 表达式
 * @return 解析到的 ast::RetExpr 结点指针
 */
ast::RetExprPtr
Parser::parseRetExpr()
{
  // RetExpr -> return (Expr)?

  util::Position declpos = cur.pos;
  consume(TokenType::RETURN, "Expect 'return'");

  std::optional<ast::ExprPtr> retval = std::nullopt;
  if (!check(TokenType::SEMICOLON) && !check(TokenType::RBRACE)) {
    retval = parseExpr();
  }

  auto retexpr = std::make_shared<ast::RetExpr>(retval);
  retexpr->pos = declpos;
  builder.build(*retexpr);
  return retexpr;
}

/**
 * @brief  解析 break 表达式
 * @return 解析到的 ast::BreakExpr 结点指针
 */
ast::BreakExprPtr
Parser::parseBreakExpr()
{
  // BreakExpr -> break (Expr)?

  util::Position declpos = cur.pos;
  consume(TokenType::BREAK, "Expect 'break'");

  std::optional<ast::ExprPtr> retval = std::nullopt;
  if (!check(TokenType::RBRACE) && !check(TokenType::SEMICOLON)) {
    retval = parseExpr();
  }

  auto breakexpr = std::make_shared<ast::BreakExpr>(retval);
  breakexpr->pos = declpos;
  builder.build(*breakexpr);
  return breakexpr;
}

/**
 * @brief  解析 continue 表达式
 * @return 解析到的 ast::ContinueExpr 结点指针
 */
ast::ContinueExprPtr
Parser::parseContinueExpr()
{
  // ContinueExpr -> continue

  util::Position declpos = cur.pos;
  consume(TokenType::CONTINUE, "Expect 'continue'");

  auto contexpr = std::make_shared<ast::ContinueExpr>();
  contexpr->pos = declpos;
  builder.build(*contexpr);
  return contexpr;
}

/**
 * @brief  解析赋值表达式
 * @return 解析到的 ast::AssignExpr 结点指针
 */
ast::AssignExprPtr
Parser::parseAssignExpr(ast::ExprPtr lval)
{
  // AssignElem = Expr

  util::Position declpos = cur.pos;
  consume(TokenType::ASSIGN, "Expect '='");

  auto rval = parseExpr();

  auto assign_expr = std::make_shared<ast::AssignExpr>(lval, rval);
  assign_expr->pos = declpos;
  builder.build(*assign_expr);
  return assign_expr;
}

/**
 * @brief  解析数组访问
 * @return 解析到的 ast::ArrAcc 结点指针
 */
ast::ArrAccPtr
Parser::parseArrAcc(ast::ExprPtr val)
{
  // ArrAcc -> Value [ Expr ]

  util::Position declpos = cur.pos;
  consume(TokenType::LBRACK, "Expect '['");
  auto idx = parseExpr();
  consume(TokenType::RBRACK, "Expect ']'");

  auto arr_acc = std::make_shared<ast::ArrAcc>(val, idx);
  arr_acc->pos = declpos;
  builder.build(*arr_acc);
  return arr_acc;
}

/**
 * @brief  解析元组访问
 * @return 解析到的 ast::TupAcc 结点指针
 */
ast::TupAccPtr
Parser::parseTupAcc(ast::ExprPtr val)
{
  // TupAcc -> Value . Number

  util::Position pos = cur.pos;
  consume(TokenType::DOT, "Expect '.'");

  // Number -> <NUM>
  util::Position idxpos = cur.pos;
  auto idx = std::make_shared<ast::Number>(parseInt());
  idx->pos = idxpos;
  builder.build(*idx);

  auto tacc = std::make_shared<ast::TupAcc>(val, idx);
  tacc->pos = pos;
  builder.build(*tacc);
  return tacc;
}

/**
 * @brief  token type 转 compare operator
 * @param  type 待转换的 token type
 * @return 转换得到的 compare operator
 */
static ast::CmpOper
tokenType2CmpOper(TokenType type)
{
  // 使用 switch 加速分发过程
  switch (type) {
    case TokenType::EQ:  return ast::CmpOper::EQ;
    case TokenType::NEQ: return ast::CmpOper::NEQ;
    case TokenType::GEQ: return ast::CmpOper::GEQ;
    case TokenType::LEQ: return ast::CmpOper::LEQ;
    case TokenType::GT:  return ast::CmpOper::GT;
    case TokenType::LT:  return ast::CmpOper::LT;
    default: UNREACHABLE("unreachable point");
  }
}

/**
 * @brief  token type 转 arithmetic operator
 * @param  type 待转换的 token type
 * @return 转换得到的 arithmetic operator
 */
static ast::AriOper
tokenType2AriOper(TokenType type)
{
  // 使用 switch 加速分发过程
  switch (type) {
    case TokenType::PLUS:  return ast::AriOper::ADD;
    case TokenType::MINUS: return ast::AriOper::SUB;
    case TokenType::MUL:   return ast::AriOper::MUL;
    case TokenType::DIV:   return ast::AriOper::DIV;
    case TokenType::PERCENT: return ast::AriOper::REM;
    default: UNREACHABLE("unreachable point");
  }
}

ast::ExprPtr
Parser::parseLogicalExpr(ast::LogicalExpr::Op op)
{
  using Op = ast::LogicalExpr::Op;
  auto operand = [&] {
    return op == Op::OR ? parseLogicalExpr(Op::AND) : parseCmpExpr();
  };
  auto lhs = operand();
  while (check(op == Op::OR ? TokenType::OROR : TokenType::ANDAND)) {
    auto pos = cur.pos;
    advance();
    auto rhs = [&] {
      builder.ctx->enterLogicalRhs();
      scope_exit leave([this] { builder.ctx->exitLogicalRhs(); });
      return operand();
    }();
    auto expr = std::make_shared<ast::LogicalExpr>(lhs, op, rhs);
    expr->pos = pos;
    builder.build(*expr);
    lhs = expr;
  }
  return lhs;
}

/**
 * @brief  解析 compare 表达式
 * @return 解析到的 ast::Expr 结点指针
 */
ast::ExprPtr
Parser::parseCmpExpr()
{
  // CmpExpr -> (CmpExpr CmpOper)* AddExpr

  ast::ExprPtr lhs = parseAddExpr();
  while (check(TokenType::LT) || check(TokenType::LEQ)
      || check(TokenType::GT) || check(TokenType::GEQ)
      || check(TokenType::EQ) || check(TokenType::NEQ)
  ) {
    util::Position pos = cur.pos;

    TokenType op = cur.type;
    advance();

    ast::ExprPtr rhs = parseAddExpr();

    auto cexpr = std::make_shared<ast::CmpExpr>(
      lhs, tokenType2CmpOper(op), rhs // 注意结点挂载位置！！！
    );
    cexpr->pos = pos;
    builder.build(*cexpr);
    lhs = cexpr;
  }

  return lhs;
}

/**
 * @brief  解析 add & sub expression
 * @return 解析到的 ast::Expr 结点指针
 */
ast::ExprPtr
Parser::parseAddExpr()
{
  // AddExpr -> (AddExpr [+ | -])* MulExpr

  ast::ExprPtr lhs = parseMulExpr();
  while (check(TokenType::PLUS) || check(TokenType::MINUS)) {
    util::Position pos = cur.pos;

    TokenType op = cur.type;
    advance();

    ast::ExprPtr rhs = parseMulExpr();

    auto aexpr = std::make_shared<ast::AriExpr>(
      lhs, tokenType2AriOper(op), rhs // 注意结点挂载位置！！！
    );
    aexpr->pos = pos;
    builder.build(*aexpr);
    lhs = aexpr;
  }

  return lhs;
}

/**
 * @brief  解析 mul & div expression
 * @return 解析到的 ast::Expr 结点指针
 */
ast::ExprPtr
Parser::parseMulExpr()
{
  // MulExpr -> Factor ([* | / | %] Factor)*

  ast::ExprPtr lhs = parseFactor();
  while (check(TokenType::MUL) || check(TokenType::DIV) || check(TokenType::PERCENT)) {
    util::Position pos = cur.pos;

    TokenType op = cur.type;
    advance();

    ast::ExprPtr rhs = parseFactor();

    auto aexpr = std::make_shared<ast::AriExpr>(
      lhs, tokenType2AriOper(op), rhs // 注意结点挂载位置！！！
    );
    aexpr->pos = pos;
    builder.build(*aexpr);
    lhs = aexpr;
  } // end while

  return lhs;
}

/**
 * @brief  解析因子
 * @return 解析到的 ast::Expr 结点指针
 */
ast::ExprPtr
Parser::parseFactor()
{
  // Postfix projections bind more tightly than all prefix operators.
  auto pos = cur.pos;
  if (check(TokenType::MINUS) || check(TokenType::BANG)) {
    using Op = ast::UnaryExpr::Op;
    auto op = check(TokenType::MINUS) ? Op::NEG : Op::NOT;
    advance();
    if (op == Op::NEG && check(TokenType::INT)
        && !checkAhead(TokenType::DOT) && !checkAhead(TokenType::LBRACK)) {
      // Parse the sign with the digits so from_chars accepts INT32_MIN.
      cur.value.insert(cur.value.begin(), '-');
      cur.pos = pos;
      return parseElement();
    }
    auto unary = std::make_shared<ast::UnaryExpr>(op, parseFactor());
    unary->pos = pos;
    builder.build(*unary);
    return unary;
  }
  if (check(TokenType::AMP) || check(TokenType::ANDAND) || check(TokenType::MUL)) {
    using Op = ast::RefExpr::Op;
    auto op = Op::DEREF;
    if (matchAmp()) {
      op = match(TokenType::MUT) ? Op::BORROW_MUT : Op::BORROW;
    } else {
      advance();
    }
    auto ref = std::make_shared<ast::RefExpr>(op, parseFactor());
    ref->pos = pos;
    builder.build(*ref);
    return ref;
  }

  auto expr = parseElement();
  while (check(TokenType::LBRACK) || check(TokenType::DOT)) {
    if (check(TokenType::LBRACK)) {
      expr = parseArrAcc(expr);
    } else {
      expr = parseTupAcc(expr);
    }
  }
  return expr;
}

/**
 * @brief  解析数组元素
 * @return 解析到的 ast::Expr 结点指针
 */
ast::ExprPtr
Parser::parseArrElems()
{
  // ArrayElems -> [ Expr (, Expr)* ]

  util::Position pos = cur.pos;
  consume(TokenType::LBRACK, "Expect '['");

  std::vector<ast::ExprPtr> elems{};
  if (!check(TokenType::RBRACK)) {
    elems.push_back(parseExpr());
  }
  while (!check(TokenType::RBRACK)) {
    util::Position comma_pos = cur.pos;
    consume(TokenType::COMMA, "Expect ','");
    if (check(TokenType::RBRACK)) {
      reporter.report(
        err::ParErrType::UNEXPECT_TOKEN,
        "考虑删除这个 ','",
        comma_pos,
        ","
      );
      break;
    }
    elems.push_back(parseExpr());
  } // end while
  advance();

  auto aelems = std::make_shared<ast::ArrElems>(elems);
  aelems->pos = pos;
  builder.build(*aelems);

  return aelems;
}

/**
 * @brief  解析元组元素
 * @return 解析到的 ast::Expr 结点指针
 */
ast::ExprPtr
Parser::parseTupElems()
{
  // TupleElems -> ( (Expr , TupleElem)? )
  // TupleElem -> epsilon | Expr (, Expr)*

  util::Position pos = cur.pos;
  consume(TokenType::LPAREN, "Expect '('");

  bool is_tuple_elem = false;
  std::vector<ast::ExprPtr> elems{};

  while (!check(TokenType::RPAREN)) {
    elems.push_back(parseExpr());

    util::Position comma_pos = cur.pos;
    if (!check(TokenType::COMMA)) {
      break;
    }
    advance();

    is_tuple_elem = true;

    if (elems.size() > 1 && check(TokenType::RPAREN)) {
      reporter.report(
        err::ParErrType::UNEXPECT_TOKEN,
        "考虑删除这个 ','",
        comma_pos,
        ","
      );
    } // end if
  } // end while

  consume(TokenType::RPAREN, "Expect ')'");
  auto cnt = elems.size();

  if (0 == cnt) {
    auto bexpr = std::make_shared<ast::BracketExpr>(std::nullopt);
    bexpr->pos = pos;
    builder.build(*bexpr);

    return bexpr;
  } // end if

  if (!is_tuple_elem) {
    // 单个表达式没有逗号不是元组，而是普通括号表达式
    auto bexpr = std::make_shared<ast::BracketExpr>(elems[0]);
    bexpr->pos = pos;
    builder.build(*bexpr);
    return bexpr;
  } // end if

  auto telems = std::make_shared<ast::TupElems>(elems);
  telems->pos = pos;
  builder.build(*telems);
  return telems;
}

/**
 * @brief  解析元素
 * @return 解析到的 ast::Expr 结点指针
 */
ast::ExprPtr
Parser::parseElement()
{
  if (check(TokenType::LBRACE)) {
    return parseExpr();
  }
  if (check(TokenType::LBRACK)) {
    return parseArrElems();
  }
  if (check(TokenType::LPAREN)) {
    return parseTupElems();
  }
  if (check(TokenType::ID) && checkAhead(TokenType::LPAREN)) {
    return parseCallExpr();
  }

  util::Position pos = cur.pos;
  if (check(TokenType::TRUE) || check(TokenType::FALSE)) {
    // Number 只存整数，用类型区分布尔字面量和整数 0、1。
    auto num = std::make_shared<ast::Number>(check(TokenType::TRUE));
    num->pos = pos;
    num->type.type = type::TypeFactory::BOOL_TYPE;
    advance();
    builder.build(*num);
    return num;
  }

  if (check(TokenType::INT)) {
    auto num = std::make_shared<ast::Number>(parseInt());
    num->pos = pos;
    builder.build(*num);
    return num;
  }

  // Value -> BracketExpr | CallExpr | Variable
  auto [name, varpos] = parseID();
  auto var = std::make_shared<ast::Variable>(name);
  var->pos = varpos;
  builder.build(*var);
  return var;
}

ast::CallExprPtr
Parser::parseCallExpr()
{
  // CallExpr -> <ID> ( ArgList )

  auto [name, pos] = parseID();

  consume(TokenType::LPAREN, "Expect '('");

  // ArgList -> Expr (, Expr)* | epsilon
  std::vector<ast::ExprPtr> argv{};
  while (!check(TokenType::RPAREN)) {
    argv.push_back(parseExpr());

    if (check(TokenType::RPAREN)) {
      break;
    }

    util::Position comma_pos = cur.pos;
    consume(TokenType::COMMA, "Expect ','");

    if (check(TokenType::RPAREN)) {
      reporter.report(
        err::ParErrType::UNEXPECT_TOKEN,
        "考虑删除这个 ','",
        comma_pos,
        ","
      );
    }
  }
  consume(TokenType::RPAREN, "Expect ')'");

  auto cexpr = std::make_shared<ast::CallExpr>(name, argv);
  cexpr->pos = pos;
  builder.build(*cexpr);
  return cexpr;
}

// Branch symbols are local to the body. Keep its control-flow context for IR.
ast::StmtBlockExprPtr
Parser::parseBranchBody()
{
  scope_exit leave([this] { builder.ctx->exitSymtabScope(); });
  return parseStmtBlockExpr();
}

ast::IfExprPtr
Parser::parseIfExpr()
{
  // IfExpr -> if Expr StmtBlockExpr ElseClause

  util::Position pos = cur.pos;
  consume(TokenType::IF, "Expect 'if'");

  ast::ExprPtr cond = parseExpr();

  builder.ctx->enterIf();
  scope_exit leave([this] { builder.ctx->exitCtxScope(); });

  auto body = parseBranchBody();
  if (body->type.type != type::TypeFactory::UNIT_TYPE) {
    builder.ctx->setCurCtxSymbol(builder.ctx->produceTemp(pos, body->type.type));
  }

  // ElseClause -> else if Expr StmtBlockExpr ElseClause
  //             | else StmtBlockExpr
  //             | epsilon
  std::vector<ast::ElseClausePtr> elses{};
  while (check(TokenType::ELSE)) {
    bool end = !checkAhead(TokenType::IF);
    elses.push_back(parseElseClause());
    if (end) {
      break;
    }
  }

  auto iexpr = std::make_shared<ast::IfExpr>(cond, body, elses);
  iexpr->is_ctlflow = true;
  iexpr->symbol = builder.ctx->getCurScope().val.value_or(nullptr);
  iexpr->pos = pos;
  builder.build(*iexpr);
  return iexpr;
}

ast::ElseClausePtr
Parser::parseElseClause()
{
  // ElseClause -> else (if Expr)? StmtBlockExpr

  util::Position pos = cur.pos;
  consume(TokenType::ELSE, "Expect 'else'");

  // (if Expr)?
  std::optional<ast::ExprPtr> cond = std::nullopt;
  if (match(TokenType::IF)) {
    cond = parseExpr();
  }

  builder.ctx->enterElse();
  scope_exit leave([this] { builder.ctx->exitCtxScope(); });
  auto body = parseBranchBody();

  auto else_clause = std::make_shared<ast::ElseClause>(cond, body);
  else_clause->pos = pos;
  builder.build(*else_clause);
  return else_clause;
}

ast::WhileLoopExprPtr
Parser::parseWhileLoopExpr()
{
  // WhileLoopExpr -> while Expr StmtBlockExpr

  util::Position pos = cur.pos;
  consume(TokenType::WHILE, "Expect 'while'");

  ast::ExprPtr cond = parseExpr();

  builder.ctx->enterWhile();
  scope_exit leave([this] { builder.ctx->exitScope(); });

  auto body = parseStmtBlockExpr();

  auto while_loop = std::make_shared<ast::WhileLoopExpr>(cond, body);
  while_loop->is_ctlflow = true;
  while_loop->pos = pos;
  builder.build(*while_loop);
  return while_loop;
}

ast::ForLoopExprPtr
Parser::parseForLoopExpr()
{
  // ForLoopExpr -> for (mut)? <ID> in Iterable StmtBlockExpr

  util::Position declpos = cur.pos;
  consume(TokenType::FOR, "Expect 'for'");

  auto [mut, name, varpos] = parseInnerVarDecl();

  consume(TokenType::IN, "Expect 'in'");
  auto pos = cur.pos;
  auto first = parseExpr();
  auto end = match(TokenType::DOTS) ? parseExpr() : nullptr;

  // Resolve the iterable before introducing a potentially shadowing binding.
  builder.ctx->enterFor();
  scope_exit leave([this] { builder.ctx->exitScope(); });
  auto elemtype = !end && type::TypeFactory::isArray(first->type.type)
    ? first->type.type->getElemType() : type::TypeFactory::INT_TYPE;
  auto var = builder.ctx->declareVar(name, mut, true, elemtype, varpos);
  builder.ctx->setCurCtxSymbol(var);

  ast::ExprPtr iterexpr;
  if (end) {
    auto range = std::make_shared<ast::RangeExpr>(first, end);
    range->pos = pos;
    builder.build(*range);
    iterexpr = range;
  } else {
    auto iter = std::make_shared<ast::IterableVal>(first);
    iter->pos = pos;
    builder.build(*iter);
    iterexpr = iter;
  }
  auto body = parseStmtBlockExpr();

  auto for_loop =
    std::make_shared<ast::ForLoopExpr>(mut, name, iterexpr, body);
  for_loop->binding = var;
  for_loop->is_ctlflow = true;
  for_loop->pos = declpos;

  builder.build(*for_loop);
  return for_loop;
}

ast::LoopExprPtr
Parser::parseLoopExpr()
{
  // LoopExpr -> loop StmtBlockExpr

  util::Position declpos = cur.pos;
  consume(TokenType::LOOP, "Expect 'loop'");

  builder.ctx->enterLoop();
  scope_exit leave([this] { builder.ctx->exitScope(); });
  auto body = parseStmtBlockExpr();

  auto loopexpr = std::make_shared<ast::LoopExpr>(body);
  loopexpr->is_ctlflow = true;
  loopexpr->pos = declpos;
  builder.build(*loopexpr);
  return loopexpr;
}

} // namespace par
