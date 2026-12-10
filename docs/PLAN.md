# GTLang V2 实施计划（C99 前端 · 自研 C 后端 · 依赖自包含 · 双平台）

> 基线版本：`gtc 0.0.1-d`（旧仓库 [GotHCL458/GTlang](https://github.com/GotHCL458/GTlang)，Rust 前端 + LLVM/clang 后端，仅 Windows x64）
> 本文"现状"结论均来自对旧仓库源码的实测盘点。
>
> **本版变更**：后端改为**自研 C 后端**（不再内嵌 TCC）；移除一切外部汇编器/链接器依赖（LLVM、clang、lld、GNU ld 均不参与用户程序构建）；Linux x64 作为一等测试平台。

---

## 1. 目标与边界

| 维度 | 要求 |
| --- | --- |
| 语法 | 与 `gtc 0.0.1-d` **完全一致**（词法、文法、标准库入口、CLI 习惯） |
| 内存模型 | **无所有权 / 无借用检查**；自动回收为**无全局暂停**的并发 GC |
| 平台 | Windows x64（PE/COFF，Win64 ABI）、Linux x64（ELF64，SysV ABI） |
| 定位 | 系统级：可控内存布局、C ABI 互操作、系统调用直连、静态可执行、运行时非强制 |
| 实现语言 | 编译器（前端 + 后端 + 链接器）**全部 C99** |
| 后端 | **自研**：自有 IR、x64 指令选择/寄存器分配/编码、COFF/ELF 目标文件写出、**自带链接器** |
| 依赖自包含 | `gtc` 为单文件可执行；运行时不依赖 libc/CRT/第三方库；产物只依赖操作系统本身 |
| 不依赖 | LLVM / clang / lld / TCC / 系统 `ld` / binutils（构建 `gtc` 只需 C 编译器） |
| 编译速度 | unity build 前端 + 分模块后端，`gtc` 自身构建秒级到十几秒级 |

非目标（首版）：32 位、AArch64、macOS；自举重写；对标 `clang -O2` 的完整优化器；动态链接 libc（后续可选）。

---

## 2. 现有基线盘点（实测）

| 组件 | 现状 | V2 处理 |
| --- | --- | --- |
| 编译驱动 | Rust crate `gtc_rust`（bin `gtc`），依赖 `ariadne` | **C99 重写**，第三方依赖清零（自研诊断输出） |
| 前端 | `lexer.rs`、`parser*.rs`、`ast.rs`、`diag.rs`、`module.rs`、`unparse.rs` | 逐模块移植为 C，保持语法与诊断行为 |
| 类型/语义 | `type/`（约 65 KB）、`sema/`（约 127 KB）、`unify.rs`、`mono.rs`、`hoist.rs` | 移植为 C，删除所有权判定 |
| 所有权检查 | `own/mod.rs`（约 31 KB，流敏感 NLL） | **删除** |
| 代码生成 | `codegen/`（约 224 KB，输出 LLVM IR 文本） | **重写**为自研 HIR→LIR→x64 |
| 优化 | `opt/`（约 69 KB，LLVM IR pass） | **重写**为自研 IR pass |
| 运行时 | `runtime/gt_rt.c`（73 KB）、`gc.c/gc.h` | API 形态作参照；**用 GTLang 重写**并作为内建源码编入 `gtc` |
| 并发框架 | `GTO/gto.c`（35 KB）→ `gto.dll` | 并入内建运行时，产出静态代码 |
| 标准库 | `gtlib/*.rs`（rustc cdylib）+ `*.c` | 改为 `.gt` 标准库，随 `gtc` 内嵌 |
| 随附 TCC | `tcc/`：预编译 32 位 `tcc.exe`/`libtcc.dll`（无源码） | **不再使用**，V2 完全自研后端 |
| 构建 | `build.bat`：`cargo` + `clang>=15` + `lld-link` | `gcc/MinGW` 编译 `gtc`；用户程序不经任何外部工具 |
| 测试 | `tests/*.rs` 大量集成用例（徽章称 827 通过） | 迁移为 golden 用例，双平台原生执行 |

---

## 3. 架构与关键决策

### 3.1 管线

```text
.gt 源码（UTF-8，中文标识符）
  └─ C99 前端：lexer → parser(AST) → sema/type → mono(单态化) → HIR(SSA, 类型化)
       └─ HIR 优化 pass：常量折叠 / DCE / 内联 / 分支简化 / LICM
            └─ LIR：虚拟寄存器、ABI 落地、显式栈帧与 safepoint
                 └─ x64 后端：指令选择 → 线性扫描寄存器分配 → 编码 → peephole
                      └─ 目标文件：COFF(x64) / ELF64 写出 + 重定位 + 符号表
                           └─ 自带链接器：PE 镜像 / 静态 ELF，生成可执行文件
```

### 3.2 关键决策（ADR 摘要）

- **D1 前端用 C99 重写。** 构建快、单语言栈、无外部依赖；旧 Rust 代码仅作行为参照。
- **D2 后端自研，全程 C。** 不内嵌 TCC、不生成 C 再借道其他编译器；自有 IR → x64 机器码 → COFF/ELF。
- **D3 自带链接器，产物自包含。**
  - Windows：生成 PE32+，自动生成 **导入表（IAT/ILT）**，只引用系统必然存在的 `kernel32.dll` 等；
  - Linux：生成 **静态 ELF64**，自有 `_start`，经 `syscall` 直连内核，**不链接 libc**；
  - 均不需要 `.lib`/`.a` 之外的任何系统链接器。
- **D4 运行时用 GTLang 编写并内嵌源码。** `gtrt`（分配器、GC、线程/通道、os 层）以 `.gt` 源码形式编入 `gtc`，编译用户程序时按需并入；避免"运行时对象需要外部 C 编译器"的循环依赖。
- **D5 依赖自包含。**
  - `gtc` 单文件，无动态库依赖（Windows 仅系统 DLL，Linux 全静态）；
  - 第三方代码零引入；诊断、容器、哈希表等基础设施自研（~3–5 KB/模块）；
  - 用户产物默认零运行时依赖；`--libc`（Linux 动态链接）作为后续可选项。
- **D6 GC：并发增量标记清扫，无全局 STW。**
  编译器生成 safepoint 与栈映射（指向位图 + 帧描述）；SATB 写屏障；TLAB；并发清扫；每线程在 safepoint 自暂停扫描自身栈（不冻结其他线程），目标单次暂停 ≤ 1 ms。
- **D7 中文标识符 → 稳定 ASCII 符号**（`_gt_<hash>_<n>`），符号表保留原文用于诊断与反汇编标注。
- **D8 构建系统：** 纯 Makefile + `tools/build.sh|ps1`；`--dev`（`gcc -O0 -g`，快速迭代）与 `--release`（`-O2`，静态链接 gtc 自身）。

---

## 4. 仓库结构（目标态）

```text
GTlangV2/
├─ src/
│  ├─ gtc.c                 # 驱动入口（unity 区：lex/parse/ast/type/sema/mono/hir）
│  ├─ front/ lex.c parser.c ast.c type.c sema.c mono.c
│  ├─ ir/    hir.c lir.c passes.c verify.c dump.c
│  ├─ x64/   isel.c regalloc.c encode.c peephole.c abi.c
│  ├─ obj/   coff.c elf.c reloc.c symbols.c writer.c
│  ├─ link/  pe.c elf64.c imports.c
│  ├─ embed/ gtrt_blob.c    # 由 tools/embed.py 从 runtime/ 生成
│  └─ diag.c util.c target.c
├─ include/                 # gt_*.h 公共头
├─ runtime/                 # GTLang 编写的运行时：alloc.gt gc.gt thread.gt chan.gt os_win.gt os_linux.gt
├─ stdlib/                  # .gt 标准库（core/io/os/fs/sync/fmt）
├─ tests/
│  ├─ golden/               # *.gt + 期望 stdout/exit code
│  └─ unit/                 # 各模块 C 单测
├─ tools/                   # build.sh build.ps1 embed.py run_golden.sh inspect.py
├─ docs/                    # 本计划、语言手册、ABI/目标文件说明
└─ .github/workflows/ci.yml # ubuntu-24.04 + windows-latest 矩阵
```

---

## 5. 里程碑与验收标准

> 每期硬性条件：`tools/build.sh --release` 双平台通过 + CI 双平台绿。

### M0 · 骨架与 CI
- Makefile + unity 前端骨架；`gtc --version`、`gtc --help`；`tests/unit` 跑通；CI 矩阵落地。
- **验收**：Windows/Linux 均能构建并运行 `gtc --version`；CI 绿。

### M1 · 前端（C99 移植）
- lexer/parser/AST/diag/module、类型与语义；**无所有权检查**（引用按指针语义）。
- **验收**：旧仓库全部语法样例 `gtc check` 零错误；诊断快照（文件/行列/消息）与旧版对齐。

### M2 · IR 与验证器
- HIR（SSA、显式布局）、单态化、闭包/枚举/`dyn Trait` 降低；LIR（虚拟寄存器、ABI 落地）；verifier；`--emit=hir,lir`。
- **验收**：全部样例可降至 LIR 并通过 verifier；IR 快照可回归。

### M3 · Windows x64 后端 MVP
- 指令选择、线性扫描寄存器分配、x64 编码器、peephole；COFF 写出；**自带 PE 链接器**（导入表生成）。
- Win64 ABI：RCX/RDX/R8/R9 + 32B shadow space、16B 对齐、大栈帧 `__chkstk`。
- 覆盖：整数/浮点、分支循环、函数调用、结构体/数组、字符串、`put`。
- **验收**：hello / 循环求和 / 递归 / 结构体程序原生跑通；用 `gtc inspect`（自研 objdump）校验节区与重定位。

### M4 · Linux x64 后端（静态 ELF）
- SysV ABI（RDI/RSI/RDX/RCX/R8/R9、红区、可变参数 `AL`）；ELF64 写出；**自带静态链接器**、`_start`、`syscall` 直连。
- **验收**：与 M3 同一批 golden 在 ubuntu-24.04 原生运行，stdout/exit code 与 Windows 完全一致；`file` 显示 `ELF 64-bit ... statically linked`。

### M5 · 语言特性全覆盖
- 泛型单态化、struct/enum/trait/`dyn Trait`、闭包与一等函数、`match` 穷尽、错误处理、模块、宏、`@derive`、C 互操作（`extern "C"` 双向）。
- **验收**：迁移用例 ≥ 95% 通过（所有权语义用例按设计废弃）。

### M6 · 运行时与无全局暂停 GC
- `runtime/*.gt` 接入：分配器、SATB 写屏障、并发标记/清扫、栈映射扫描、终结器、线程/通道、os 层（Win32 API / Linux syscall）。
- **验收**：多线程分配压力测试无泄漏/无悬垂；标记期暂停采样 P99 ≤ 1 ms（`gtc --gc-stats`）。

### M7 · 优化与性能
- HIR：常量折叠、DCE、内联、GVN、LICM；LIR/x64：peephole、冗余移动消除、寄存器分配改进；`bench/` 对比 C 基线。
- **验收**：`bench/` 相对 `gcc -O2` ≤ 1.2×（关键用例 ≤ 1.1×）。

### M8 · 工具链发布（自包含）
- `gtc` 单文件（内嵌 runtime/stdlib 源码）+ `build.sh|ps1`；产物无需任何外部运行库。
- **验收**：干净 Windows/Linux 机器一条命令构建并运行示例；`gtc` 无第三方动态库依赖（`ldd` / `dumpbin /dependents` 检查）；附版本与 SHA256。

---

## 6. 工具链配置（构建期依赖最小化）

### 6.1 通用

| 依赖 | 用途 | 说明 |
| --- | --- | --- |
| C 编译器（gcc / MinGW-w64 gcc） | 编译 `gtc` 自身 | 唯一构建期依赖 |
| make + Python 3（仅 `tools/embed.py`） | 构建脚本 | 可用内建小工具替换，后续自举后移除 |
| 无 | LLVM / clang / lld / TCC / binutils | **不参与**任何构建环节 |

### 6.2 Windows x64

- MinGW-w64（winlibs，gcc ≥ 13）编译发布版；`gtc` 静态链接（`-static`）。
- 用户产物：PE32+，导入仅 `kernel32.dll`（首版），无需 `.lib`、无需 `link.exe`。

### 6.3 Linux x64

- `build-essential`（gcc、make）编译 `gtc`；`gtc` 自身静态链接（`-static`）。
- 用户产物：静态 ELF64，无 libc 依赖，`syscall` 直连（`write/exit/mmap/futex/clone` 等）。
- 验证工具（`readelf`/`file`）仅用于**测试断言外部形态**，不是构建依赖。

### 6.4 构建命令

```bash
./tools/build.sh --dev        # gcc -O0 -g，快速迭代
./tools/build.sh --release    # gcc -O2 -static
./build/gtc build examples/hello.gt -o hello
./build/gtc run   examples/hello.gt
./build/gtc emit --asm examples/hello.gt
./build/gtc inspect hello            # 自研节区/符号/重定位查看器
```

---

## 7. Linux x64 测试环境（GitHub Actions）

双平台矩阵；Linux 侧 `ubuntu-24.04` 原生运行静态 ELF（不引入 qemu / 交叉模拟）。

```yaml
name: ci
on: [push, pull_request]

jobs:
  test:
    strategy:
      fail-fast: false
      matrix:
        os: [ubuntu-24.04, windows-latest]
    runs-on: ${{ matrix.os }}
    steps:
      - uses: actions/checkout@v4
      - name: Linux 构建依赖
        if: runner.os == 'Linux'
        run: sudo apt-get update && sudo apt-get install -y build-essential
      - name: Windows 构建依赖
        if: runner.os == 'Windows'
        run: |
          choco install mingw make -y --no-progress
          echo "C:\ProgramData\chocolatey\bin" >> $env:GITHUB_PATH
      - name: 构建 gtc
        shell: bash
        run: ./tools/build.sh --release
      - name: 单元 + IR 快照
        shell: bash
        run: ./tools/run_tests.sh --unit
      - name: Golden（编译 + 运行 + 比对）
        shell: bash
        run: ./tools/run_golden.sh
      - name: 产物形态断言（Linux）
        if: runner.os == 'Linux'
        run: file build/golden/hello && readelf -h build/golden/hello
```

补充：
- **自包含校验**：Linux 跑 `ldd build/gtc` 必须为 `not a dynamic executable`；Windows 用 `gtc inspect --deps` 校验导入表只含允许的系统 DLL。
- **nightly**：GC 压力 + `bench/` 性能门禁（超基线 1.2× 告警）。
- 本机开发可用 WSL2 跑同一脚本，但**以 CI 结果为准**。

---

## 8. 测试策略

| 层级 | 内容 | 平台 |
| --- | --- | --- |
| 单元 | lexer/parser/type/IR pass/编码器（编码→反汇编→再编码） | 双平台 |
| 快照 | AST / HIR / LIR / 汇编文本 | 双平台 |
| Golden | `.gt` + 期望 stdout/exit code | 双平台（结果必须一致） |
| 二进制形态 | ELF 头/静态标记、PE 导入表、段权限（W^X） | 双平台 |
| ABI | 与 C（gcc 编译的 `.c`）双向互调用例 | 双平台 |
| GC | 多线程分配/晋升/并发标记/弱引用/终结器 | 双平台 |
| 性能 | `bench/` 对比 C 基线 | Linux 为主 |

---

## 9. 风险与对策

| 风险 | 影响 | 对策 |
| --- | --- | --- |
| x64 编码器与寄存器分配正确性 | 高 | 表驱动编码 + 自研反汇编对拍 + 覆盖式单测；先整数子集后浮点/向量 |
| 自带链接器复杂度（PE/ELF） | 高 | 先"能跑"：固定布局 + 基础重定位 + 导入表；COMDAT/弱符号后续；错误用例尽早暴露 |
| 运行时用 GTLang 编写导致引导困难 | 中 | 运行时限定在"当前里程碑已支持子集"；M3 先内置最小运行时代码，随语言特性逐步扩张 |
| 无全局暂停 GC | 高 | 编译器生成栈映射；先有界暂停版，再并发化；提供 `--gc=single-thread` 回退 |
| 静态 ELF 无 libc 的边界 | 中 | 自有 `_start` 与 syscall 封装；线程用 `clone`/`futex`；浮点格式化等纯算法自实现 |
| 中文标识符 → C/汇编符号 | 低 | 稳定 ASCII 修饰 + 符号映射表；诊断保留原文 |
| 优化工期 | 中 | 优化按数据驱动排期，M7 前只做低风险 pass |

---

## 10. 下一步（M0 立即可做）

1. Makefile + `src/gtc.c` 驱动骨架 + `tools/build.sh|ps1`，`gtc --version` 可跑。
2. `src/diag.c` 与最小工具库（动态数组/字符串/哈希表），零第三方依赖。
3. `tests/unit` 接入 C 单测（自研微型断言头，不引入框架）。
4. `.github/workflows/ci.yml` 双平台矩阵落地，先跑通"构建 + `--version`"。
