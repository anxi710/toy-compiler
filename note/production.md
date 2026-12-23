# 产生式

**0.1 变量声明内部**:

- InnerVarDecl -> "mut" "\<ID\>"

**0.2 类型**:

- Type -> "i32" | "()" | "bool"
  - Tips: () 是基础类型 unit type

**0.3 可赋值元素**:

- AssignElem -> Variable
- Variable -> "\<ID\>"

**1.1 基础程序**:

- Prog -> (Decl)*
- Decl -> FuncDecl
- Expr -> StmtBlockExpr
- FuncDecl -> FuncHeaderDecl StmtBlockExpr
- FuncHeaderDecl -> "fn" "\<ID\>" "(" Args ")"
- Args -> $\epsilon$
- StmtBlockStmt -> _{_ (Stmt)* _}_
- Stmt -> $\epsilon$

**1.2 语句（前置规则 1.1）**:

- Stmt -> EmptyStmt
- EmptyStmt -> ";"

**1.3 返回语句（前置规则 1.2）**:

- Expr -> RetExpr
- RetExpr -> "return"

**1.4 函数输入（前置规则 0.1, 0.2, 1.1）**:

- Args -> Arg ("," Arg)*
- Arg -> InnerVarDecl ":" Type

**1.5 函数输出（前置规则 0.2, 1.1, 1.3, 3.1）**:

- FuncHeaderDecl -> "fn" "\<ID\>" "(" Args ")" "->" Type
- RetExpr -> "return" Expr

**2.1 变量声明语句（前置规则 0.1, 0.2, 1.2）**:

- Stmt -> VarDeclStmt
- VarDeclStmt -> "let" InnerVarDecl (":" Type)? ";"

**2.2 赋值语句（前置规则 0.3, 1.2, 3.1）**:

- Stmt -> ExprStmt
- ExprStmt -> Expr ( ";" )?
- Expr -> AssignExpr
- AssignExpr -> AssignElem "=" Expr

**2.3 变量声明赋值语句（前置规则 0.1, 0.2, 1.2, 3.1）**:

- VarDeclStmt -> "let" InnerVarDecl (":" Type)? ( "=" Expr)? ";"

**3.1 基本表达式（前置规则 0.3）**:

- Expr -> CmpExpr
- CmpExpr -> AriExpr
- AriExpr -> Item
- Item -> Factor
- Factor -> Element
- Element -> "\<NUM\>" | AssignElem | BracketExpr
- BracketExpr -> "(" Expr ")"

**3.2 表达式增加计算和比较（前置规则 3.1）**:

- CmpExpr -> CmpExpr ["<" | "<=" | ">" | ">=" | "==" | "!="] AriExpr
- AriExpr -> AriExpr [+ | -] Item
- Item -> Item [* | /] Factor

**3.3 函数调用（前置规则 3.1）**:

- Element -> CallExpr
- CallExpr -> "\<ID\>" "(" ArgList ")"
- ArgList -> Expr ("," Expr)* | $\epsilon$

**4.1 选择结构（前置规则 1.2, 3.1）**:

- Expr -> IfExpr
- IfExpr -> "if" Expr StmtBlockExpr ElseClause
- ElseClause -> "else" StmtBlockExpr | $\epsilon$

**4.2 增加 else if（前置规则 4.1）**:

- ElseClause -> "else" "if" Expr StmtBlockExpr ElseClause

**5.1 while 循环结构（前置规则 1.2, 3.1）**:

- Expr -> LoopExpr
- LoopExpr -> WhileLoopExpr
- WhileLoopExpr -> "while" Expr StmtBlockExpr

**5.2 for 循环结构（前置规则 5.1）**:

- LoopExpr -> ForLoopExpr
- ForLoopExpr -> "for" InnerVarDecl "in" Iterable
- Iterable -> Interval
- Interval -> Expr ".." Expr

**5.3 loop 循环结构（前置规则 5.1）**:

- LoopExpr -> "loop" StmtBlockExpr

**5.4 增加 break 和 continue（前置规则 5.1）**:

- Expr -> BreakExpr | ContinueExpr
- BreakExpr -> "break"
- ContinueExpr -> "continue"

**6.1 声明不可变变量（前置规则 0.2）**:

- InnerVarDecl -> "\<ID\>"

**6.2 借用和引用（前置规则 3.1, 6.1）**:

- Factor -> "&" ("mut")? Factor
- Type -> "&" ("mut")? Type

`&mut` - 可变引用；`&` - 不可变引用；`*` - 解引用

- Factor -> "*" Factor
- AssignElem -> "*" Factor

**7.1 函数表达式块（前置规则 1.2, 3.1）**:

**7.2 函数表达式块作为函数体**:

**7.3 选择表达式（前置规则 7.1）**:

**7.4 循环表达式（前置规则 7.1）**:

- BreakExpr -> "break" Expr

**8.1 数组（前置规则 0.2, 3.1）**:

- Type -> ArrayType
- ArrayType -> "[" Type ";" "\<NUM\>" "]"
- Factor -> ArrayElems
- ArrayElems -> "[" Expr ("," Expr)* "]" | $\epsilon$

**8.2 数组元素（前置规则 8.1）**:

- AssignElem -> ELement "[" Expr "]"
- Iterable -> Element

**9.1 元组（前置规则 0.2, 3.1）**:

- Type -> TupleType
- TupleType -> "(" Type "," TypeList ")"
- TypeList -> $\epsilon$ | $Type ("," Type)*
- Factor -> TupleAssign
- TupleAssign -> "(" (Expr "," TupleElems)? ")"
- TupleElems -> $\epsilon$ | Expr ("," Expr)"

**9.2 元组元素（前置规则 8.1）**:

- AssignElem -> "\<ID\>" "." "\<NUM\>"

**实际实现的产生式**：

- InnerVarDecl -> ("mut")? "\<ID\>"

- Type -> "i32" | "bool" | "\<ID\>" | ArrayType | "()" | TupleType | "&" ("mut")? Type
- ArrayType -> "[" Type ";" "\<NUM\>" "]"
- TupleType -> "(" Type "," TypeList ")"
- TypeList -> $\epsilon$ | Type ("," Type)*

- Prog -> (FuncDecl | StructDecl | EnumDecl)*
- StructDecl -> "struct" ID "{" (Field ("," Field)* ","?)? "}"
- Field -> ID ":" Type
- EnumDecl -> "enum" ID "{" Variant ("," Variant)* ","? "}"
- Variant -> ID ("(" Type ("," Type)* ","? ")")?

- FuncDecl -> FuncHeaderDecl StmtBlockExpr

- FuncHeaderDecl -> "fn" "\<ID\>" "(" Args ")" ("->" Type)?
- Args -> $\epsilon$ | Arg ("," Arg)*
- Arg -> InnerVarDecl ":" Type

- StmtBlockExpr -> "{" (Stmt)* "}"

- Stmt -> EmptyStmt | VarDeclStmt | ExprStmt

- EmptyStmt -> ";"
- RetExpr -> "return" (Expr)?
- VarDeclStmt -> "let" InnerVarDecl (":" Type)? ("=" Expr)? ";"

- ExprStmt -> Expr ( ";" )?

- Expr -> RetExpr | BreakExpr | ContinueExpr | AssignExpr | OrExpr | IfExpr | LoopExpr | WhileLoopExpr | ForLoopExpr | StmtBlockExpr

- AssignExpr -> AssignElem "=" Expr
- AssignElem -> Variable | ArrayAccess | TupleAccess | FieldAccess | "*" Factor
- ArrayAccess -> Value "[" Expr "]"
- TupleAccess -> Value "." "\<NUM\>"
- FieldAccess -> Value "." ID
- Value -> BracketExpr | CallExpr | Variable | ArrayElems | TupleElems | StructExpr | VariantExpr | MatchExpr | ArrayAccess | TupleAccess | FieldAccess
- StructExpr -> ID "{" (Init ("," Init)* ","?)? "}"
- Init -> ID ":" Expr
- VariantExpr -> ID "::" ID ("(" Expr ("," Expr)* ","? ")")?
- MatchExpr -> "match" Expr "{" Arm ("," Arm)* ","? "}"
- Arm -> Pattern "=>" Expr
- Pattern -> ID "::" ID ("(" Binding ("," Binding)* ","? ")")? | "_" | "-"? NUM | "true" | "false"
- Binding -> ("mut")? ID | "_"

块形式的分支体 `{ ... }` 后可省略逗号。每个分支单独绑定变量，`_` 不绑定。枚举和布尔值须逐项覆盖或使用 `_`，整数须使用 `_`。

- Variable -> "\<ID\>"
- CallExpr -> "\<ID\>" "(" ArgList ")"
- ArgList -> Expr ("," Expr)* | $\epsilon$

- OrExpr -> AndExpr ("||" AndExpr)*
- AndExpr -> CmpExpr ("&&" CmpExpr)*
- CmpExpr -> AddExpr (("<" | "<=" | ">" | ">=" | "==" | "!=") AddExpr)*
- AddExpr -> MulExpr (("+" | "-") MulExpr)*
- MulExpr -> Factor (("\*" | "/" | "%") Factor)*
- Factor -> Element | "&" ("mut")? Factor | ("\*" | "-" | "!") Factor
- ArrayElems -> "[" (Expr)? ("," Expr)* "]"
- TupleElems -> "(" (Expr "," TupleElem)? ")"
- TupleElem -> $\epsilon$ | Expr ("," Expr)*

- Element -> "\<NUM\>" | "true" | "false" | Value

- BracketExpr -> "(" Expr ")"

- IfExpr -> "if" Expr StmtBlockExpr ElseClause
- ElseClause -> "else" "if" Expr StmtBlockExpr ElseClause | "else" StmtBlockExpr | $\epsilon$

- LoopExpr -> WhileLoopExpr | ForLoopExpr | "loop" StmtBlockExpr
- WhileLoopExpr -> "while" Expr StmtBlockExpr

- ForLoopExpr -> "for" InnerVarDecl "in" Iterable StmtBlockExpr
- Iterable -> Interval | IterableVal
- Interval -> Expr ".." Expr
- IterableVal -> Expr

- BreakExpr -> "break" (Expr)?
- ContinueExpr -> "continue"

## 实现说明

- 6.2 的借用和解引用可嵌套，支持 `(*r).0`、`(*r)[i]` 等可赋值位置。支持共享再借用和部分局部引用的最后使用分析。取址、解引用读取和写入分别使用 `ADDR`、`LOAD`、`STORE`。
- 两个 `bool` 值只支持 `==` 和 `!=` 比较。`for` 遍历数组时按元素类型绑定循环变量，包括布尔值、数组、元组和引用。
- IR 默认不优化（`-O0`）。`-O`、`-O1` 或 `--opt` 启用常量折叠、传播和死代码消除。后端依据控制流图（CFG）和活跃变量分析进行线性扫描寄存器分配。
- RV64 LP64 前 8 个参数槽使用 `a0` 至 `a7`，其余走栈。至多 16 字节的聚合返回值使用 `a0` 或 `a0`、`a1`。更大的聚合值按地址传递，返回时使用隐藏结果指针（`sret`）。
- `make test` 检查编译结果和诊断。`make test-rv64` 用可用的 Unicorn 和 QEMU 执行默认及 `-O` 生成的代码，缺少工具时跳过。
