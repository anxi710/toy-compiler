# Toy Compiler

[![Continuous Integration](https://github.com/anxi710/toy-compiler/actions/workflows/c-cpp.yml/badge.svg)](https://github.com/anxi710/toy-compiler/actions/workflows/c-cpp.yml) [![C++ Version](https://img.shields.io/badge/C%2B%2B-26-blue.svg)](https://en.cppreference.com/w/cpp/26.html) ![clang++ 23.1.8](https://img.shields.io/badge/clang++-23.1.8-brightgreen?logo=llvm)

> This is a rust-like compiler implemented in c++.
>
> 同济大学 2024-2025 学年暑期 **编译原理课程设计** 作业

项目部分基于该学年第二学期的 **编译原理** 课程作业，点击[这里](https://github.com/anxi710/compiler-principle-project)查看更多信息。

## 项目简介

本项目使用现代 `C++` 实现了一个从类 `Rust` 语言到 `RV64IM` 汇编的编译器。按照编译的执行逻辑，将整个编译器分为了 *preprocess*, *lexer*, *parser*, *semantic check*, *IR builder* 和 *code generate* 六个模块。除此之外，为支持各模块内部的功能实现，还设计了 *AST*, *symbol table*, *type system*, *compiler driver* 和 *error reporter* 五个模块。

使用 `--ir` 输出四元式中间代码，使用 `--asm` 输出 `RV64IM` 汇编。两个选项可以同时使用。默认不优化（`-O0`）。`-O`、`-O1` 和 `--opt` 等价，在输出 IR 或生成汇编前执行常量折叠、传播和死代码消除等优化。

前后端支持函数、控制流、`i32`、`bool`、数组和元组。布尔值之间支持 `==` 和 `!=`。遍历数组时，`for` 循环变量的类型与元素类型一致，也可以是数组、元组或引用。6.2 借用与引用支持 `&`、`&mut` 和 `*`，按词法作用域检查借用冲突和悬垂引用，使用 `ADDR`、`LOAD` 和 `STORE` 四元式表示取址、读取和写入。

后端根据控制流图（CFG）和活跃变量分析结果，使用线性扫描算法分配寄存器。前 8 个参数槽使用 `a0` 至 `a7`，其余参数通过栈传递。数组和元组参数按地址传入，被调用方复制到自己的栈帧。返回数组或元组时，调用方将结果缓冲区的地址作为隐藏参数（`sret`）放入 `a0`，显式参数从 `a1` 开始。即使是 `(i32,)` 和 `[i32; 2]` 也使用这一约定，与标准 LP64 C 的小聚合寄存器返回方式不同。C 包装函数须显式传入结果指针作为首个参数。

## 构建与测试

`make all` 优先使用 Clang（`clang++`），找不到时使用 GCC（`g++`）。编译器和标准库需支持项目使用的 C++26 特性。也可以用 `make CXX=g++` 指定 GCC。

```sh
make all
./build/toy_compiler --ir --asm -O -i test/6-2.rs
make test
make test-rv64
```

`make test` 使用 Python 3 检查退出码、错误诊断、IR 和汇编输出，并比较优化选项的结果。它不执行汇编，无需 RISC-V 工具链。

`make test-asan` 在 `build/asan` 中单独构建编译器，启用 AddressSanitizer、泄漏检测和 UndefinedBehaviorSanitizer，然后运行同一组测试。

`make test-rv64` 分别执行默认和 `-O` 生成的代码，检查返回值、聚合缓冲区和寄存器保存情况。汇编优先使用 `llvm-mc`，也可通过 `ctypes` 调用 `libLLVM`。链接优先使用 `ld.lld`，也可使用 `rust-lld`。默认运行所有可用的模拟器（Python 包 `unicorn` 和 `qemu-riscv64`），其中 Unicorn 还检查数组越界的 `ebreak` 陷阱。

缺少汇编器、链接器或所需模拟器时，脚本提示并跳过测试。可用 `--backend auto|unicorn|qemu|both` 选择模拟器。若要求两者都运行且缺少工具时返回失败，执行：

```sh
python3 scripts/run_rv64_tests.py --backend both --require-runtime
```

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
