# GTLang V2 实施计划（C 前端 · 内嵌改版 TCC · 双平台）

> 基线版本：`gtc 0.0.1-d`（旧仓库 [GotHCL458/GTlang](https://github.com/GotHCL458/GTlang)，Rust 前端 + LLVM/clang 后端，仅 Windows x64）
> 本文"现状"结论均来自对旧仓库源码与 `tcc/` 目录的实测盘点。
>
> **本版变更（相对上一稿）**：前端语言由 Rust 改为 **C99**（编译快、可直接用 TCC 自举编译）；后端放弃"自研 x64 编码器 + COFF/ELF 写出"，改为 **生成 C99 + 内嵌改版 TCC（libtcc）** 完成代码生成与链接。

---

## 1. 目标与边界

| 维度 | 要求 |
| --- | --- |
| 语法 | 与 `gtc 0.0.1-d` **完全一致**（词法、文法、标准库入口、CLI 习惯） |
| 内存模型 | **无所有权 / 无借用检查**；自动回收为**无全局暂停**的并发 GC |
| 平台 | Windows x64（PE/COFF，Win64 ABI）、Linux x64（ELF64，SysV ABI） |
| 定位 | 系统级：可控内存布局、C ABI 互操作、直连系统 API、可静态产物、运行时非强制 |
| 实现语言 | 编译器前端 + 后端胶水 **C99**；代码生成/汇编/链接由 **内嵌改版 TCC** 承担 |
| 不依赖 | LLVM / clang / lld（全部移除） |
| 编译速度 | 前端增量构建秒级：unity build + TCC 自举编译（开发回路 < 1 s） |

非目标（首版）：32 位、AArch64、macOS；自举重写；对标 `clang -O2` 的优化器。

---

## 2. 现有基线盘点（实测）

| 组件 | 现状 | V2 处理 |
| --- | --- | --- |
| 编译驱动 | Rust crate `gtc_rust`（bin `gtc`），仅依赖 `ariadne` | **用 C99 重写**驱动，旧 Rust 代码仅作逻辑参照 |
| 前端 | `lexer.rs`、`parser*.rs`（6 文件）、`ast.rs`、`diag.rs`、`module.rs`、`unparse.rs` | 逐模块移植为 C（保持语法与诊断行为） |
| 类型/语义 | `type/`（约 65 KB）、`sema/`（约 127 KB）、`unify.rs`、`mono.rs`、`hoist.rs` | 移植为 C，删除所有权判定 |
| 所有权检查 | `own/mod.rs`（约 31 KB，流敏感 NLL） | **删除** |
| 代码生成 | `codegen/`（约 224 KB，输出 LLVM IR 文本） | **替换**为 `HIR → C99` 发射器 |
| 优化 | `opt/`（约 69 KB，LLVM IR pass） | HIR 轻量 pass + 依赖 TCC `-O1` |
| 运行时 | `runtime/gt_rt.c`（73 KB）、`gc.c/gc.h` | **继续用 C**：复用 `gt_rt.c` API 基线，GC 重写 |
| 并发框架 | `GTO/gto.c`（35 KB）→ `gto.dll` | 并入运行时（静态链接，不再出 DLL） |
| 标准库 | `gtlib/*.rs`（rustc cdylib）+ `*.c` | 改为 `.gt` 标准库 + C 运行时内建 |
| 随附 TCC | `tcc/`：预编译 **i386** `tcc.exe`/`libtcc.dll`（Windows，无源码） | **换为 TinyCC 源码**（vendor），打补丁并双平台构建 x64 |
| 构建 | `build.bat`：`cargo` + `clang>=15` + `lld-link` | `gcc/MinGW` + 内置 TCC；一条命令构建 |
| 测试 | `tests/*.rs` 大量集成用例（徽章称 827 通过） | 迁移为与编译器解耦的 golden 用例，双平台执行 |

---

## 3. 架构与关键决策

### 3.1 管线

```text
.gt 源码（UTF-8，中文标识符）
  └─ C99 前端：lexer → parser(AST) → sema/type → mono(单态化) → HIR(SSA, 类型化)
       └─ HIR 轻量优化：常量折叠 / DCE / 小函数内联 / 分支简化
            └─ C99 发射器：生成单文件 C（带 #line 回映射、内建运行时调用）
                 └─ 内嵌 libtcc（改版）：C → x64 机器码 → COFF/ELF → 自带链接器 → exe / 内存执行
```

### 3.2 关键决策（ADR 摘要）

- **D1 前端用 C99 重写。** 理由：构建快（unity build + TCC 自举，开发回路秒级）、与 TCC 同语言/同 ABI 便于内嵌、无 Rust 工具链约束。仅使用 TCC 支持的 C99 子集，保证"编译器可被 TCC 编译"。
- **D2 代码生成交给改版 TCC。** 不自研 x64 编码器与目标文件格式；由 libtcc 完成汇编、重定位、COFF/ELF 写出与链接。保留"不依赖 LLVM"。
- **D3 发射 C99 而非汇编。** 可读产物（`--emit=c`）、可复现问题、能借用 TCC `-O1` 的常量传播/局部寄存器分配；系统级能力通过 `__attribute__`、内联汇编与运行时接口保留。
- **D4 HIR 保持 SSA 与显式聚合布局**，负责：类型精确布局、单态化、闭包/枚举降低、`dyn Trait` 虚表、GC safepoint 标记点、C 名字修饰（中文标识符 → 稳定 ASCII 编码）。
- **D5 TCC 改版范围（`vendor/tinycc` + `patches/`）：**
  1. **静态内嵌**：构建 `libtcc.a` 链入 `gtc`，去掉旧方案的 `libtcc.dll` 运行期依赖；
  2. **诊断回映射**：`#line` + 错误回调，报错定位到 `.gt` 文件/行/列并附源码片段；
  3. **双 target**：x86_64-win64（PE）与 x86_64-linux（ELF64）单源构建；
  4. **帧描述表**：函数入口/出口维护影子帧记录（`{sp, fp, size}`），供 GC 做**精确栈边界**扫描（不改指令集，只加元数据）；
  5. **分配钩子**：把 `malloc/free` 调用点可重定向到 `__gt_alloc/__gt_free`，GC 可接管；
  6. **快速自举**：TCC 编译 `gtc` 自身（开发模式），`gcc -O2` 产出发布版；
  7. **可选 O1 增强**：peephole、冗余移动消除（按基准数据决定是否投入）。
- **D6 运行时保持 C。** 复用 `gt_rt.c` 的 API 形态；GC 改为并发增量标记清扫：SATB 写屏障、TLAB、并发清扫、每线程在 safepoint **自暂停**扫描（不冻结其他线程）→ 无全局 STW，目标单次 ≤ 1 ms。
- **D7 诊断。** 自研 `diag.c`（彩色 + 源码片段 + 错误码），格式对齐旧版 `ariadne` 观感。
- **D8 构建系统。** `tools/build.ps1` / `tools/build.sh` + 纯 Makefile，不引入 CMake；带 `--dev`（TCC 自举，秒级）与 `--release`（gcc/MinGW `-O2`）两种模式。

---

## 4. 仓库结构（目标态）

```text
GTlangV2/
├─ src/                     # C99 前端（unity build：gtc.c 依次 include）
│  ├─ gtc.c                 # 入口/驱动 wiring
│  ├─ lex.c parser.c ast.c
│  ├─ type.c sema.c mono.c hir.c
│  ├─ emit_c.c              # HIR → C99
│  ├─ tcc_bridge.c          # 内嵌 libtcc 封装：编译/输出/内存执行/诊断回调
│  └─ diag.c util.c
├─ include/                 # 公共头文件（gt_*.h）
├─ runtime/                 # gtrt.c / gc.c / gto.c / os_win.c / os_linux.c
├─ vendor/tinycc/           # TinyCC 上游源码（submodule 或 vendor 快照）
│  └─ patches/              # 改版补丁（帧描述表、诊断、分配钩子…）
├─ stdlib/                  # .gt 标准库（core/io/os/fs/sync/fmt）
├─ tests/
│  ├─ golden/               # *.gt + 期望 stdout/exit code
│  └─ unit/                 # 词法/文法/类型/HIR 快照
├─ tools/                   # build.ps1 build.sh run_golden.sh bench.sh
├─ docs/                    # 本计划、语言手册、TCC 改版说明
└─ .github/workflows/ci.yml # ubuntu-24.04 + windows-latest 矩阵
```

---

## 5. 里程碑与验收标准

> 每期硬性条件：`tools/build.sh --release` 双平台通过 + CI 双平台绿。

### M0 · 骨架与 CI
- unity build（`src/gtc.c`）、`gtc --version`、`gtc --help`；vendor TinyCC 并构建 x64 两 target。
- **验收**：Windows/Linux 均能 `gtc --version`；CI 矩阵绿。

### M1 · 前端（C99 移植）
- lexer/parser/AST/diag/module；类型与语义；**不做所有权检查**（引用按指针语义）。
- **验收**：旧仓库全部语法样例 `gtc check` 零错误；诊断快照与旧版对齐（文件/行列/消息）。

### M2 · HIR 与 C99 发射器（不接 TCC 也能验）
- HIR（SSA、显式布局）、单态化、闭包/枚举/`dyn Trait` 降低；`--emit=c` 输出可读 C。
- **验收**：整数/浮点/控制流/函数/结构体/数组/字符串用例生成合法 C，`gcc -O0` 可直接编译通过（作为"发射正确"的独立校验）。

### M3 · 内嵌改版 TCC（Windows x64）
- `libtcc.a` 静态内嵌；`gtc build hello.gt -o hello.exe` 直接产出 PE；`#line` 诊断回映射；`gtc run` 内存执行。
- **验收**：hello/循环/递归/结构体/闭包在 Windows 原生跑通；错误示例定位到 `.gt` 行号。

### M4 · Linux x64
- TinyCC x86_64-linux 构建；ELF64 产物；SysV ABI 用例；`gtc run` 直跑。
- **验收**：同一批 golden 用例双平台 stdout/exit code 完全一致。

### M5 · 语言特性全覆盖
- 泛型单态化、struct/enum/trait/`dyn Trait`、闭包与一等函数、`match` 穷尽、错误处理、模块、宏与 `@derive`、C 互操作（双向）。
- **验收**：迁移用例 ≥ 95% 通过（所有权语义用例按设计废弃）。

### M6 · 运行时与无全局暂停 GC
- SATB 写屏障、TLAB、并发标记/清扫、帧描述表扫描、终结器；线程与通道并入。
- **验收**：多线程分配压力测试无泄漏/无悬垂；标记期暂停采样 P99 ≤ 1 ms（`gtc --gc-stats`）。

### M7 · 优化与性能
- HIR：常量折叠、DCE、小函数内联、LICM；TCC：peephole 与 O1 调参；`bench/` 对比 C 基线。
- **验收**：`bench/` 相对 `gcc -O2` ≤ 1.3×（TCC 后端不追求极致，但需可量化、可回归）。

### M8 · 工具链发布
- `gtc` 单文件（内嵌 TCC + 运行时）、`stdlib`、双平台包；`res/`/`dist/` 布局与构建脚本。
- **验收**：干净机器一条命令构建并运行示例；产物附版本与 SHA256。

---

## 6. 工具链配置

### 6.1 Windows x64

| 依赖 | 版本 | 用途 |
| --- | --- | --- |
| MinGW-w64（winlibs） | gcc ≥ 13 | 发布版编译 `gtc` |
| 随仓库构建的 TCC | 上游 ≥ 0.9.27 | 开发自举 + 内嵌后端（x86_64-win64） |
| GNU make / PowerShell 7 | — | 构建脚本 |
| TCC / g++ | 任意 | 仅对照测试，非必需 |

- **移除**：`clang`、`lld-link`、`LLVM`（旧 `build.bat` 的 `GTC_CLANG`/`LLD_LINK` 逻辑删除）。
- 旧 `tcc/` 目录仅作参考：其 `libtcc.dll` 为 32 位，V2 不使用。

### 6.2 Linux x64

| 依赖 | 版本 | 用途 |
| --- | --- | --- |
| gcc / binutils | Ubuntu 24.04 默认 | 发布版编译 + 对拍 |
| 随仓库构建的 TCC | 上游 ≥ 0.9.27 | 开发自举 + 内嵌后端（x86_64-linux） |
| make | 默认 | 构建 |

- 链接由 libtcc 自带链接器完成（PE/ELF），**不需要系统 ld** 参与用户程序链接。

### 6.3 构建命令

```bash
./tools/build.sh --dev        # TCC 自举编译 gtc（开发回路，秒级）
./tools/build.sh --release    # gcc -O2 发布版
./build/gtc build examples/hello.gt -o hello
./build/gtc emit --c examples/hello.gt > hello.c   # 查看生成的 C
```

---

## 7. Linux 测试环境（GitHub Actions）

双平台矩阵，Linux 侧用 `ubuntu-24.04` 原生运行 ELF 产物（不引入 qemu）。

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
        with:
          submodules: recursive       # vendor/tinycc
      - name: Linux 依赖
        if: runner.os == 'Linux'
        run: sudo apt-get update && sudo apt-get install -y build-essential
      - name: Windows 依赖（MinGW + make）
        if: runner.os == 'Windows'
        run: |
          choco install mingw make -y --no-progress
          echo "C:\ProgramData\chocolatey\bin" >> $env:GITHUB_PATH
      - name: 构建 TCC（双 target）
        shell: bash
        run: ./tools/build_tcc.sh
      - name: 构建 gtc
        shell: bash
        run: ./tools/build.sh --release
      - name: 单元 + golden
        shell: bash
        run: ./tools/run_tests.sh
```

补充：
- **缓存**：TCC 与 `build/` 走 `actions/cache`，避免每次重编 vendor。
- **nightly**：GC 压力 + `bench/` 性能门禁（超基线 1.3× 告警）。
- **产物校验**：Linux `readelf -h/-l`、Windows `objdump -p` 检查 PE/ELF 头与 ABI 标记。
- 本地开发可直接在 WSL2 跑同一脚本，但**以 CI 为准**。

---

## 8. 测试策略

| 层级 | 内容 | 平台 |
| --- | --- | --- |
| 单元 | lexer/parser/type/HIR pass（C 单测头文件方式） | 双平台 |
| 快照 | AST / HIR / 生成 C 的文本快照 | 双平台 |
| 双路校验 | `--emit=c` 产物用 `gcc` 独立编译执行，与 TCC 后端结果比对 | 双平台 |
| Golden | `.gt` + 期望 stdout/exit code | 双平台（结果必须一致） |
| ABI | 与 C（gcc 编译）双向互调用例 | 双平台 |
| GC | 多线程分配/晋升/并发标记/弱引用/终结器 | 双平台 |
| 性能 | `bench/` 对比 C 基线 | Linux 为主 |

---

## 9. 风险与对策

| 风险 | 影响 | 对策 |
| --- | --- | --- |
| C 重写前端工作量大 | 高 | 按模块逐个移植（lexer→parser→sema），每步用旧用例回归；HIR 之前不追求性能 |
| 生成 C 的性能不及自研后端 | 中 | 以"正确性 + 编译速度"优先；M7 用数据决定是否加 HIR 优化或 TCC peephole |
| TCC 对 C99 子集支持有限 | 中 | 前端只用 TCC 可编译子集；CI 增加 "TCC 自举编译 gtc" 门禁 |
| 诊断回映射失真 | 中 | `#line` + 显式 `__gt_loc()` 标记结合；快照测试锁定行列 |
| 无全局暂停 GC | 高 | 帧描述表提供精确栈边界；先实现有界暂停版，再并发化；提供 `--gc=single-thread` 回退 |
| 中文标识符 → C 符号 | 低 | 稳定 ASCII 修饰（`_gt_<id>_<hash>`）+ 符号表映射，确保 C 编译器接受 |
| 双平台 ABI 差异 | 中 | 统一走 TCC 后端，由 TCC 负责 ABI；运行时按 `os_win.c`/`os_linux.c` 分派 |

---

## 10. 下一步（M0 立即可做）

1. 建 `src/` unity 骨架 + `tools/build.sh`/`build.ps1`，`gtc --version` 可跑。
2. vendor TinyCC 源码，写 `build_tcc.sh` 构建 x86_64-win64 / x86_64-linux 静态库。
3. 落地 `.github/workflows/ci.yml` 双平台矩阵。
4. 开始 M1：先移植 lexer + parser，用旧仓库语法用例回归。
