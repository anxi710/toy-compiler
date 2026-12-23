# Toy Compiler

[![Continuous Integration](https://github.com/anxi710/toy-compiler/actions/workflows/c-cpp.yml/badge.svg)](https://github.com/anxi710/toy-compiler/actions/workflows/c-cpp.yml) [![C++ Version](https://img.shields.io/badge/C%2B%2B-26-blue.svg)](https://en.cppreference.com/w/cpp/26.html) ![clang++ 23.1.8](https://img.shields.io/badge/clang++-23.1.8-brightgreen?logo=llvm)

> This is a rust-like compiler implemented in c++.
>
> 同济大学 2024-2025 学年暑期 **编译原理课程设计** 作业

项目部分基于该学年第二学期的 **编译原理** 课程作业，点击[这里](https://github.com/anxi710/compiler-principle-project)查看更多信息。

## 项目简介

本项目使用现代 `C++` 实现了一个从类 `Rust` 语言到 `RV64IM` 汇编的编译器。按照编译的执行逻辑，将整个编译器分为了 *preprocess*, *lexer*, *parser*, *semantic check*, *IR builder* 和 *code generate* 六个模块。除此之外，为支持各模块内部的功能实现，还设计了 *AST*, *symbol table*, *type system*, *compiler driver* 和 *error reporter* 五个模块。

使用 `--ir` 输出四元式中间代码，使用 `--asm` 输出 `RV64IM` 汇编。两个选项可以同时使用。默认关闭 IR 优化（`-O0`）。`-O`、`-O1` 和 `--opt` 等价，在输出 IR 或生成汇编前执行常量折叠、传播和死代码消除等优化。

### 语言与诊断

- 顶层可混排 `fn`、`struct` 和 `enum`。第一遍收集函数签名和类型定义，第二遍解析函数体，支持前向调用、相互递归和类型前向引用。按值递归的类型会报错，引用可打断递归。
- 支持 `i32`、`bool`、`()`、数组、元组、结构体和枚举。整数运算包括 `%` 和一元 `-`。布尔运算包括 `!`、`==`、`!=` 和短路求值的 `&&`、`||`。
- 结构体字面量按名称初始化字段，可调整书写顺序。用 `s.x` 读写字段。枚举支持无载荷成员和元组载荷。`match` 检查分支类型、重复模式和穷尽性。整数匹配必须有 `_`，布尔值和枚举也可逐项列全。
- `&`、`&mut` 和 `*` 分别支持共享借用、可变借用和解引用。支持 `&mut T` 到 `&T` 的共享再借用。借用检查器检测冲突和悬垂引用，对部分局部引用在最后使用后结束借用（NLL-lite）。
- 语法错误后，解析器在语句或顶层声明边界恢复。未使用的局部变量、不可达语句和常量除零/取余零会触发警告。支持 `-w`（`--no-warnings`）、`-Wno-unused`、`-Wno-unreachable`、`-Wno-div-by-zero` 和 `-Werror` 控制警告行为（被抑制的警告不会被 `-Werror` 升级为错误）。

```rust
fn score(msg: Message) -> i32 {
    match msg {
        Message::Empty => 0,
        Message::At(p) => p.x + p.y,
    }
}
enum Message { Empty, At(Point) }
struct Point { x: i32, y: i32 }
fn main0() -> i32 { score(Message::At(Point { y: 8, x: 12 })) }
```

与课程设计 PDF 第 3.3 节不同，这里沿用 Rust 的单元类型 `()`。即使 `a` 没有显式返回值，`let x = a();` 也合法，`x` 的值为 `()`。对于第 8.2 节的数组越界示例，已将编译期可确定的常量下标越界报为 `OutOfBoundsAccess`，动态下标越界仍在运行时触发 `ebreak`。

### 代码生成与调用约定

`-O` 启用跨基本块的常量和复制传播、公共子表达式消除（CSE）、循环不变量外提（LICM）、自尾递归消除、小型叶函数内联及死代码消除。后端依据控制流图和活跃变量分析做线性扫描寄存器分配，并对汇编做窥孔优化。

`for` 在进入循环时保存范围边界或数组副本。循环计数器独立于循环变量。数组遍历的循环头已检查上界，因此编译器生成的取元素指令省去重复检查（BCE）。用户写的动态下标仍检查边界，越界触发 `ebreak`。合法常量下标直接按偏移访问。

后端遵循 RV64 LP64 整数调用约定。前 8 个参数槽使用 `a0` 至 `a7`，其余走栈。数组、元组、结构体和枚举递归按自然对齐布局，包含尾部填充。大小不超过 16 字节的聚合值占至多两个参数槽，返回时使用 `a0` 或 `a0`、`a1`。更大的聚合值按地址传递，返回时调用方在 `a0` 传入隐藏结果指针（`sret`），显式参数从 `a1` 开始。

枚举以 4 字节的 `i32` 保存从 0 开始的成员序号，之后按所有载荷的最大对齐要求放置联合体。无载荷枚举占 4 字节。运行测试使用 C 结构体及带标签的联合体验证互操作。与 C 对接时，本编译器的 `bool` 用 4 字节整数表示。

## 构建与测试

`make all` 优先使用 Clang（`clang++`），找不到时使用 GCC（`g++`）。编译器和标准库需支持项目使用的 C++26 特性。也可以用 `make CXX=g++` 指定 GCC。

```sh
make all
./build/toy_compiler --ir --asm -O -i test/6-2.rs
make test
make test-asan
make test-rv64
```

`make test` 使用 Python 3 检查退出码、错误诊断、IR 和汇编输出，并比较优化选项的结果。它不执行汇编，无需 RISC-V 工具链。

`make test-asan` 在 `build/asan` 中单独构建编译器，启用 AddressSanitizer、泄漏检测和 UndefinedBehaviorSanitizer，然后运行同一组测试。

`make test-rv64` 分别执行默认和 `-O` 生成的代码，检查返回值、聚合缓冲区和寄存器保存情况。汇编优先使用 `llvm-mc`，也可通过 `ctypes` 调用 `libLLVM`。链接优先使用 `ld.lld`，也可使用 `rust-lld`。默认运行所有可用的模拟器（Python 包 `unicorn` 和 `qemu-riscv64`），其中 Unicorn 还检查数组越界的 `ebreak` 陷阱。

缺少汇编器、链接器或所需模拟器时，脚本提示并跳过测试。可用 `--backend auto|unicorn|qemu|both` 选择模拟器。若要求两者都运行且缺少工具时返回失败，执行：

```sh
python3 scripts/run_rv64_tests.py --backend both --require-runtime
```

`python3 scripts/fuzz_diff.py --seed 42 --count 200 --backend unicorn` 用 Python 对照两种优化级别的 RV64 结果，覆盖整数边界、带副作用的短路求值、相互递归、结构体传参和枚举匹配。可改用 `--backend qemu`，或加 `--rustc` 同时对照 Rust。Rust 端用辅助函数模拟 RV64 除零和溢出时的除法、余数语义。

GitHub Actions 在 `ubuntu-latest` 运行器的 `archlinux:latest` 容器中用 Clang 和 GCC 构建、测试调试版和发布版。Clang 任务还运行 `make test-asan`、两种模拟器和 `riscv-asm` 示例。

### 运行示例

[`examples/showcase.rs`](examples/showcase.rs) 依次移动或镜像一个点，用每一步到原点的曼哈顿距离计算校验和。分别用默认选项和 `-O` 编译后，`main0()` 在 QEMU 上均返回 156。给 Rust 补上打印结果的入口后，`rustc 1.100.1` 也得到 156。

```sh
./build/toy_compiler --asm -O -i examples/showcase.rs -o build/showcase
make -C riscv-asm SRC=../build/showcase.s EXPECTED=156
{ cat examples/showcase.rs; echo 'fn main() { println!("{}", main0()); }'; } | rustc -o build/showcase -
./build/showcase
```

### 优化前后对比

运行 `python3 scripts/bench.py` 可复现下表，每格依次为 `-O0 / -O`。IR 按四元式输出行计数，RV64 按汇编指令行计数（含伪指令），`mv` 和 `j` 单独列出。Executed 统计 Unicorn 从 `main0()` 或 `probe()` 入口到返回实际执行的指令，包含被调函数。缺少入口、Unicorn、`llvm-mc` 或 `ld.lld` 时该列显示 `-`。

| Case                 |        IR |      RV64 |      mv |       j |  Executed |
|----------------------|----------:|----------:|--------:|--------:|----------:|
| test/all_in_one.rs   |     87/50 |     87/66 |    10/5 |     5/4 |   139/116 |
| test/6-2.rs          |      40/7 |     45/15 |     4/0 |     0/0 |         - |
| examples/showcase.rs |   113/105 |   264/264 |   17/17 |     4/4 | 1138/1138 |
| Global propagation   |      20/7 |     24/19 |     2/1 |     1/0 |     33/27 |
| CSE                  |     18/15 |     19/17 |     2/2 |     1/1 |   185/169 |
| LICM                 |     19/18 |     26/26 |     3/3 |     1/1 |   307/277 |
| Helper inlining      |     18/18 |     30/25 |     3/2 |     1/1 |   272/169 |
| Tail call (sum_acc)  |     15/14 |     22/23 |     2/3 |     1/2 |  1319/819 |
| Array for (BCE)      |     14/14 |     44/44 |     2/2 |     1/1 |   173/173 |

`sum_acc` 消除尾递归后，汇编多了 1 条指令，但实际少执行 500 条。数组 `for` 循环在两种模式下都省去重复的边界检查。

---

为何称之为现代：

```cpp
template <typename... Vecs>
  requires (std::same_as<std::decay_t<Vecs>, std::vector<IRQuadPtr>> && ...)
auto concatIrcode(Vecs&&... vecs) -> std::vector<IRQuadPtr> {
  return std::views::concat(std::forward<Vecs>(vecs)...)
    | std::ranges::to<std::vector>();
}

template <typename T>
concept HasIRCode = requires(const T &node) {
  { node->ircode } -> std::convertible_to<std::vector<IRQuadPtr>>;
};

template <std::ranges::range ASTNodeRange>
  requires HasIRCode<std::ranges::range_value_t<ASTNodeRange>>
auto extractIrcodeAndConcat(const ASTNodeRange &nodes) -> std::vector<IRQuadPtr> {
  return nodes
    | std::views::transform([](const auto &node) {
        return node->ircode;
      })                              // transform
    | std::views::join                // flatten
    | std::ranges::to<std::vector>(); // collect
}
```

本项目使用了变长参数模板、移动语义、完美转发、concept、if constexpr 和函数式编程范式等大量现代 `C++` 引入的新特性。旨在尝试利用这些新特性编写更加高效、简洁与优雅的代码。

---

从 C 调用返回标量的函数：

```c
extern int main0();

int
main()
{
  int ret_val = main0();
  printf("return value = %d\n", ret_val);

  return ret_val;
}
```

生成的 `RV64IM` 汇编代码可以使用 `riscv64-linux-gnu-gcc` 与上述 `C` 代码编译链接为一个可执行程序，并且在 `QEMU` 模拟的 `RISC-V 64` 机器上正常运行。这说明生成的汇编代码遵守了基本的栈对齐、寄存器保存、返回值放置等函数调用约定。

`make -C riscv-asm` 优先运行已有的 `riscv-asm/output.s`。若该文件不存在，则编译 `test/all_in_one.rs` 并用 `qemu-riscv64` 检查 `main0()` 的退出码是否为 20。缺少交叉 GCC 或静态库 `libc.a` 时，脚本使用 `llvm-mc` 和 `ld.lld` 构建无需 C 库的程序。可用 `SRC=文件名.s` 和 `EXPECTED=退出码` 指定其他输入和预期结果。

## 文件组织说明

```shell
.
├── docs
│   └── 【Rust版】课程设计.pdf
├── examples
│   └── showcase.rs # 路径校验和示例
├── Makefile     # 构建文件
├── note         # 部分设计笔记
├── README.md
├── reference    # 参考资料
│   ├── compiler # 编译器设计相关
│   ├── llvm     # LLVM IR
│   ├── riscv    # RISC-V 汇编
│   └── x86_64   # x86_64 汇编
├── report       # 设计报告
├── riscv-asm
│   ├── main.c   # 调用生成的汇编中的函数，并打印返回值
│   ├── start.s  # 无需 C 库的入口
│   └── Makefile # ELF 构建和 QEMU 启动脚本
├── scripts
│   ├── bench.py # IR、汇编及动态指令计数
│   ├── fuzz_diff.py # 随机差分测试
│   ├── run_tests.py # 编译器回归测试
│   └── run_rv64_tests.py # RV64 运行测试
├── src
│   ├── ast      # AST 结点和 visitor 声明
│   ├── codegen  # 代码生成
│   ├── compiler # 编译器驱动
│   ├── error    # 错误报告器
│   ├── generate_accept.pl # 自动生成 AST 结点的 accept 函数
│   ├── ir       # 中间代码生成
│   ├── lexer    # 词法分析器
│   ├── main.cpp # 程序入口
│   ├── parser   # 语法分析器
│   ├── preproc  # 预处理器
│   ├── semantic # 语义检查器
│   ├── symtab   # 符号表
│   ├── type     # 类型系统
│   └── util     # 工具函数
└── test         # 测试文件
```

## 补充

本项目中的所有书籍资料仅供自学使用，设计文档中的所有思考仅代表我当时的看法，代码实现中的所有策略和技巧仅代表本人当时的编码水平，本人保留自省的权利。
