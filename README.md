# Toy Compiler

[![Continuous Integration](https://github.com/anxi710/toy_compiler/actions/workflows/c-cpp.yml/badge.svg)](https://github.com/anxi710/toy_compiler/actions/workflows/c-cpp.yml) [![C++ Version](https://img.shields.io/badge/C%2B%2B-26-blue.svg)](https://en.cppreference.com/w/cpp/26.html) ![clang++ 20.1.8](https://img.shields.io/badge/clang++-20.1.8-brightgreen?logo=llvm)

> This is a rust-like compiler implemented in c++.
>
> 同济大学 2024-2025 学年暑期 **编译原理课程设计** 作业

项目部分基于该学年第二学期的 **编译原理** 课程作业，点击[这里](https://github.com/anxi710/compiler-principle-project)查看更多信息。

## 项目简介

本项目使用现代 `C++` 实现了一个从类 `Rust` 语言到 `RV64IM` 汇编的编译器。按照编译的执行逻辑，将整个编译器分为了 *preprocess*, *lexer*, *parser*, *semantic check*, *IR builder* 和 *code generate* 六个模块。除此之外，为支持各模块内部的功能实现，还设计了 *AST*, *symbol table*, *type system*, *compiler driver* 和 *error reporter* 五个模块。

使用 `--ir` 输出四元式中间代码，使用 `--asm` 输出 `RV64IM` 汇编。两个选项可以同时使用。

前后端均支持函数、控制流、`i32`、`bool`、数组和元组（8.1 至 9.2），尚未实现《Rust 版课程设计》中的 6.2 借用与引用。其中标量函数调用遵循基本 `RV64` Linux ABI；聚合类型参数按地址传入并在被调用方栈帧拷贝，聚合返回值目前通过调用方在 `t3` 提供的缓冲区返回（属编译器内部约定）。

## 构建与测试

`make all` 优先使用 Clang（`clang++`），找不到时使用 GCC（`g++`）。编译器和标准库需支持项目使用的 C++26 特性。也可以用 `make CXX=g++` 指定 GCC。

```sh
make all
./build/toy_compiler --ir --asm -i test/7-2.rs
make test
```

`make test` 使用 Python 3 运行 `scripts/run_tests.py`，检查输出文件、退出码和错误诊断。测试不执行生成的汇编，无需 RISC-V 工具链或 QEMU。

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

为何说生成的代码符合基本的 `RISC-V Linux ABI` 规范：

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
│   └── Makefile # ELF 构建和 QEMU 启动脚本
├── scripts
│   └── run_tests.py # 回归测试脚本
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
