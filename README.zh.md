# GTLang V2

**GTLang V2 是一门静态类型、编译型、表达式导向的编程语言，原生支持中文标识符。**
编译器自包含（C99，零第三方依赖）：纯 C 后端（LIR → C → 内嵌四目标 TinyCC）、COFF/ELF 写出、
PE/ELF 链接器、**内嵌 NASM 发行版**（双端多架构汇编：Windows/Linux 宿主 × 32/64 位目标）；
不依赖 LLVM、系统 ld、libc 或外部汇编器。

> 🚧 **开发中。** 目前已完成纯 C 后端（四目标、PE/ELF 双端）与 GTLang 语法子集前端。

中文 | [English](README.md)

---

## 状态

| 项目 | 状态 |
| --- | --- |
| 后端（LIR → C → 内嵌 TCC → 自带链接器） | ✅ x86_64-win64 / x86_64-linux / i686-win32 / i686-linux |
| 汇编（内嵌 NASM 发行版 + 内联 `asm {}`） | ✅ 双端宿主 × 32/64 位目标，`gtc asm` 与运行时桩共用 |
| 前端（词法/语法/类型检查/LIR） | 🚧 语法子集（见下），其余构造给出 E00x 诊断 |
| 查看器与多目标链接 | ✅ `gtc inspect` / `gtc link` |
| 内嵌 TinyCC | ✅ `gtc cc`（Windows/Linux） |
| 单元测试与双端 CI | ✅ `tools/run_tests.sh`、GitHub Actions |
| 许可证 | ✅ MIT |

## 命令

```text
gtc build <src.gt> -o <out> [--target=<id>]   编译并链接为 PE32+/PE32 或静态 ELF64/ELF32
                                              裸机镜像：--target=i686-none / x86_64-none
gtc check <src.gt>                            词法/语法/类型/LIR 校验
gtc inspect <obj|exe>                         查看段/符号/重定位/导入/程序头
gtc link <a.o> ... -o <out> [--entry=<sym>]   多目标文件链接
gtc asm <file.asm> -o <out.bin> [--bits=32|64]  用内嵌 NASM 发行版汇编为平铺机器码
gtc cc [-c] <file.c> [-o <out>]               内嵌 TCC 编译 C
gtc targets | doctor | help | --version       环境与目标信息
```

## 裸机系统（OS 开发）

`--target=i686-none` / `--target=x86_64-none` 产出可直接交给引导器的静态 ELF 镜像（基址 `0x100000`）：

- **32 位**：带 Multiboot v1 头（文件偏移 4KB，magic `0x1BADB002`），可被 GRUB 或
  `qemu-system-i386 -kernel` 直接加载启动；`_start` 设置 16KB 栈后调用 `main`，返回后 `cli; hlt` 停机。
- **64 位**：纯 ELF64，需已进入 long mode 的 loader 跳转 `_start`。
- **无 OS / 无 libc / 无系统调用**：`put`/`print` 直接写 COM1 串口（115200 8N1），可用于调试输出。
- **裸机内建**：`outb(port, v)`、`inb(port)`、`cli()`、`sti()`、`hlt()`（仅在 `*-none` 目标可用）。
- 内存：栈 16KB + 1MB 静态堆（`gt_alloc`），列表/字符串等标准库可直接使用。

```gt
fn main() -> i64 {
    put("hello, bare metal")
    outb(0x80, 0x41)          // POST 端口，无副作用
    if (inb(0x3FD) & 0x20) != 0 {
        put("uart ready")
    }
    return 0
}
```

```bash
gtc build boot.gt --target=i686-none -o boot.elf
qemu-system-i386 -kernel boot.elf -serial stdio -display none
```

CI 在 Linux runner 上安装 QEMU 实际启动 32 位镜像并断言串口输出；Windows 侧验证双架构镜像构建与形态。

## 当前语法子集

- 顶层：`fn`、`const`、`import`（`import` 目前仅解析不加载）；`pub` 可写。
- 类型：`i64`/`int`（及整型别名）、`bool`、`str`/`string`、`void`（`-> !` 等价 void）；函数返回类型缺省为 `i64`。
- 变量：`x := v`、`let [mut] x [: T] = v`、`const K = v`、裸赋值自动声明、复合赋值与 `++/--`。
- 控制流：`if/elif/else`、`while`、`loop [N]`、`for i in a..b`、`break`、`continue`、`return`。
- 表达式：整数字面量（十/十六/二/八进制、`_` 分隔）、字符串字面量（UTF-8，支持常用转义）、字符字面量、
  `true/false`、调用、括号、一元 `- ! ~`、算术 `+ - * / // %`、比较、逻辑 `&& ||`（短路）、位运算与移位、
  三元 `a if cond else b`、`if` 表达式。
- 输出：`put(x)` 打印后换行、`print(x)` 不换行；支持 `int`/`bool`/`str`（PE 走 WriteFile，ELF 走 write 系统调用）。
- 诊断：E001 词法、E002 语法、E004 暂不支持的类型/字面量、E101/E102 未定义、E201/E202/E203/E204/E205 类型与可变性、E303 循环外 break/continue、E405 put/print 参数类型。

已实现（细节见 [docs/GTLang_语法与特性大全.md](docs/GTLang_语法与特性大全.md)）：浮点、decimal、
结构体/枚举/元组、trait/impl/dyn、match 与模式、闭包、泛型、Option/Result 与异常、容器（list/set/map）、
字符串扩展、模块 import、运算符重载、内联 `asm {}`；尚未实现：借用检查与所有权、部分并发原语。

更多语义细节见 [docs/GTLang_语法与特性大全.md](docs/GTLang_语法与特性大全.md)（参考实现手册）。

上一代项目位于 [GotHCL458/GTlang](https://github.com/GotHCL458/GTlang)，现已**停止维护**。

---

## 许可证

本项目采用 [MIT 许可证](LICENSE)。
