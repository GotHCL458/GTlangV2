# GTLang V2 实施计划（工具链 · 自制后端 · 双平台）

> 基线版本：`gtc 0.0.1-d`（旧仓库 [GotHCL458/GTlang](https://github.com/GotHCL458/GTlang)，Rust 实现 + LLVM/clang 后端，仅 Windows x64）
> 本文所有"现状"结论均来自对旧仓库源码的实测盘点，不是按旧 README 的规划推断。

---

## 1. 目标与边界

### 1.1 目标

| 维度 | 要求 |
| --- | --- |
| 语法 | 与 `gtc 0.0.1-d` **完全一致**（词法、文法、标准库入口、CLI 习惯） |
| 内存模型 | **无所有权 / 无借用检查**；自动回收为**无全局暂停（no stop-the-world）**的并发 GC |
| 平台 | Windows x64（PE/COFF，Win64 ABI）、Linux x64（ELF64，SysV ABI） |
| 定位 | 系统级：可控内存布局、C ABI 互操作、直连系统调用/系统 API、可产出静态可执行文件、运行时非强制 |
| 后端 | **自制后端**：自研 IR、自研 x64 编码器、自研 COFF/ELF 目标文件写出；**不依赖 LLVM / clang / lld** |

### 1.2 非目标（首个版本不做）

- 32 位、AArch64、macOS、Windows ARM64
- 自举（用 GTLang 重写编译器）
- 优化器对标 `clang -O2` 全能力；首版只做"够用且可验证"的优化集
- 完整的调试信息（DWARF/CodeView 放在后期增量做）

---

## 2. 现有基线盘点（实测）

| 组件 | 现状 | V2 处理 |
| --- | --- | --- |
| 编译驱动 | Rust crate `gtc_rust`，产物 `gtc.exe`，依赖仅 `ariadne` | 复用，改为 workspace 多 crate |
| 前端 | `lexer.rs`、`parser*.rs`（6 个文件）、`ast.rs`、`diag.rs`、`module.rs`、`unparse.rs` | **移植复用**（不含任何 LLVM 依赖） |
| 类型/语义 | `type/`（约 65 KB）、`sema/`（约 127 KB）、`unify.rs`、`mono.rs`、`hoist.rs`、`lang.rs` | 移植复用，去掉所有权相关判定 |
| 所有权检查 | `own/mod.rs`（约 31 KB，流敏感 NLL） | **删除** |
| 代码生成 | `codegen/`（6 文件约 224 KB，输出 LLVM IR 文本，如 `tmp_*.ll`） | **整体重写**为自研 IR + x64 后端 |
| 优化 | `opt/mod.rs` + `opt/passes.rs`（约 69 KB，LLVM IR pass） | **重写**为自研 IR pass |
| 运行时 | `runtime/gt_rt.c`（73 KB）、`gc.c`/`gc.h`（GC） | Rust 重写（`no_std` + 平台层），GC 重新设计 |
| 并发框架 | `GTO/gto.c` → `gto.dll` | 并入运行时（线程/通道） |
| 标准库 | `gtlib/*.rs`（rustc `cdylib` 出 DLL）+ `*.c` | 改为 `.gt` 标准库 + Rust 运行时内建 |
| 构建 | `build.bat`：要求 `cargo` + `clang>=15` + `lld-link`，打包 `res/` | `cargo` + 系统链接器（MinGW `ld` / GNU `ld`），`res/` 由脚本生成 |
| 测试 | `tests/*.rs` 大量集成用例（徽章宣称 827 通过） | 迁移为与编译器解耦的 golden 用例，双平台执行 |

结论：**前半程（词法→语义→单态化）与 LLVM 无耦合，可低成本复用；后半程（IR→机器码→目标文件→链接）全部重写。**

---

## 3. 关键决策（ADR 摘要）

- **D1 前端复用 Rust 现有实现。** 语法一致是硬要求，逐字重写收益低、风险高；旧前端已是类型检查完备的成熟代码。
- **D2 三层自研 IR：**
  `typed AST → HIR（SSA、类型化、显式聚合） → LIR（虚拟寄存器、ABI 已落地的类机器码） → MC（机器码 + 重定位）`
  另设 verifier，所有 pass 前后必须通过。
- **D3 x64 编码器表驱动自研。** 指令表 + 编码器 + 反汇编（仅测试用），用 `objdump` 反汇编对拍做差分验证。
- **D4 目标文件自研，链接先用系统链接器。**
  自写 COFF（machine `0x8664`，`REL32/ADDR64` 等重定位）与 ELF64（`R_X86_64_PC32/PLT32/64`）；
  首版调用 MinGW-w64 `ld`（Windows）/ GNU `ld`（Linux）完成最终链接。M7 再评估是否自研静态链接器（`--linker=self`）。
- **D5 运行时用 Rust `no_std` + 极薄平台层。** 去掉对 C 编译器的构建期依赖；平台层按 target 分派 Win32 API / Linux syscall。
- **D6 GC：并发增量标记清扫，无全局 STW。**
  三色标记 + Dijkstra 写屏障、按分配预算增量推进标记、并发清扫、每线程 TLAB；编译器在分配点与循环回边生成**栈映射（safepoint）**。目标：单次暂停 ≤ 1 ms（不承诺"零开销"，承诺"无全局停顿"）。
- **D7 诊断沿用 `ariadne`**，保持旧版报错观感。
- **D8 版本约束：** Rust stable，edition 2021，MSRV 1.75（与旧 `Cargo.toml` 一致）。

---

## 4. 仓库结构（目标态）

```text
GTlangV2/
├─ Cargo.toml               # [workspace]
├─ crates/
│  ├─ gtc_front/            # lexer / parser / ast / diag / module
│  ├─ gtc_sema/             # 类型、语义、单态化（无所有权）
│  ├─ gtc_ir/               # HIR/LIR、verifier、passes
│  ├─ gtc_x64/              # 指令选择、寄存器分配、编码器、peephole
│  ├─ gtc_obj/              # COFF / ELF64 写出、重定位、符号表
│  ├─ gtc_driver/           # CLI：gtc build/run/emit/check
│  └─ gtrt/                 # 运行时 + GC + 线程/通道（no_std）
├─ stdlib/                  # .gt 标准库（core / io / os / fs / sync / fmt）
├─ tests/
│  ├─ golden/               # *.gt + 期望 stdout/exit code
│  └─ unit/                 # 各 crate 单测
├─ examples/
├─ tools/                   # 构建打包、objdump 对拍、bench 脚本
├─ docs/                    # 本计划、语言手册、ABI 说明
└─ .github/workflows/ci.yml # 双平台 CI
```

---

## 5. 里程碑与验收标准

> 每个里程碑都必须满足：`cargo test --workspace` 双平台绿 + CI 绿。

### M0 · 骨架与 CI
- 建 workspace、7 个 crate 空壳、`gtc --version`、CI 双平台跑通。
- **验收**：windows-latest 与 ubuntu-24.04 上 `cargo test` 均通过。

### M1 · 前端移植
- 移入 lexer/parser/ast/diag/module/unparse；类型与语义模块接入；**删除 `own`**，所有权诊断改为无检查（引用按指针语义）。
- **验收**：旧仓库语法用例与诊断快照全部通过；`gtc check` 可对全部 `.gt` 样例无错退出。

### M2 · 自研 IR 与验证器
- HIR（SSA、类型化、显式聚合/闭包/枚举布局）、LIR（虚拟寄存器、ABI lowering）、verifier、IR 打印（`--emit=hir,lir`）。
- **验收**：全部样例可降至 LIR 并通过 verifier；IR 快照测试可回归。

### M3 · Windows x64 后端 MVP
- 指令选择 → 线性扫描寄存器分配 → 编码器 → COFF 写出 → MinGW `ld` 链接；Win64 ABI（RCX/RDX/R8/R9 + 32B shadow space、16B 对齐、大栈帧 `__chkstk`）。
- 覆盖：整数/浮点基础、分支与循环、函数调用、结构体/数组、字符串、`put` 内置、最小运行时。
- **验收**：`hello.gt`、循环求和、递归、结构体程序在 Windows 原生跑通；`objdump -d` 对拍通过。

### M4 · Linux ELF64 后端
- SysV ABI（RDI/RSI/RDX/RCX/R8/R9、红区、可变参数 `AL`）、ELF64 写出、GNU `ld` 链接、`_start` 与退出路径。
- **验收**：与 M3 同一批用例在 ubuntu runner 原生跑通，输出与 Windows 完全一致。

### M5 · 语言特性全覆盖
- 泛型单态化、struct/enum/trait/`dyn Trait`、闭包与一等函数、`match` 穷尽性、错误处理、模块系统、宏与 `@derive`、C 互操作（双向 `extern "C"`）。
- **验收**：旧仓库 `tests/` 迁移用例 ≥ 95% 通过（排除已废弃的所有权语义用例）。

### M6 · 运行时与无暂停 GC
- 并发标记清扫、写屏障、TLAB、safepoint 栈映射、终结器队列、线程与通道；`@manual`/`free` 与 GC 共存路径。
- **验收**：多线程分配压力测试无泄漏/无悬垂；标记期间暂停采样 P99 ≤ 1 ms；`gtc --gc-stats` 可观测。

### M7 · 优化与性能
- HIR 层：常量折叠、DCE、内联、GVN、LICM；LIR 层：peephole、冗余移动消除、线性扫描改进。
- 评估自研静态链接器（`--linker=self`，Linux 静态产物无 libc）。
- **验收**：`bench/` 与 C（`gcc -O2`）差距 ≤ 1.2×；开启/关闭优化开关对比可量化。

### M8 · 工具链发布
- `res/`（或 `dist/`）布局：`gtc` + `gtrt` + `stdlib` + 平台 `ld` 依赖说明；`build.ps1` / `build.sh`。
- **验收**：干净 Windows/Linux 机器按文档一条命令构建并运行示例；发布产物附带 SHA256 与版本号。

---

## 6. 工具链配置

### 6.1 Windows x64

| 依赖 | 版本 | 用途 |
| --- | --- | --- |
| Rust (rustup) | stable ≥ 1.75 | 编译 `gtc` |
| MinGW-w64（winlibs 发行版） | 提供 `ld.exe`（binutils ≥ 2.40） | 链接 COFF |
| Windows SDK（可选） | — | 若改用 `link.exe` 链接则必需 |
| TCC / g++ | 任意 | 仅作对照测试，不参与构建 |

- **移除**：`clang`、`lld-link`、`LLVM` 全部不再需要（旧 `build.bat` 中的 `GTC_CLANG`、`LLD_LINK` 逻辑删除）。
- ABI：Win64，导入仅 `kernel32.dll`（首版），后续可走 NT 原生 API。

### 6.2 Linux x64

| 依赖 | 版本 | 用途 |
| --- | --- | --- |
| Rust (rustup) | stable ≥ 1.75 | 编译 `gtc` |
| build-essential（`gcc`、`ld`、`make`） | Ubuntu 24.04 默认 | 链接 ELF64 |
| `binutils`（`objdump`、`readelf`） | 默认 | 对拍与产物检查 |

- ABI：SysV x64；首版动态链接 libc，M7 起支持 `--static` 无 libc（直连 syscall）。

### 6.3 构建与常用命令

```bash
cargo build --release                    # 得到 target/release/gtc
cargo test --workspace                   # 单元 + golden
./target/release/gtc build examples/hello.gt -o hello
./target/release/gtc emit --asm examples/hello.gt   # 查看汇编
```

---

## 7. Linux 测试环境（GitHub Actions）

采用**双平台矩阵**，Linux 侧使用官方 `ubuntu-24.04` runner 原生运行 ELF 产物（不引入 qemu，不做交叉模拟，避免"看似通过"）。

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
      - uses: dtolnay/rust-toolchain@stable
        with:
          components: rustfmt, clippy
      - name: Linux 依赖
        if: runner.os == 'Linux'
        run: sudo apt-get update && sudo apt-get install -y build-essential binutils
      - name: Windows 依赖（MinGW ld）
        if: runner.os == 'Windows'
        run: |
          choco install mingw -y --no-progress
          echo "C:\ProgramData\chocolatey\bin" >> $env:GITHUB_PATH
      - uses: Swatinem/rust-cache@v2
      - run: cargo fmt --all -- --check
      - run: cargo clippy --workspace -- -D warnings
      - run: cargo test --workspace --all-targets
      - name: 端到端（golden）
        shell: bash
        run: |
          cargo build --release
          ./tools/run_golden.sh   # 编译 tests/golden/*.gt 并比对输出
```

补充策略：
- **nightly 任务**：GC 压力测试 + `bench/` 性能门禁（超过基线 1.2× 即告警）。
- **产物检查**：Linux 用 `readelf -r`、Windows 用 `dumpbin`/`llvm-objdump` 之外的 `objdump -d` 校验重定位与反汇编对拍。
- 本机开发：可用 WSL2 同步跑同一套脚本，但**以 CI 结果为准**。

---

## 8. 测试策略

| 层级 | 内容 | 平台 |
| --- | --- | --- |
| 单元 | lexer/parser/type/IR pass/编码器（编码→反汇编→再编码） | 双平台 |
| 快照 | AST、HIR、LIR 文本快照 | 双平台 |
| Golden | `.gt` 源码 + 期望 stdout/exit code | 双平台（结果必须一致） |
| ABI | 与 C（gcc 编译的 `.c`）双向互调用例 | 双平台 |
| GC | 多线程分配/晋升/并发标记/弱引用/终结器 | 双平台 |
| 性能 | `bench/` 与 C 基线对比 | Linux 为主 |

---

## 9. 风险与对策

| 风险 | 影响 | 对策 |
| --- | --- | --- |
| x64 编码器正确性 | 高 | 表驱动编码 + 反汇编对拍 + 覆盖式单测；先做整数子集 |
| 无暂停 GC 与栈映射 | 高 | safepoint 由编译器保证；先实现有界暂停版本，再逐步并发化；提供 `--gc=single-thread` 回退 |
| Win/Linux ABI 差异 | 中 | `TargetAbi` 抽象（参数寄存器、栈对齐、影子空间、重定位类型）单一入口 |
| 标准库缺口 | 中 | 分阶段最小集（core → io → fs → sync），旧 `gtlib` 作为行为参照 |
| 依赖系统链接器 | 低 | `ld` 为构建期依赖；M7 评估自研链接器 |
| 旧测试与所有权语义耦合 | 中 | 迁移时分类：语法/运行时用例保留，所有权诊断用例废弃 |

---

## 10. 下一步（M0 立即可做）

1. 建 workspace 与 7 个 crate 空壳，`gtc --version` 可跑。
2. 落地 `.github/workflows/ci.yml` 双平台矩阵。
3. 把旧仓库前端源码迁入 `crates/gtc_front`、`crates/gtc_sema`，删除 `own`，跑通 `gtc check`。
