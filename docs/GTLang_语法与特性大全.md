# GTLang 语法与特性大全

> 适用版本：`gtc 0.0.1-d`（Rust 实现，LLVM/clang 后端，Windows x64）
>
> 本文按当前**源码实现**整理，而不是按 README 中的规划整理。凡是文档与实现不一致处，以本文标注的“当前实现”为准。
>
> 相关文档：[LANGUAGE.md](LANGUAGE.md)（语言手册）、[STDLIB.md](STDLIB.md)（标准库）、[syntax_status.md](syntax_status.md)（状态）、[特性.md](特性.md)（索引）、[bug.md](bug.md)（缺陷）。

---

## 目录

1. [快速开始](#1-快速开始)
2. [词法](#2-词法)
3. [运算符与优先级](#3-运算符与优先级)
4. [类型系统](#4-类型系统)
5. [变量、常量与作用域](#5-变量常量与作用域)
6. [控制流](#6-控制流)
7. [函数、闭包与一等函数](#7-函数闭包与一等函数)
8. [结构体、枚举、trait 与 impl](#8-结构体枚举trait-与-impl)
9. [表达式详解](#9-表达式详解)
10. [错误处理](#10-错误处理)
11. [并发](#11-并发)
12. [模块系统](#12-模块系统)
13. [C 互操作](#13-c-互操作)
14. [内置函数完整参考](#14-内置函数完整参考)
15. [标准库完整参考](#15-标准库完整参考)
16. [内存模型与 GC](#16-内存模型与-gc)
17. [诊断与静态检查](#17-诊断与静态检查)
18. [优化、CLI 与构建](#18-优化cli-与构建)
19. [已知限制与未实现项](#19-已知限制与未实现项)
20. [附录 A：文法摘要（EBNF 风格）](#20-附录-a文法摘要ebnf-风格)
21. [附录 B：完整示例](#21-附录-b完整示例)

---

## 1. 快速开始

### 1.1 最小程序

```gt
fn main() {
    put("你好，世界！")
}
```

编译并运行：

```bat
target\release\gtc.exe hello.gt -o hello.exe -O 2
hello.exe
```

`main` 的 IR 入口固定为 `int main()` 形式，程序正常结束时退出码为 `0`。需要指定退出码时调用标准库：

```gt
import os

fn main() {
    os.exit(3)
}
```

### 1.2 编译模式

```text
gtc --c        <文件.gt> [...] [-o 输出] [-O 0..4]   编译为可执行文件（默认模式）
gtc --check    <文件.gt> [...]                        只做词法/语法/类型/所有权检查
gtc --lint     <文件.gt> [...]                        静态检查
gtc --emit-llvm <文件.gt> [...]                       只生成 LLVM IR
gtc --emit-optimized-gt[=DIR] <文件.gt>               额外输出优化后的 .gt 源码
gtc --watch/-w <文件.gt> ...                          监控变更自动重编译
```

### 1.3 源文件编码

- 优先按 UTF-8 解码，自动剥离 UTF-8 BOM。
- 如果不是合法 UTF-8，回退到 Windows 系统 ANSI 代码页（GBK/GB2312、Big5、Shift-JIS、EUC-KR 等）。
- 源文件扩展名推荐 `.gt`；模块文件也使用 `.gt`。

---

## 2. 词法

### 2.1 注释

| 写法 | 规则 |
|---|---|
| `# 注释` | 任意位置开始，到行尾结束。插值表达式 `${...}` 内部不识别注释。 |
| `// 注释` | **只在语句/顶层位置**把 `//` 到行尾当注释。 |
| `/// 文档注释` | 词法上等同 `//`，当前没有单独的文档提取流程。 |
| `/* ... */` | **不支持**块注释。 |

`//` 同时是整除运算符，因此有一条重要的消歧规则：

```gt
x := a // 5      // 同一行表达式中间：整除
// 这是注释      // 行首：注释
y := 10
// 下一行以 // 开头 → 注释，不会把上一行表达式续起来
```

词法阶段不会直接把 `//` 吞成注释：它把 `//` 之后的同行内容置于“宽容模式”，最终由语法阶段在语句/顶层位置跳过整行。这样 `a // b` 不会静默变成 `a`。

### 2.2 标识符

标识符规则：

- 首字符：`_`、ASCII 字母、或任意非 ASCII 字符（含中文）。
- 后续字符：`_`、数字、ASCII 字母、或任意非 ASCII 字符。
- 关键字不能作为普通标识符使用。

合法示例：

```gt
计数器 := 0
fn 计算面积(半径: f64) -> f64 { 3.14159 * 半径 * 半径 }
let _tmp = 1
```

### 2.3 关键字

完整关键字表（词法层）：

```text
fn let mut const if else while for in return break continue
true false pub import as mod elif struct impl match extern trait
do try expt except fily finally throw raise where
```

上下文关键字/伪关键字（不是词法关键字，但在特定位置被识别）：

| 词 | 用途 |
|---|---|
| `loop` | 计数/无限循环 |
| `go` | 启动线程 |
| `defer` | 延迟执行 |
| `with` | 资源绑定语法糖 |
| `asm` | 内联汇编语句 |
| `comptime` | 编译期求值表达式 |
| `dyn` | trait 对象类型/装箱 |
| `Some` / `None` / `Ok` / `Err` | Option/Result 构造与模式 |
| `self` | 方法接收者 |
| `_` | match 通配模式 |

`mod` 是保留关键字，但当前**没有**顶层模块声明语法；跨文件使用 `import`。

### 2.4 整数字面量

```gt
123
1_000_000
0xFF
0b1010
0o17
```

- 所有整型统一为 `i64`。
- 支持下划线分隔。
- 字面量超出 `i64` 范围会报“整数溢出”。
- 特殊值 `9223372036854775808` 仅在前面有一元负号时被接受为 `i64::MIN`：

```gt
最小 := -9223372036854775808
```

### 2.5 浮点字面量

```gt
3.14
1.5e-3
2E10
```

- 类型为 `f64`。
- 小数点后必须跟数字（`1.` 不是合法浮点字面量）。
- 支持指数 `e/E`，指数可带符号。

### 2.6 decimal 字面量

数字后紧跟 `d`，且 `d` 后不是标识符字符：

```gt
0.1d
3.14d
1d
2.5e2d
```

类型为 `decimal`，保留原文本，运行时用任意精度十进制表示。

### 2.7 字符字面量

```gt
'a'
'\n'
'\x41'
```

- 字符字面量的值是一个 `int`（Unicode 标量值），因此没有独立的 `char` 类型。
- 支持转义 `\n \t \r \b \f \v \a \e \0 \\ \' \xHH`。
- 只允许单个字符。

### 2.8 布尔字面量

```gt
true
false
```

### 2.9 字符串字面量

普通字符串：

```gt
"hello"
"行1\n行2"
"制表\t结束"
"十六进制 \x41"
"Unicode \u4F60"
"Unicode \u{1F600}"
"字面美元 \$name"
```

支持的转义：

| 转义 | 含义 |
|---|---|
| `\n` | 换行 |
| `\t` | 制表 |
| `\r` | 回车 |
| `\b` | 退格 |
| `\f` | 换页 |
| `\v` | 垂直制表 |
| `\a` | 响铃 |
| `\0` | NUL |
| `\e` | ESC（0x1B） |
| `\xHH` | 1–2 位十六进制 ASCII |
| `\uXXXX` | 4 位十六进制 Unicode |
| `\u{...}` | 任意长度十六进制 Unicode |
| `\\` / `\"` / `\'` / `\{` / `\}` | 字面字符 |
| `\$` | 字面美元符号，阻止插值 |

字符串底层是 NUL 结尾的 UTF-8 字节串。

### 2.10 原始字符串

```gt
r"C:\path\no\escape"
r"$name 不会插值"
```

- `r"..."` 内部不解转义、不做插值。
- 内部不能包含 `"`。

### 2.11 字符串插值

普通字符串支持两种插值：

```gt
name := "世界"
put("你好，$name")
put("你好，${name}")
put("1 + 2 = ${1 + 2}")
put("嵌套：${str(int("42") + 1)}")
```

规则：

- `$name`：插入一个标识符表达式的值。
- `${expr}`：插入任意表达式的值，花括号可嵌套。
- 单独的 `$` 按字面量处理；需要字面 `$name` 时写 `\$name`。
- 单个 `"${x}"` 的结果仍是**字符串**，不会退化为 `x` 自身。
- 插值只支持可格式化的类型：
  - `int`、`f64`、`bool`、`str`、`decimal`；
  - 结构体需要有 `to_str` 方法（通常由 `@derive(Debug)` 或 `@derive(Display)` 生成），否则编译报错；
  - 容器/元组等复杂类型在插值中没有通用的 `to_str`，建议先用 `put()` 或显式拼接。
- `${...}` 内部按表达式词法分析，`//` 仍可作整除，不会当注释。

---

## 3. 运算符与优先级

### 3.1 运算符完整列表

| 类别 | 运算符 |
|---|---|
| 算术 | `+` `-` `*` `/` `//` `%` |
| 比较 | `==` `!=` `<` `<=` `>` `>=` |
| 逻辑 | `&&` `\|\|` `!` |
| 位运算 | `&` `\|` `^` `~` `<<` `>>` |
| 赋值 | `=` `+=` `-=` `*=` `/=` `%=` `&=` `\|=` `^=` `<<=` `>>=` |
| 自增自减 | `++` `--` |
| 范围 | `..` |
| 其他 | `?:` 形式的三元（写作 `a if c else b`）、`??`、`?.`、`\|>`、`in`、`?`、`=>`、`->`、`::`、`:=`、`@`、`&`/`&mut` |

### 3.2 二元运算符优先级

数值越大结合越紧；同一优先级左结合（`??` 除外，右结合）。

| 优先级 | 运算符 | 说明 |
|---:|---|---|
| 1 | `\|\|` | 逻辑或，短路 |
| 2 | `&&` | 逻辑与，短路 |
| 3 | `\|` | 按位或 |
| 4 | `^` | 按位异或 |
| 5 | `&` | 按位与 |
| 6 | `==` `!=` | 相等比较 |
| 7 | `<` `<=` `>` `>=` | 大小比较 |
| 8 | `<<` `>>` | 移位 |
| 9 | `+` `-` | 加减 |
| 10 | `*` `/` `//` `%` | 乘、除、整除、取余 |

表达式层还有几个“最低优先级”的特殊形式，只在 `min_prec == 0` 时处理：

```gt
a if cond else b     // 三元，最低优先级
a ?? b               // Option 空合并，右结合
x |> f               // 管道，左结合
k in container       // 成员测试，等价 has(container, k)
```

### 3.3 一元与后缀

```gt
-x          // 取负
!x          // 逻辑非（要求 bool）
~x          // 按位取反（要求 int）
&x          // 共享借用
&mut x      // 独占借用
x?          // Result/Option 传播
x.field     // 字段访问
x?.field    // Option 可选链
x[i]        // 下标
x[lo..hi]   // 切片
x(args)     // 调用
```

### 3.4 换行规则

为避免把下一行的一元运算符误接到上一行表达式，以下符号**出现在新行行首**时会终止上一行表达式：

```text
+  -  *  &  !  ~  //
```

因此：

```gt
x := 1
-2            // 新语句（表达式语句）

y := 1 +
     2        // 合法：+ 不在下一行行首
```

### 3.5 赋值不是表达式

赋值、复合赋值、`++`/`--` 都是**语句**，不能出现在表达式位置：

```gt
if x = 1 { }        // 非法：条件里不能赋值
y := (x = 1)        // 非法
```

---

## 4. 类型系统

### 4.1 类型总表

| 类型 | 写法 | 语义 | Copy/Move |
|---|---|---|---|
| 整数 | `int`、`i64`、`i8`…`u64`、`isize`、`usize`、`char` | 统一为 64 位有符号整数 | Copy |
| 浮点 | `f64`、`f32`、`float` | 双精度浮点 | Copy |
| 布尔 | `bool` | `true` / `false` | Copy |
| 字符串 | `str`、`string` | NUL 结尾 UTF-8 字节串 | Move |
| 十进制 | `decimal`、`dec` | 任意精度十进制（堆对象） | Move |
| 定长数组 | `[T; N]` | 连续 N 个 T，栈分配 | Move |
| 列表 | `list`、`list[T]`、`List[T]` | 动态数组，引用语义 | Copy（句柄） |
| 集合 | `set`、`set[T]`、`Set[T]` | 哈希集合，引用语义 | Copy（句柄） |
| 映射 | `map`、`map[K,V]`、`dict` | 哈希表，引用语义 | Copy（句柄） |
| 元组 | `(T1, T2, ...)` | 堆块，`t.0` 访问 | Move |
| 结构体 | `struct Name { ... }` | 字段各占 8 字节槽 | Move |
| 枚举 | `enum Name { ... }` | 堆块 `[tag, payload...]` | Move |
| Option | `?T`、`Option[T]` | `Some(T)` / `None` | Move |
| Result | `Result[T, E]` | `Ok(T)` / `Err(E)` | Move |
| trait 对象 | `dyn Trait` | 数据指针 + vtable | Move |
| 共享借用 | `&T` | 编译期借用标记 | Copy |
| 独占借用 | `&mut T` | 编译期独占借用 | Copy |
| 闭包 | `\|T1, T2\| -> R` | `[fn_ptr, captures...]` | Move |
| 泛型参数 | `T` | 单态化前占位 | 取决于实例化 |
| 空 | `void` | 无值 | Copy |

说明：

- 所有整型在类型系统中归一为 `I64`，没有独立位宽检查。
- `str` 的长度、索引、`substr`、`find` 默认按**字节**计算；字符数用 `utf8_len`（需 `import string`）。
- `decimal` 不使用浮点表示，适合 `0.1d + 0.2d == 0.3d` 这类精确计算。
- `?T` 是 `Option[T]` 的简写；`!` 不是独立类型，`-> !` 被接受并等价于无返回类型。

### 4.2 类型别名与归一化

| 注解写法 | 归一化结果 |
|---|---|
| `int`、`i64`、`i8`、`i16`、`i32`、`u8`、`u16`、`u32`、`u64`、`isize`、`usize`、`char` | `i64` |
| `f32`、`f64`、`float` | `f64` |
| `decimal`、`dec` | `decimal` |
| `str`、`string` | `str` |
| `list`、`List` | `list` |
| `set`、`Set` | `set` |
| `map`、`Map`、`dict` | `map` |
| `Option`、`option`、`?T` | `Option[T]` |
| `Result`、`result` | `Result[T, E]` |
| 未识别的名字 | 按结构体/具名类型处理（`Struct(name)`） |

### 4.3 赋值兼容与数值提升

`expected` 能否接收 `actual`：

- `Unknown` 双向放行（推断中间态）。
- 同类型直接通过。
- `int` → `f64` 隐式提升；反过来不行。
- `int` / `f64` → `decimal` 隐式提升；`decimal` 不隐式降级。
- 数组：元素类型和长度都必须兼容。
- `list`/`set`/`map`/`Option`/`Result`：元素类型递归兼容。
- 结构体：同名兼容。
- `Struct`/`Enum` → `dyn Trait`：允许自动装箱。
- `&mut T` → `&T`：允许。
- `&T` / `&mut T` → `T`：允许（借用自动解引用）。
- 闭包：参数个数/类型和返回类型兼容；空参数列表或 `Unknown` 返回视为通配。
- 泛型参数在单态化前对任意类型放行。

数值二元运算的公共类型：

```text
int + int   -> int
int + f64   -> f64
f64 + int   -> f64
decimal 参与 -> decimal
```

### 4.4 类型推断

- 变量：`x := v`、`a = v`、`let mut x = v` 由右值推断。
- 显式：`let x: T = v`、参数注解、返回注解、结构体字段注解。
- 双向推断：右值类型未知（例如 `list()`、`None`）时，用左值声明类型回填。
- 函数参数未注解：按调用点实参推断；未调用时可能保持 `Unknown`。
- 函数返回未注解：由函数体尾表达式/`return` 推断。
- 容器元素类型：首次 `push` / `m[k] = v` 时可细化 `Unknown` 元素类型。
- `match` 各分支结果做类型合并。
- 推断结束仍有 `Unknown` 时，多数场景按 `i64` 处理。

### 4.5 泛型与约束

泛型函数：

```gt
fn 恒等[T](x: T) -> T { x }

fn 最大[T](a: T, b: T) -> T where T: Ord {
    if a > b { a } else { b }
}
```

- 泛型函数在调用点做**单态化**，为每组具体类型生成一个实例。
- 支持内联约束：`fn f[T: A + B](x: T) -> T`。
- 支持 `where T: Trait, U: Trait2`。
- 约束校验规则：
  - 用户显式 `impl Trait for Type`；
  - 空白实现 `impl[T] Trait for T` 对任意类型满足；
  - 内置近似满足关系：`int`/`f64`/`str`/`bool` 天然满足 `Ord`、`PartialOrd`、`Eq`、`PartialEq`、`Hash`、`Clone`、`Debug`、`Display`、`Copy`、`Default`。
- 泛型结构体：

```gt
struct 盒[T] { v: T }

fn main() {
    b := 盒 { v: 42 }     // 从字段值推断 T=int
    put(b.v)
}
```

注意：当前**泛型结构体字面量不写 `[T]`**，写 `盒[int] { ... }` 不会被解析为结构体字面量。

- 泛型枚举语法可解析，但当前单态化主要覆盖结构体与函数；复杂泛型枚举请先用具体类型验证。

### 4.6 trait 对象与自动装箱

```gt
trait 形状 {
    fn 面积(self) -> f64
}

struct 圆 { r: f64 }
impl 形状 for 圆 {
    fn 面积(self) -> f64 { 3.14159 * self.r * self.r }
}

fn 打印面积(s: dyn 形状) {
    put(s.面积())
}

fn main() {
    打印面积(圆 { r: 2.0 })          // struct 实参自动装箱
    d := dyn 形状(圆 { r: 3.0 })     // 显式装箱
    put(d.面积())                    // vtable 动态分发
}
```

- `dyn Trait` 是胖指针：数据 + vtable。
- 把 `struct`/`enum` 传给 `dyn Trait` 形参时自动装箱。
- `list[dyn Trait]` 的 `push` 也支持自动装箱。
- `impl Trait` 出现在返回类型时等价于 `dyn Trait`。
- 当前没有 trait 向上转型、向下转型（downcast）语法。

### 4.7 所有权与借用

Copy 规则（决定赋值/传参是否 move）：

| 类型 | 是否 Copy |
|---|---|
| `int`、`f64`、`bool`、`void` | 是 |
| `&T`、`&mut T` | 是 |
| `list`、`set`、`map` | 是（句柄共享） |
| `str` | 否 |
| `struct` | 否 |
| `[T; N]` | 否 |
| 闭包 | 否 |
| `tuple`、`enum`、`Option`、`Result`、`dyn`、`decimal` | 否 |

规则：

- 非 Copy 值按值传递/赋值即 move，之后使用原变量会报“使用了已移动的值”。
- 借用 `&x` / `&mut x` 是编译期检查，代码生成阶段按值透传，不做真实指针运算。
- `list`/`set`/`map` 是引用语义句柄，赋值不会 move，两个变量指向同一容器。
- 借用冲突：
  - 同一变量/字段上，`&mut` 与其他任何借用互斥；
  - 两个共享 `&` 可共存；
  - 不同字段的借用互不冲突；
  - 不能给正被借用的变量/字段赋值；
  - 不能 move 正被借用的值。
- 流敏感 NLL：
  - 借用在“持有它的变量最后一次使用”之后失效；
  - `if` 两分支状态取并集（保守）；
  - `return`/`break`/`continue` 之后的语句不再检查；
  - 循环体可能执行 0 次，体外状态取“体前 ∪ 体后”。
- 不允许返回局部值语义变量的借用（悬垂引用）。
- 借用自动解引用：

```gt
struct 点 { x: int, y: int }

p := 点 { x: 1, y: 2 }
r := &p
put(r.x)        // 等价 p.x
m := &mut p
m.x = 9         // 可写字段
```

---

## 5. 变量、常量与作用域

### 5.1 声明形式

```gt
a = 1              // 裸赋值：未定义时自动声明，类型推断，可变
x := 2             // 推导声明，可变，可改类型
let mut y = 3      // 推导声明，可变，可改类型
let n: int = 4     // 显式类型，不可变，不可改类型
let mut m: int = 5 // 显式类型，可变，但不可改类型
const K = 6        // 常量，编译期求值，不可变
const P: f64 = 3.14
```

| 形式 | 可变 | 可改类型 | 说明 |
|---|---|---|---|
| `a = v`（未定义） | 是 | 是 | 自动声明 |
| `x := v` | 是 | 是 | 推导 |
| `let mut x = v` | 是 | 是 | 推导 |
| `let x = v` | 否 | — | 不可赋值 |
| `let x: T = v` | 否 | 否 | 显式固定 |
| `let mut x: T = v` | 是 | 否 | 显式固定类型 |
| `const K = v` | 否 | 否 | 编译期常量 |

显式类型的变量在纯赋值时，若右值类型与原类型**不同**会报错（即使数值可兼容）：

```gt
let mut n: int = 1
n = 2          // 合法
n = 2.5        // 非法：不能改变显式类型
```

### 5.2 元组解构

```gt
let (a, b) = (1, 2)
let mut (x, y) = (3, 4)
```

- 只支持 `let (名字, 名字, ...) = 表达式`。
- 解构变量都是独立变量；`mut` 作用于全部名字。
- 不支持嵌套元组解构、结构体解构、`_` 占位。

### 5.3 多重赋值 / 交换

```gt
a, b = b, a
x, y, z = f()
```

- 左侧只能是多个标识符。
- 右侧可以是显式元组 `(b, a)`，也可以是逗号分隔的多个表达式。
- 展开为临时变量 + 逐字段赋值，因此交换安全。

### 5.4 自增自减与复合赋值

```gt
i++
i--
n += 1
n -= 2
n *= 3
n /= 4
n %= 5
n &= mask
n |= bit
n ^= bit
n <<= 1
n >>= 1
```

- `++`/`--` 只能用于简单变量名，是语句，不是表达式。
- 支持 `+= -= *= /= %= &= |= ^= <<= >>=`。
- 不支持 `//=`、`??=`。
- 数组/列表元素赋值：`a[i] = v`、`a[i] += v`。
- 字段赋值：`obj.field = v`、`obj.field += v`。
- 不支持链式左值赋值，如 `a[i][j] = v`、`a.b.c = v`、`a[i].f = v`。

### 5.5 作用域与遮蔽

- 函数体、`if`/`elif`/`else`、`while`、`do`、`for`、`match` 分支、`try`/`expt`/`fily` 分支有独立作用域。
- **裸 `{}` 块不引入新作用域**（为了让解构展开的临时变量可见）。
- 内层作用域可以声明同名变量遮蔽外层。
- 同一作用域内重复声明同名变量也会覆盖前一个（不报错）。

```gt
x := 1
{
    x := 2       // 裸块不隔离：这里的 x 覆盖外层 x
}
put(x)           // 2
```

### 5.6 常量

```gt
const 圆周率: f64 = 3.14159265358979
const 上限 = 100

fn main() {
    const 局部 = 10
    put(圆周率 * 2.0)
}
```

- 常量必须有初始值，不能只声明。
- 常量在编译期求值，可用于数组长度、全局常量、`comptime`。
- 支持的常量表达式：字面量、已定义常量、`+ - * / // %`、位运算、比较、一元负号/按位取反。
- **不支持**逻辑运算 `&&`/`||` 的常量折叠，也**不支持字符串拼接**作为常量表达式。
- 常量不可赋值；局部常量同样不可变。

---

## 6. 控制流

### 6.1 if / elif / else

```gt
if cond {
    ...
} elif cond2 {
    ...
} else {
    ...
}
```

- 条件必须是 `bool`（`Unknown` 放行），没有 Python 式真值判断。
- `elif` 是 `else if` 的语法糖。
- `if` 可以作为表达式：

```gt
sign := if x > 0 { 1 } else if x < 0 { -1 } else { 0 }
```

- 作为表达式时，分支块尾表达式是值；没有 `else` 时值为默认零值/`void`。

### 6.2 if let

```gt
if let Some(v) = opt {
    put(v)
} else {
    put("none")
}
```

- 语法：`if let 模式 = 表达式 { ... } [else { ... }]`。
- 支持 `Some(x)`、`None`、`Ok(v)`、`Err(e)`、`枚举::变体(x)`、裸标识符。
- 可继续接 `else if` / `else if let`。

### 6.3 while / while let

```gt
while cond {
    ...
}

while let Some(v) = 队列.pop() {
    put(v)
}
```

- 条件必须是 `bool`。
- `while let` 展开为“匹配则执行，否则 break”。
- `while` **没有** `else` 分支。

### 6.4 do-while

```gt
do {
    ...
} while cond
```

- 先执行一次循环体，再判断条件。
- 作为语句使用；`do { ... }` 也可在表达式位置作为块表达式（见 9.10）。

### 6.5 loop

```gt
loop 3 {          // 重复 3 次，等价 for _ in 0..3
    put("hi")
}

loop {            // 无限循环，等价 while true
    if done { break }
}
```

- `loop N` 中的 N 是表达式，范围 `0..N`，上界不含。
- N <= 0 时不执行循环体。

### 6.6 for 循环

范围循环（上界不含）：

```gt
for i in 0..10 {
    put(i)
}
```

遍历容器：

```gt
for v in 数组 { ... }       // [T; N]
for v in 列表 { ... }       // list[T]
for c in 字符串 { ... }      // 按 UTF-8 字符遍历，c 是 str
for v in 集合 { ... }       // set[T]
for k in 映射 { ... }       // 遍历键
```

- 范围循环变量是 `int`。
- 字符串遍历按 Unicode 字符，不是字节。
- 集合/映射遍历顺序为插入顺序（底层线性数组顺序）。
- 遍历是**借用**，不会 move 被遍历的容器。

`for ... else`：

```gt
for x in 列表 {
    if 找到(x) { break }
} else {
    put("没有 break，正常结束")
}
```

- 只有循环**正常走完**（没有 `break`）时执行 `else`。
- `while` 没有 `else`。

### 6.7 标签循环

```gt
outer: for i in 0..3 {
    for j in 0..3 {
        if j == 1 { continue outer }
        if i == 2 { break outer }
        put("$i,$j")
    }
}
```

- 标签只支持 `for` 和 `while`。
- `break 标签` / `continue 标签` 跳到对应循环。
- `loop` 不能直接加标签。

### 6.8 break / continue / return

```gt
break
break outer
continue
continue outer
return
return expr
```

- `break`/`continue` 只能出现在循环内。
- 标签必须对应外层标签循环。
- `return` 不带值时返回 `void`/零值。
- 函数体最后一个表达式是隐式返回值：

```gt
fn 加(a: int, b: int) -> int {
    a + b
}
```

- `main` 中 `return` 或不写返回都生成退出码 0；需要其它退出码用 `os.exit`。

### 6.9 match

```gt
match 值 {
    1 => { put("一") }
    2 | 3 => { put("二或三") }
    4..10 => { put("四到九") }
    n if n > 100 => { put("很大：$n") }
    _ => { put("其它") }
}
```

规则：

- **每个分支体必须是块 `{ ... }`**，不能写 `1 => 2`。
- 分支之间可用逗号分隔，也可省略逗号（块结束即可）。
- 模式支持：
  - 字面量：`1`、`"x"`、`true`、`1.5`；
  - 范围：`lo..hi`，含 `lo` 不含 `hi`；
  - OR：`a | b | c`，会拆成多个分支；
  - 通配：`_`；
  - 裸标识符绑定：`n => ...`，把主体绑定到 `n`；若同名变量已存在，则退化为“比较”；
  - `Some(v)` / `None` / `Ok(v)` / `Err(e)`，支持嵌套解构，如 `Some(Some(v))`；
  - 枚举变体解构：`形状::Circle(r)`、`形状::Rect(w, h)`，支持嵌套。
- 守卫：`pattern if cond => { ... }`。
- 不支持 `n @ pattern` 绑定语法。
- 不支持结构体解构模式、元组解构模式；需要解构时先用 `let (a, b) = t`。

穷尽性检查：

| 主体类型 | 要求 |
|---|---|
| `bool` | 必须同时覆盖 `true` 和 `false`，或有 `_` |
| 用户 `enum` | 必须列出全部变体，或有 `_` |
| `Option[T]` | 必须同时有 `Some` 和 `None`，或有 `_` |
| `Result[T,E]` | 必须同时有 `Ok` 和 `Err`，或有 `_` |
| `int` / `f64` / `str` | 必须有 `_` 兜底 |
| 其它类型 | 保守放行 |

带守卫的分支**不计入**穷尽性。

`match` 也可作为表达式：

```gt
名称 := match code {
    200 => { "OK" }
    404 => { "Not Found" }
    _ => { "Unknown" }
}
```

### 6.10 defer

```gt
fn 处理() {
    defer put("结束")
    defer put("先执行这个")   // LIFO：后注册先执行
    put("主体")
}
```

输出：

```text
主体
先执行这个
结束
```

关键语义：

- `defer` 在**编译期**登记到当前函数，函数返回时逆序执行。
- 所有 `return` 之前都会执行已登记的 defer。
- 函数自然结束（尾表达式）也会执行。
- `defer` 不是块级作用域销毁；在循环体内写一次 `defer`，运行时也只登记一次（不会每次迭代都加一个）。

### 6.11 with

```gt
with 打开文件("a.txt") as f {
    put(read_all(f))
}
```

- 语法糖，展开为 `let name = 表达式; { ... }`。
- 省略 `as name` 时绑定名为 `__with`。
- 没有自动 `close()` 语义；需要关闭时自行调用。

### 6.12 asm

```gt
asm {
    nop
    mov eax, 1
}
```

- 语法：`asm { 指令; 指令 }`，分号或换行分隔。
- 指令文本会原样交给 LLVM 内联汇编。
- 与目标平台/LLVM 版本强相关，非可移植代码。

---

## 7. 函数、闭包与一等函数

### 7.1 函数定义

```gt
fn 加(a: int, b: int) -> int {
    a + b
}

fn 无返回(x: int) {
    put(x)
}

fn 推导(a, b) {         // 参数类型可省略
    a + b
}
```

完整语法：

```text
fn 名字 [类型参数] (参数列表) [-> 返回类型] [where 约束列表] { 函数体 }
```

参数：

```gt
fn 默认参数(x: int = 10) { put(x) }
fn 多参数(a: int, b: str = "x") { ... }

默认参数()             // 使用默认值
默认参数(5)            // 覆盖
```

- 默认参数应放在参数列表末尾。
- 命名参数：

```gt
fn 创建(名字: str, 年龄: int = 0) { ... }

创建(名字: "张三", 年龄: 18)
创建("李四", 年龄: 20)
```

- 命名参数按形参名重排；位置参数在前，命名参数在后。
- 方法调用（`obj.m(...)`）当前不走命名参数重排，建议只用位置参数。

返回：

- 返回类型可省略，默认 `void`（也可由体会推断）。
- `-> !` 被接受，等价于无返回类型。
- 尾表达式即返回值：

```gt
fn 平方(x: int) -> int { x * x }
```

### 7.2 嵌套函数

```gt
fn outer() {
    fn inner(x: int) -> int { x * 2 }
    put(inner(3))
}
```

- 嵌套函数会被提升到顶层，生成唯一名字。
- 嵌套函数**不捕获**外层局部变量（对齐 Rust 嵌套 fn），但可以调用外层函数、其它顶层函数、同层嵌套函数和自身递归。

### 7.3 闭包

```gt
|x| x * 2
|x: int| x * x
|x: int| -> int { x * x }
|| 42
x => x + 1          // 单参数箭头函数语法糖
```

- 闭包体可以是单个表达式，也可以是块；块尾表达式是返回值。
- 参数类型可省略或标注。
- 返回类型可省略，也可写 `-> T`。
- 闭包捕获外层变量时按**值快照**捕获：
  - 标量在创建闭包时复制；
  - `list`/`set`/`map` 是句柄，捕获后与原变量共享同一容器；
  - 闭包内对捕获标量的重新赋值不会更新外层变量。
- 闭包可以：

```gt
n := 10
f := |x: int| x + n
put(f(5))                  // 15

fn 造乘(n: int) {
    return |x: int| x * n
}
m3 := 造乘(3)
put(m3(10))                // 30
```

### 7.4 函数作一等值

顶层函数名可以直接出现在值位置：

```gt
fn 加一(x: int) -> int { x + 1 }

g := 加一              // 存变量（自动包装为无捕获闭包）
put(g(10))             // 11

应用(加一, 5)           // 作实参
fs := list()
push(fs, 加一)
put(fs[0](5))          // 任意表达式作 callee
```

- 任意表达式都可作 callee：`fs[0](5)`、`(f)(10)`、`工厂()(3)`。
- 高阶函数参数可省略类型注解，由调用点推断为闭包。
- 闭包类型注解是支持的：

```gt
fn 应用(f: |int| -> int, x: int) -> int {
    f(x)
}
```

### 7.5 高阶函数与返回闭包

```gt
fn 折叠(f, init: int, xs: list) -> int {
    acc := init
    i := 0
    while i < len(xs) {
        acc = f(acc, xs[i])
        i = i + 1
    }
    return acc
}

put(折叠(|a: int, b: int| a + b, 0, [1, 2, 3]))
```

- 无标注的 `f` 在调用点被推断为闭包。
- 函数可以返回闭包；返回闭包会被提升并携带捕获环境。

---

## 8. 结构体、枚举、trait 与 impl

### 8.1 结构体

```gt
struct 点 {
    x: int
    y: int
}

p := 点 { x: 1, y: 2 }
put(p.x)
p.y = 9
```

- 字段之间可用逗号或换行分隔，尾逗号可选。
- 字段类型可省略，默认按 `int`（`i64`）处理。
- 字段按声明顺序各占 8 字节槽；`f64` 按位存储，`bool` 存 0/1，指针存 8 字节。
- 构造时必须写 `类型名 { 字段: 值, ... }`，字段顺序任意。
- 未提供的字段会被初始化为 0/空指针。
- 不支持字段简写 `Point { x, y }`。
- 匿名结构体、结构体更新语法 `..other` 不支持。

泛型结构体：

```gt
struct 盒[T] { v: T }

b := 盒 { v: 42 }       // 推断 T=int
```

结构体方法：

```gt
struct 点 { x: int, y: int }

impl 点 {
    fn 长度平方(self) -> int {
        self.x * self.x + self.y * self.y
    }
}

p := 点 { x: 3, y: 4 }
put(p.长度平方())        // 25
```

- 方法第一个参数通常写 `self`；也接受 `&self` / `&mut self` 的写法，但借用语义仍由所有权检查器按值处理。
- 方法调用 `obj.m(args)` 会降级为 `类型__m(obj, args)`。
- 方法链：`工厂().方法()`、`列表[0].方法()` 支持。

### 8.2 枚举

```gt
enum 形状 {
    Circle(f64)
    Rect(f64, f64)
    Unit
}

s := 形状::Circle(2.0)
r := 形状::Rect(3.0, 4.0)
u := 形状::Unit
```

- 变体可以带 0 个或多个载荷，载荷是位置参数，不是命名字段。
- 变体之间用逗号或换行分隔，尾逗号可选。
- 不支持显式判别值（`= 1`）。
- 运行时表示：堆块 `[tag, payload0, payload1, ...]`。
- `==` / `!=` 只比较变体 tag，不比较载荷。
- `put(enum)` 会打印 `类型::变体`，有载荷时打印 `类型::变体(载荷...)`。
- `@derive(Debug)` 在枚举上生成 `to_str`，但只返回 `类型::变体`，不展开载荷。
- 枚举值**不能直接**用 `e.方法()` 调用 `impl` 方法（方法解析只对结构体 receiver 生效）；需要先装箱：`d := dyn Trait(e); d.方法()`，或把逻辑写成普通函数 + `match`。

### 8.3 trait

```gt
trait 形状 {
    fn 面积(self) -> f64
}

trait 可命名: 形状 {                 // 父 trait
    fn 名字(self) -> str
    fn 描述(self) -> str {          // 默认方法
        "形状：" + self.名字()
    }
}
```

支持：

- 方法签名（无 body）。
- 默认方法（带 body）。
- 父 trait：`trait A: B, C { ... }`。
- 关联类型声明：`type Item`。
- 方法第一个参数通常是 `self`；带默认体时可以省略 self（但调用语义仍按实例方法处理）。

### 8.4 impl

固有实现：

```gt
impl 点 {
    fn 加(self, o: 点) -> 点 {
        点 { x: self.x + o.x, y: self.y + o.y }
    }
}
```

trait 实现：

```gt
impl 形状 for 圆 {
    fn 面积(self) -> f64 {
        3.14159 * self.r * self.r
    }
}
```

泛型 / blanket 实现：

```gt
impl[T] 打印 for T {
    fn 打印(self) { put(self) }
}
```

关联类型绑定：

```gt
trait 容器 {
    type Item
    fn 取(self) -> int
}

impl 容器 for 盒 {
    type Item = int
    fn 取(self) -> int { self.v }
}
```

说明：

- `impl[T]` 泛型 impl、`impl[T] Trait for T` 空白实现、关联类型 `type Item = X` 的语法与单态化路径已接入；复杂组合建议先用小例子验证。
- `impl` 块内只允许 `fn` 和 `type`。
- 不支持为内置类型添加扩展方法（`impl int { ... }` 的方法无法按 `x.m()` 解析）。
- 可以为枚举写 `impl Trait for Enum`，但枚举值直接 `e.m()` 不会解析；请通过 `dyn Trait(e)` 装箱后调用，或用普通函数 + `match`。

### 8.5 运算符重载

```gt
impl 向量 {
    fn add(self, o: 向量) -> 向量 { ... }
    fn sub(self, o: 向量) -> 向量 { ... }
    fn eq(self, o: 向量) -> bool { ... }
    fn lt(self, o: 向量) -> bool { ... }
    fn neg(self) -> 向量 { ... }
}
```

| 运算符 | 方法名 |
|---|---|
| `+` | `add` |
| `-` | `sub` |
| `*` | `mul` |
| `/` | `div` |
| `%` | `rem` |
| `==` | `eq` |
| `!=` | `ne` |
| `<` | `lt` |
| `<=` | `le` |
| `>` | `gt` |
| `>=` | `ge` |
| `-x` | `neg` |

- 只对同名的结构体类型生效。
- `==`/`!=` 的结果是 `bool`；算术/比较的结果类型是对应结构体（比较需返回 bool）。
- 没有重载 `&&`、`||`、位运算、下标、调用运算符。
- 未实现对应方法时，结构体参与运算符会在单态化/调用阶段报未定义函数。

### 8.6 @derive

```gt
@derive(Debug, Clone, Eq)
struct 点 { x: int, y: int }

@derive(Debug)
enum 颜色 { Red Green Blue }
```

| 派生 | 生成的方法 | 语义 |
|---|---|---|
| `Eq` | `eq`、`ne` | 逐字段相等/不等 |
| `PartialEq` | `eq` | 仅相等 |
| `Clone` | `clone` | 逐字段构造新实例 |
| `Debug` | `to_str` | `类型名 { f: v, ... }`；枚举为 `类型::变体` |
| `Display` | `to_str` | `v1, v2, ...`，不含类型名 |
| `Default` | `default` | 字段零值：`0`/`0.0`/`false`/`""`/`list()`/`set()`/`map()`/`类型.default()` |
| `Hash` | `hash` | FNV-1a 风格逐字段混合，结果 32 位掩码 |
| `Ord` | `cmp`、`lt`、`le`、`gt`、`ge` | 逐字段字典序 |

注意：

- `Debug` 与 `Display` 都生成 `to_str`，不要同时派生。
- 枚举当前只处理 `Debug` 派生。
- `Hash` 只是生成一个 `hash()` 方法，不会自动用于 `map` 的键哈希。
- `@derive` 必须写在 `struct`/`enum` 之前，可与其他属性混用。

### 8.7 其他属性

```gt
@inline
@noinline
@packed
@cold
@naked
@align(16)
@section(".text")
@export("my_symbol")
@symbol("my_symbol")
@test
fn f() { ... }
```

当前行为：

- `@export("sym")` / `@symbol("sym")`：覆盖生成符号名。
- 带任何函数属性的函数不会被 AST 优化器内联。
- `@test`：解析时忽略。
- `@inline`/`@noinline`/`@packed`/`@cold`/`@naked`/`@align`/`@section`：语法接受并记录，当前没有对应的 LLVM 代码生成行为（`@export`/`@symbol` 除外）。

---

## 9. 表达式详解

### 9.1 字面量与标识符

```gt
42
3.14
3.14d
true
"text"
r"raw"
'a'
name
模块.名字
```

- `a.b.c` 和 `a::b::c` 都会折叠为点分名字。
- `Name::Variant` 是枚举构造；`模块.类型 { ... }` 是限定结构体字面量。

### 9.2 算术

```gt
a + b
a - b
a * b
a / b
a // b
a % b
```

- `int` 的 `/` 是向零截断的 `sdiv`。
- `int` 的 `//` 当前与 `/` 相同（也是 `sdiv`）。
- `f64` 的 `//` 是 `floor(a / b)`。
- `int` 的 `%` 是 `srem`。
- `int` 的 `+ - *` 溢出回绕（C 语义）。
- 除数为 0 会触发运行时错误并退出（`gt_div_zero`）。
- 字符串 `+` 是拼接。
- `decimal` 参与算术时，两侧提升为 decimal。

### 9.3 比较

```gt
a == b
a != b
a < b
a <= b
a > b
a >= b
```

- 数值之间可比较。
- `bool` 之间可比较。
- `str` 只支持 `==` / `!=`（`strcmp`），不支持 `<` / `>`。
- 枚举的 `==` / `!=` 只比较 tag。
- 结构体比较依赖 `eq`/`ne` 方法（通常 `@derive(Eq)`）。
- 结构体的大小比较依赖 `lt`/`le`/`gt`/`ge`（通常 `@derive(Ord)`）。

### 9.4 逻辑与位运算

```gt
a && b      // 短路，要求 bool
a || b      // 短路，要求 bool
!a          // 逻辑非，要求 bool
a & b       // 按位与，要求 int
a | b       // 按位或，要求 int
a ^ b       // 按位异或，要求 int
~a          // 按位取反，要求 int
a << n      // 左移
a >> n      // 算术右移
```

### 9.5 三元、空合并、可选链、管道、成员测试

三元：

```gt
msg := "成年" if age >= 18 else "未成年"
```

- 最低优先级，右值可继续嵌套。
- `if` 必须在同一行；跨行会被当作语句级 `if`。

空合并（Option）：

```gt
v := opt ?? 0
```

等价于：

```gt
v := match opt {
    Some(x) => { x }
    _ => { 0 }
}
```

- `??` 右结合：`a ?? b ?? c` = `a ?? (b ?? c)`。
- 只适用于 `Option`。

可选链：

```gt
name := user?.name
```

等价于 `match user { Some(v) => Some(v.name), None => None }`。

管道：

```gt
5 |> 加一              // 加一(5)
5 |> 加(1)             // 加(5, 1)
列表 |> 处理           // 处理(列表)
```

- 左值作为右侧调用的第一个实参插入。
- 右侧如果是普通表达式，会作为 callee 做值调用，由类型检查决定是否可调用。

成员测试：

```gt
if k in 映射 { ... }
if x in 列表 { ... }
if v in 集合 { ... }
```

- 等价于 `has(容器, 值)`。
- 只支持 list/set/map（map 检查键）；字符串请用 `import string; contains(s, sub)`。

### 9.6 调用

普通调用：

```gt
f(1, 2)
模块.函数(1)
```

命名参数：

```gt
创建(名字: "张三", 年龄: 18)
```

混合：

```gt
创建("张三", 年龄: 18)
```

方法链：

```gt
obj.方法(1)
工厂().方法()
列表[0].方法()
```

任意表达式作 callee：

```gt
fs[0](5)
(f)(10)
工厂()(3)
```

### 9.7 结构体、枚举、元组、数组

结构体字面量：

```gt
点 { x: 1, y: 2 }
模块.点 { x: 1, y: 2 }
```

枚举构造：

```gt
形状::Circle(2.0)
形状::Unit
模块.形状::Circle(2.0)
```

元组：

```gt
t := (1, "a")
put(t.0)
put(t.1)
```

- 至少两个元素；`(x)` 只是括号表达式。
- 元组字段用数字访问 `t.0`。
- 元组是值语义/堆块，不是引用语义。

数组字面量：

```gt
arr := [1, 2, 3]
// 空数组的元素类型无法推断时，建议直接用 list()
```

- 类型为 `[T; N]`，长度由元素个数确定。
- 元素类型应一致或可兼容。

列表推导：

```gt
平方 := [x * x for x in 0..6]
偶数 := [x for x in 列表 if x % 2 == 0]
```

- 展开为 `acc := list(); for v in iter { if cond { push(acc, expr) } }`。
- `iter` 可以是范围 `a..b` 或任意可遍历容器。

### 9.8 下标、切片、负索引

```gt
arr[0]
lst[i]
s[0]
m["key"]
```

- 数组/list/str 支持整数下标；map 支持键。
- 数组/list/str 支持负索引：`-1` 表示最后一个元素。
- 下标越界会触发运行时错误并退出。
- map 缺失键返回 0/空值（不报错）。

切片：

```gt
arr[1..3]
lst[0..2]
s[0..4]
```

- 上界不含。
- 数组切片返回新的 `list`。
- 列表切片返回新列表（当前实现返回 `list[int]` 形态，元素类型推断有限）。
- 字符串切片按**字节**偏移；可能切断 UTF-8 字符。
- 负切片端点不保证归一化，建议只用非负端点。

字符串索引返回的是**字节值**（`int`），不是字符；字符遍历用 `for c in s`。

### 9.9 `?` 传播

```gt
fn f() -> Result[int, str] {
    x := g()?          // g() 为 Err 时，f 立即返回该 Err
    Ok(x + 1)
}
```

- 支持 `Result` 和 `Option`。
- 在返回 `Result` 的函数中，`?` 解包 `Ok` 值；`Err` 提前返回。
- 在返回 `Option` 的函数中，`?` 解包 `Some`；`None` 提前返回。
- 在 `try { ... }` 块内也可使用，错误会被 `expt` 捕获。
- 不做错误类型转换（`From`），返回的是原 Result/Option。

### 9.10 表达式导向

以下都可以作为表达式：

```gt
x := if c { 1 } else { 2 }
y := match v { 1 => { 10 } _ => { 0 } }
z := try { Ok(1) } expt e { -1 }    // 尾表达式应为 Result；Ok 取 1，Err 取 -1
w := do { 1 + 2 }
k := comptime { 2 * 3 }
```

- `if` 分支、`match` 分支、`try` 块、`do` 块、裸块的最后一条表达式是值。
- `comptime { ... }` 在编译期求值最后表达式；只能折叠为 `int`/`f64`/`bool`/`str` 常量，否则会残留到代码生成阶段报错。

### 9.11 借用表达式

```gt
r := &x
m := &mut x
f(&x)
```

- `&`/`&mut` 只用于编译期借用检查。
- 生成代码时按值传递，不做真实取地址。
- `&` 后不能跟 `&&`（这是逻辑与）。

---

## 10. 错误处理

### 10.1 Result 与 Option

```gt
fn 一半(n: int) -> Result[int, str] {
    if n % 2 != 0 {
        return Err("不是偶数")
    }
    return Ok(n / 2)
}

o := Some(1)
n := None
```

- `Result[T, E]`：`Ok(v)` / `Err(e)`。
- `Option[T]` / `?T`：`Some(v)` / `None`。
- `Ok`/`Err`/`Some`/`None` 是构造器，可直接用于表达式和模式。

### 10.2 `?`、`??`、`?.`

```gt
v := f(21)?                       // Result 传播
x := opt ?? 0                     // Option 默认值
name := user?.name                // Option 链式字段
```

### 10.3 try / expt / fily

```gt
try {
    put("开始")
    throw "出错了"
    put("不会执行")
} expt e {
    put("捕获：$e")
} fily {
    put("总会执行")
}
```

- `try { body } expt [绑定] [if 守卫] { ... } fily { ... }`。
- `expt` 是 `except` 的别名；`fily` 是 `finally` 的别名。
- `throw` 是 `raise` 的别名。
- `fily` 无论正常结束、`throw`、`?` 传播、`return`/`break`/`continue` 都会执行。
- `expt` 绑定值的类型是 `str`；`throw` 任意值会先转成字符串。
- `throw` 要求所在函数返回 `Result`，或位于 `try` 内。
- `try` 可以作为表达式：`body` 的尾表达式应为 `Result`，`Ok(v)` 时表达式值为 `v`，`Err` 时执行 `expt` 分支并取其尾表达式的值。
- 当前代码生成只实现**第一个** `expt` 分支；`expt` 的守卫表达式不参与分支选择。多分支逻辑建议写成嵌套 `match`/`if`，或只用一个 `expt`。

### 10.4 assert

```gt
assert(cond)
assert(cond, "条件不成立")
```

- 条件为假时打印行号和消息，进程以退出码 1 终止。

### 10.5 运行时错误

以下情况会打印 `[运行时错误]` 并 `exit(1)`：

- 整数除零；
- 数组/列表/字符串下标越界；
- 断言失败；
- 未捕获异常（运行时路径）；
- 若启用了溢出检查，还会报告整数溢出（当前默认算术是回绕，见第 19 节）。

---

## 11. 并发

### 11.1 go

```gt
fn 工作者(ch) {
    chan_send(ch, 42)
}

fn main() {
    ch := chan()
    go 工作者(ch)
    put(chan_recv(ch))
}
```

- 语法：`go 函数名(实参...)`，只接受函数标识符，不接受任意表达式。
- fire-and-forget，没有 join/await。
- 运行时使用固定线程池（CPU 核数，限制在 4–64），任务队列长度 256；队列满时回退 `CreateThread`。
- 线程入口固定接收 4 个 `i64` 参数；当前实现最多传递 4 个实参，超出部分不会被线程函数看到。

### 11.2 chan

```gt
ch := chan()                 // 无界通道，返回 int 句柄
chan_send(ch, 42)            // 阻塞发送
v := chan_recv(ch)           // 阻塞接收，返回 int
```

批量：

```gt
sent := chan_send_batch(ch, 列表)      // 发送 list[int]，返回发送数量
got := chan_recv_batch(ch, 10)         // 最多接收 10 个，返回 list[int]
```

- 通道由 `gto.dll` 提供；运行期从 exe 目录、`res/lib`、`GTC_STDLIB_DIR` 等位置加载。
- `chan_send`/`chan_recv` 传输的是 8 字节槽；语言层把接收值类型标为 `int`，建议只传整数。
- 没有 `chan_close`、`select` 等语言内建；GTO 的 C API 提供关闭/多路等待，但未暴露为 GTLang 内置函数。
- 如果 `gto.dll` 加载失败，`chan_recv` 返回 `-1`。

### 11.3 sleep

```gt
sleep(500)      // 毫秒
```

### 11.4 GTO 与锁

`src/GTO/gto.c` 是纯 C 并发框架，提供：

- M:N 协程调度：`gto_init`、`gto_spawn`、`gto_yield`、`gto_wait_all`；
- 有界/无界通道：`gto_chan_new`、`send`、`recv`、`try_send`、`try_recv`、`close`、`len`；
- 互斥锁、读写锁、原子操作、WaitGroup、select、线程池。

这些是 **C API**，不是 GTLang 语言级函数。GTLang 目前只把 `go`、`chan`、`sleep` 暴露为内置；要用其它 GTO 原语，需要通过 `C { ... }` / `extern "C"` 自行桥接。

---

## 12. 模块系统

### 12.1 import 形式

```gt
import math                 // 内置标准库模块（无引号）
import a.b.c                // 用户模块：a/b/c.gt 或 a/b/c/mod.gt
import "工具.gt"            // 按文件导入
import "工具.gt" as 工       // 别名
import c "native.h"         // C 头文件
import c "native.h" as n    // C 头别名
```

### 12.2 解析顺序

对于 `import a.b.c`：

1. 当前文件所在目录下的 `a/b/c.gt`；
2. 当前目录下的 `a/b/c/mod.gt`；
3. `GT_PATH` 环境变量中的每个目录（`;` 分隔）；
4. 从 exe/当前目录/入口目录逐级向上的 `lib/` 目录。

如果找不到同名文件，且模块名是内置标准库模块（`math`、`string`、`file`、`os`、`json`、`toml`、`net`、`http`、`web`、`sql`、`crypto`、`entropy`、`session`、`random`、`ast`、`core`），则视为标准库导入。

### 12.3 别名与访问

```gt
import 数学.向量 as v

v.函数(1)
x := v.类型 { a: 1 }
y := v.枚举::变体
```

- 默认别名是路径最后一段；文件导入默认别名是去掉 `.gt`/`.h` 的文件基名。
- 同一文件可被多次以不同别名导入，只加载一次。
- 导入模块的顶层符号会加 `别名__` 前缀，避免冲突。
- 入口文件不加前缀。

### 12.4 可见性

- `pub fn`、`pub const`、`pub struct` 可被其它模块引用。
- 未标 `pub` 的顶层项只在所属模块内可见。
- 当前导出表覆盖 `fn`/`const`/`struct`；`pub enum`/`pub trait` 语法可写，但跨模块解析尚未纳入导出表，建议把枚举/trait 放在同一模块或通过函数封装。
- `import` 不能带 `pub`。

### 12.5 循环依赖与重复

- 递归加载并检测环路，发现 `a -> b -> a` 会报 `import 环路`。
- 同一规范路径只加载一次。
- 多个 CLI 源文件不是模块关系，而是按顺序拼接成**同一个编译单元**；跨文件共享符号请用 `import`。

---

## 13. C 互操作

### 13.1 内联 C 块

```gt
C {
    #include <math.h>

    static long long 平方(long long x) {
        return x * x;
    }

    static double 平方根(double x) {
        return sqrt(x);
    }

    static const char *标签(long long x) {
        return x > 0 ? "正" : "非正";
    }
}

fn main() {
    put(平方(5))
    put(平方根(2.0))
    put(标签(-1))
}
```

规则：

- `C { ... }` 必须出现在行首（允许前面有空白）。
- 提取发生在词法分析之前，C 代码里的 `#`、引号、注释、反斜杠不会干扰 GTLang 词法。
- 提取时做括号配平，并跳过 C 字符串/字符字面量/注释。
- C 块内容被等长空白替换，因此 GTLang 行号和诊断位置不变。
- 顶层 C 函数会自动解析签名并注册，可直接在 GTLang 中调用。
- 函数头部的 `static` / `inline` 会被自动剥离，使其具有外部链接。
- C 块是独立编译单元：GTLang IR 与 C 代码默认不做跨单元内联；只有在存在 C 块时编译器才会尝试 `-flto`。
- C 函数可以调用 GTLang 顶层函数（`main` 除外），编译器会生成桥接槽并在 `main` 入口填入真实函数地址。

### 13.2 extern "C"

```gt
extern "C" {
    fn puts(s: str) -> int
    fn strlen(s: str) -> int
    fn rand() -> int
}
```

- 只支持 `extern "C"` / `extern "c"`。
- extern 块内只支持 `fn`。
- 参数类型可省略，默认 `int`；返回类型可省略，默认 `void`。
- 声明的函数按 C ABI 调用，需要链接目标符号（系统库、C 块或其它目标文件）。

### 13.3 import c

```gt
import c "native.h" as n

fn main() {
    put(n.原生函数(2.0))
}
```

流程：

1. 读取 `.h`（相对当前模块目录或绝对路径）；
2. 解析其中的函数声明/定义签名；
3. 把 `#include "绝对路径"` 加入 C 块；
4. 如果同目录存在同名 `.c` 文件，自动并入 C 块参与编译；
5. 通过 `别名.函数(...)` 调用。

系统头（如 `math.h`、`stdio.h`）宏和复杂声明较多，推荐用 `C { #include <...> ... }` 写薄包装，而不是直接 `import c`。

### 13.4 类型映射

GTLang → C（C 调用 GTLang 的桥接）：

| GTLang | C |
|---|---|
| `int` | `long long` |
| `f64` | `double` |
| `bool` | `long long`（0/1） |
| `str` | `const char *` |
| `[T; N]` | `void *` |
| 其它 | `long long` |

C → GTLang（解析 C 签名）：

| C | GTLang |
|---|---|
| `void` | `void` |
| `bool` / `_Bool` | `bool` |
| `float` / `double` | `f64` |
| `char *` / `const char *` | `str` |
| 其它指针/整数 | `int`（i64 句柄） |

注意事项：

- GTLang 字符串是 NUL 结尾 UTF-8，可直接传给 C 的 `char *`。
- C 返回的 `char *` 生命周期由 C 侧决定；GTLang 不会自动释放。
- GTLang 的回调桥接要求程序有 `main`，槽在 `main` 入口初始化；不要在全局构造阶段调用桥接函数。
- C 侧函数名与 GTLang 函数名冲突时注意链接符号（可用 `@export` 改名）。

---

## 14. 内置函数完整参考

内置函数无需 `import`。标准库函数需要 `import` 对应模块，见第 15 节。

### 14.1 输出与输入

| 函数 | 签名 | 说明 |
|---|---|---|
| `put(x)` | `(T) -> void` | 打印值并换行 |
| `print(x)` | `(T) -> void` | 打印值，不换行 |
| `read_line()` / `readline()` / `input()` | `() -> str` | 读一行（不含换行） |
| `read_int()` / `readint()` | `() -> int` | 读整数 |

`put` 的格式：

| 类型 | 输出 |
|---|---|
| `int` | `%lld` |
| `f64` | `%g` |
| `bool` | `true` / `false` |
| `str` | 原样 |
| `decimal` | 精确十进制字符串 |
| `[T; N]` | `[a, b, c]` |
| `list[T]` | `[a, b, c]` |
| `set[T]` | `{a, b, c}` |
| `map[K,V]` | `{k: v, ...}` |
| `struct` | `类型名 { f: v, ... }` |
| `enum` | `类型::变体` 或 `类型::变体(载荷...)` |
| `Option` | `Some(v)` / `None` |
| `Result` | `Ok(v)` / `Err(e)` |
| 元组 | `(a, b)` |

### 14.2 转换

| 函数 | 签名 | 说明 |
|---|---|---|
| `str(x)` / `string(x)` | `(标量/Decimal) -> str` | 转字符串 |
| `int(x)` / `i64(x)` | `(标量) -> int` | 字符串解析数字前缀；浮点截断；bool 0/1 |
| `f64(x)` / `float(x)` | `(标量) -> f64` | 字符串解析；整数提升；bool 0.0/1.0 |
| `bool(x)` | `(标量) -> bool` | 数值非 0、字符串非空为真 |
| `decimal(x)` / `dec(x)` | `(int/f64/str/decimal) -> decimal` | 精确十进制构造 |

### 14.3 长度

| 函数 | 签名 | 说明 |
|---|---|---|
| `len(str)` | `(str) -> int` | **字节数**，不是字符数 |
| `len([T;N])` | `([T;N]) -> int` | 固定长度 N |
| `len(list)` / `len(set)` / `len(map)` | `(容器) -> int` | 元素个数 |

### 14.4 容器构造与操作

| 函数 | 签名 | 说明 |
|---|---|---|
| `list()` | `() -> list<Unknown>` | 空列表 |
| `set()` | `() -> set<Unknown>` | 空集合 |
| `map()` / `dict()` | `() -> map<Unknown,Unknown>` | 空映射 |
| `range(n)` | `(int) -> list[int]` | `[0, n)` |
| `range(a, b)` | `(int,int) -> list[int]` | `[a, b)` |
| `push(c, v)` / `append(c, v)` | `(list/set, T) -> void` | 列表追加；集合插入 |
| `pop(list)` | `(list[T]) -> T` | 删除并返回末尾；空列表返回 0 |
| `at(c, i)` | `(list[T], int) -> T` / `(map[K,V], K) -> V` | 访问元素/值；map 缺失返回 0 |
| `insert(map, k, v)` | `(map, K, V) -> void` | 插入/覆盖键值 |
| `insert(set, v)` | `(set, T) -> void` | 插入集合 |
| `has(c, v)` / `contains(c, v)` | `(list/set/map, T) -> bool` | list/set 查值，map 查键 |
| `remove(c, k)` | `(list/set/map, T) -> void` | list 按下标删；set 按值删；map 按键删 |
| `keys(map)` | `(map[K,V]) -> list[K]` | 所有键，插入顺序 |
| `values(map)` | `(map[K,V]) -> list[V]` | 所有值，插入顺序 |

说明：

- `list`/`set`/`map` 是引用语义，传入函数后在函数内修改会影响原容器。
- 当前代码生成只实现**无参**构造；`list(x)`、`set(x)`、`map(k, v)` 虽然能通过类型检查，但运行时不会把实参放入容器。需要初始元素请用 `push` / `insert`。
- `push` 到集合等价 `insert`。
- `remove(list, i)` 的下标越界时静默忽略。
- `remove(set, v)`/`remove(map, k)` 不存在时静默忽略。
- `map` 的键建议使用 `int` 或 `str`；`str` 键按内容哈希/比较，其它类型按槽值/句柄处理。

### 14.5 数值

| 函数 | 签名 | 说明 |
|---|---|---|
| `abs(x)` | `(int/f64) -> 同类型` | 绝对值 |
| `min(a, b)` | `(数值, 数值) -> 公共类型` | 较小值；实际需要 2 个参数 |
| `max(a, b)` | `(数值, 数值) -> 公共类型` | 较大值；实际需要 2 个参数 |
| `sum(list[int])` | `(list[int]) -> int` | 求和 |
| `sum(list[f64])` | `(list[f64]) -> f64` | 求和 |

### 14.6 字符串

| 函数 | 签名 | 说明 |
|---|---|---|
| `substr(s, start, len)` | `(str,int,int) -> str` | 按字节截取；start 越界钳制，len 越界截断 |
| `split(s, sep)` | `(str,str) -> list[str]` | 按分隔符拆分 |
| `join(list, sep)` | `(list[str],str) -> str` | 用分隔符连接 |
| `find(s, sub)` | `(str,str) -> int` | 字节下标；找不到 -1 |
| `upper(s)` | `(str) -> str` | **仅 ASCII** 转大写 |
| `lower(s)` | `(str) -> str` | **仅 ASCII** 转小写 |
| `trim(s)` | `(str) -> str` | 去首尾空格/制表/换行/回车 |
| `repeat(s, n)` | `(str,int) -> str` | 重复 n 次 |
| `replace(s, from, to)` | `(str,str,str) -> str` | 替换全部匹配 |
| `pad_left(s, w[, fill])` / `lpad` | `(str,int[,str]) -> str` | 左填充到宽度（按字节） |
| `pad_right(s, w[, fill])` / `rpad` | `(str,int[,str]) -> str` | 右填充到宽度 |
| `fmt_int(x, w)` | `(int,int) -> str` | 右对齐、空格填充 |

### 14.7 字符串构建器

用于在循环中 O(n) 拼接字符串（避免 `s = s + x` 的 O(n²)）。

| 函数 | 签名 | 说明 |
|---|---|---|
| `sb_new()` | `() -> int` | 新建构建器句柄 |
| `sb_push(h, v)` / `sb_push_str` / `sb_push_int` / `sb_push_i64` / `sb_push_f64` / `sb_push_bool` | `(int, T) -> void` | 追加值，按类型分派 |
| `sb_push_char(h, c)` | `(int,int) -> void` | 追加字符码点/字节 |
| `sb_pop(h)` | `(int) -> void` | 删除最后一个字符 |
| `sb_finish(h)` | `(int) -> str` | 取出结果字符串 |

旧式别名：

| 函数 | 说明 |
|---|---|
| `str_builder()` | 等价 `sb_new()` |
| `sb_append(h, s)` | 追加字符串 |
| `sb_append_int(h, n)` | 追加整数 |

### 14.8 裸内存

| 函数 | 签名 | 说明 |
|---|---|---|
| `mem_alloc(n)` | `(int) -> int` | 分配 n 字节，返回句柄 |
| `mem_free(p)` | `(int) -> void` | 释放 |
| `mem_store_i64(p, off, v)` | `(int,int,int) -> void` | 写 8 字节 |
| `mem_load_i64(p, off)` | `(int,int) -> int` | 读 8 字节 |
| `mem_store_u8(p, off, v)` | `(int,int,int) -> void` | 写 1 字节 |
| `mem_load_u8(p, off)` | `(int,int) -> int` | 读 1 字节 |
| `mem_copy(dst, src, n)` | `(int,int,int) -> void` | 内存复制 |
| `mem_set(p, off, v)` | `(int,int,int) -> void` | 内存填充（按实现） |

裸内存无边界检查，使用需自行保证安全。

### 14.9 并发

| 函数 | 签名 | 说明 |
|---|---|---|
| `chan()` | `() -> int` | 新建无界通道 |
| `chan_send(ch, v)` | `(int, int) -> void` | 阻塞发送 |
| `chan_recv(ch)` | `(int) -> int` | 阻塞接收 |
| `chan_send_batch(ch, list)` | `(int, list[int]) -> int` | 批量发送，返回发送数 |
| `chan_recv_batch(ch, n)` | `(int, int) -> list[int]` | 批量接收，返回实际收到的列表 |
| `sleep(ms)` | `(int) -> void` | 休眠毫秒 |
| `fn_addr(f)` | `(函数名) -> int` | 取顶层函数地址（裸机/回调场景） |

### 14.10 断言与其它

| 函数 | 签名 | 说明 |
|---|---|---|
| `assert(cond)` / `assert(cond, msg)` | `(bool[, str]) -> void` | 失败打印并退出 1 |
| `Some(v)` | `(T) -> Option[T]` | 构造 Option |
| `None` | `Option<Unknown>` | 空 Option |
| `Ok(v)` | `(T) -> Result[T,E]` | 构造成功 Result |
| `Err(e)` | `(E) -> Result[T,E]` | 构造失败 Result |

### 14.11 裸机内建（仅 `*-none` 目标）

裸机目标没有 OS，上表中的大部分标准库不可用；以下内建在 `i686-none` / `x86_64-none`
下直接映射到内嵌 NASM 汇编的运行时桩（`__gt_outb` / `__gt_inb` / `__gt_cli` / `__gt_sti` / `__gt_hlt`），
在其它目标上调用会得到 E405 诊断。

| 函数 | 签名 | 说明 |
|---|---|---|
| `outb(port, value)` | `(int, int) -> void` | 向 I/O 端口写 1 字节（`out dx, al`） |
| `inb(port)` | `(int) -> int` | 从 I/O 端口读 1 字节（`in al, dx`） |
| `cli()` | `() -> void` | 关中断 |
| `sti()` | `() -> void` | 开中断 |
| `hlt()` | `() -> void` | 停机直到中断 |

`put` / `print` 在裸机目标下写 COM1 串口（115200 8N1），可直接用于调试输出；
`main` 返回后运行时执行 `cli; hlt` 停机。

```gt
fn main() -> i64 {
    put("hello, bare metal")
    outb(0x80, 0x41)     // POST 端口，无副作用
    let status = inb(0x3FD)
    if (status & 0x20) != 0 {
        put("uart ready")
    }
    return 0
}
```

编译：

```bash
gtc build boot.gt --target=i686-none -o boot.elf      # 32 位（Multiboot v1，QEMU/GRUB 可直接启动）
gtc build boot.gt --target=x86_64-none -o boot64.elf  # 64 位（需已进入 long mode 的 loader）
qemu-system-i386 -kernel boot.elf -serial stdio -display none
```

32 位镜像在文件偏移 4KB 处带 Multiboot v1 头（`0x1BADB002`），段基址 `0x100000`，
入口 `_start` 先设置 16KB 栈再调用 `main`。

---

## 15. 标准库完整参考

标准库以 DLL 形式随程序启动加载（`math.dll`、`string.dll`、`file.dll` 等），**不需要链接 `.lib`**。

使用前必须 `import <模块>`。例如：

```gt
import math
import string
import file
import os
```

用户定义同名函数会遮蔽标准库函数。

### 15.1 math

```gt
import math

sqrt(2.0)
pow(2.0, 10.0)
pi()
e()
```

| 函数 | 签名 | 说明 |
|---|---|---|
| `sqrt(x)` | `(f64)->f64` | 平方根 |
| `pow(x,y)` | `(f64,f64)->f64` | 幂 |
| `floor(x)` | `(f64)->f64` | 向下取整（返回 f64） |
| `ceil(x)` | `(f64)->f64` | 向上取整 |
| `round(x)` | `(f64)->int` | 四舍五入为整数 |
| `sin/cos/tan/asin/acos/atan` | `(f64)->f64` | 三角函数 |
| `atan2(y,x)` | `(f64,f64)->f64` | 反正切 |
| `exp/log/log2/log10` | `(f64)->f64` | 指数/对数 |
| `fmod(x,y)` | `(f64,f64)->f64` | 浮点余数 |
| `hypot(x,y)` | `(f64,f64)->f64` | 斜边 |
| `cbrt(x)` | `(f64)->f64` | 立方根 |
| `fabs(x)` | `(f64)->f64` | 浮点绝对值 |
| `gcd(a,b)` | `(int,int)->int` | 最大公约数 |
| `lcm(a,b)` | `(int,int)->int` | 最小公倍数 |
| `ipow(b,e)` | `(int,int)->int` | 整数幂 |
| `isqrt(n)` | `(int)->int` | 整数平方根 |
| `powmod(b,e,m)` | `(int,int,int)->int` | 快速模幂 |
| `factorial(n)` | `(int)->int` | 阶乘 |
| `fib(n)` | `(int)->int` | 斐波那契 |
| `isprime(n)` | `(int)->bool` | 素数判断 |
| `comb(n,k)` | `(int,int)->int` | 组合数 |
| `pi()` | `()->f64` | 圆周率 |
| `e()` | `()->f64` | 自然常数 |

### 15.2 random

```gt
import random

seed(42)
random()            // [0.0, 1.0)
randint(1, 6)       // [1, 6]
randrange(0, 10)    // [0, 10)
uniform(0.0, 1.0)
choice("a\nb\nc")   // 从 \n 分隔的项中选一个
shuffle("a\nb\nc")  // 洗牌后返回 \n 分隔字符串
sample("a\nb\nc", 2)
gauss(0.0, 1.0)
```

- RNG 状态是**线程局部**的，初值用时间 + 地址扰动。
- `choice`/`shuffle`/`sample` 的输入是 `\n` 分隔字符串，返回也是字符串。
- `sys.random` 不用于密码学；安全随机用 `entropy`。

### 15.3 string

```gt
import string
```

| 函数 | 签名 | 说明 |
|---|---|---|
| `isnumeric(s)` / `isdigit(s)` | `(str)->bool` | 字符串能否解析为数字 |
| `capitalize(s)` | `(str)->str` | 首字符大写，其余小写 |
| `reverse(s)` | `(str)->str` | 反转字符 |
| `count(s, sub)` | `(str,str)->int` | 子串出现次数 |
| `startswith(s, p)` / `starts_with` | `(str,str)->bool` | 前缀 |
| `endswith(s, p)` / `ends_with` | `(str,str)->bool` | 后缀 |
| `center(s, w)` | `(str,int)->str` | 居中对齐 |
| `zfill(s, w)` | `(str,int)->str` | 左补 0 |
| `ljust(s, w)` / `rjust(s, w)` | `(str,int)->str` | 左/右对齐 |
| `title(s)` | `(str)->str` | 标题化 |
| `swapcase(s)` | `(str)->str` | 大小写互换 |
| `isalpha(s)` | `(str)->bool` | 全字母 |
| `isspace(s)` | `(str)->bool` | 全空白 |
| `strip(s[, chars])` | `(str[,str])->str` | 去两端空白/指定字符集 |
| `lstrip(s[, chars])` | `(str[,str])->str` | 去左端 |
| `rstrip(s[, chars])` | `(str[,str])->str` | 去右端 |
| `index(s, sub)` | `(str,str)->int` | 首次出现，找不到 -1 |
| `rindex(s, sub)` | `(str,str)->int` | 最后一次出现，找不到 -1 |
| `replace_all(s, from, to)` | `(str,str,str)->str` | 替换全部 |
| `join_list(sep, s)` | `(str,str)->str` | `s` 按 `\n` 拆分后用 `sep` 连接 |
| `split_str(s, sep)` | `(str,str)->str` | 按 `sep` 拆分后用 `\n` 连接 |
| `format(tmpl, args)` | `(str,str)->str` | `tmpl` 的 `{}` 用 `args`（`\n` 分隔）依次替换 |
| `isalnum(s)` | `(str)->bool` | 字母或数字 |
| `islower(s)` / `isupper(s)` | `(str)->bool` | 大小写判断 |
| `partition(s, sep)` | `(str,str)->str` | `before\nsep\nafter` |
| `rpartition(s, sep)` | `(str,str)->str` | 从右切分 |
| `contains(s, sub)` | `(str,str)->bool` | 是否包含子串 |
| `is_ascii(s)` | `(str)->bool` | 是否全 ASCII |
| `utf8_len(s)` | `(str)->int` | UTF-8 **字符数** |

### 15.4 file

```gt
import file
```

| 函数 | 签名 | 说明 |
|---|---|---|
| `path_exists(p)` | `(str)->bool` | 路径是否存在 |
| `file_exists(p)` | `(str)->bool` | 是否是文件 |
| `is_file(p)` / `is_dir(p)` | `(str)->bool` | 类型判断 |
| `getsize(p)` / `file_size(p)` | `(str)->int` | 字节数，失败 -1 |
| `listdir(p)` | `(str)->str` | 目录项，`\n` 分隔，排序 |
| `basename(p)` / `dirname(p)` | `(str)->str` | 文件名/父目录 |
| `path_join(a,b)` | `(str,str)->str` | 拼接路径 |
| `abspath(p)` | `(str)->str` | 绝对路径 |
| `mkdir(p)` / `rmdir(p)` | `(str)->bool` | 创建/递归删除目录 |
| `os_remove(p)` / `remove_file(p)` | `(str)->bool` | 删除文件 |
| `read_text(p)` | `(str)->str` | 读取全部文本，失败空串 |
| `write_text(p, s)` | `(str,str)->bool` | 覆盖写入 |
| `append_text(p, s)` | `(str,str)->bool` | 追加 |
| `read_lines(p)` | `(str)->str` | 按行读取，`\n` 分隔 |
| `write_lines(p, s)` | `(str,str)->bool` | 按 `\n` 分行写入 |
| `file_copy(src,dst)` | `(str,str)->bool` | 复制 |
| `file_rename(src,dst)` | `(str,str)->bool` | 重命名 |
| `touch(p)` | `(str)->bool` | 创建空文件 |

### 15.5 os

```gt
import os
```

| 函数 | 签名 | 说明 |
|---|---|---|
| `getcwd()` | `()->str` | 当前工作目录 |
| `getenv(name)` | `(str)->str` | 环境变量，不存在空串 |
| `setenv(k,v)` | `(str,str)->bool` | 设置环境变量 |
| `system(cmd)` | `(str)->int` | 执行命令，返回退出码 |
| `args()` | `()->str` | 命令行参数，`\n` 分隔 |
| `exit(code)` | `(int)->void` | 退出进程 |

### 15.6 json

```gt
import json
```

| 函数 | 签名 | 说明 |
|---|---|---|
| `json_dumps(s)` | `(str)->str` | 把字符串转义为带引号 JSON 字符串 |
| `json_loads(s)` | `(str)->str` | 反转义带引号 JSON 字符串 |
| `json_dump(s,path)` | `(str,str)->bool` | 写入文件 |
| `json_load(path)` | `(str)->str` | 读文件 |
| `json_pretty(s)` | `(str)->str` | 缩进美化 |
| `json_minify(s)` | `(str)->str` | 去空白 |
| `json_valid(s)` | `(str)->bool` | 粗略校验 |
| `json_escape(s)` | `(str)->str` | 转义 |
| `json_number(n)` | `(int)->str` | 整数转 JSON |
| `json_number_f(x)` | `(f64)->str` | 浮点转 JSON |
| `json_bool(b)` | `(int)->str` | 布尔转 JSON |
| `json_null()` | `()->str` | `null` |
| `json_array(items)` | `(str)->str` | `items` 按 `\n` 分隔，每个已是 JSON 元素 |
| `json_object(kv)` | `(str)->str` | `k=v;k=v`，值已是 JSON |
| `json_unquote(s)` | `(str)->str` | 去引号 + 反转义 |

> 该模块只做字符串级 JSON 处理，不做对象/数组到语言的自动映射。

### 15.7 toml

```gt
import toml
```

| 函数 | 签名 | 说明 |
|---|---|---|
| `toml_loads(text)` | `(str)->str` | 解析顶层 `key=value` 为 `k=v;k=v` |
| `toml_load(path)` | `(str)->str` | 读文件并解析 |
| `toml_dumps(s)` | `(str)->str` | `k=v;k=v` 转 TOML 文本 |

最小实现：跳过注释、空行、表头；只处理顶层键值。

### 15.8 net

```gt
import net

conn := tcp_connect("example.com", 80)
net_send(conn, "GET / HTTP/1.0\r\n\r\n")
data := recv_all(conn)
net_close(conn)
```

| 函数 | 签名 | 说明 |
|---|---|---|
| `tcp_connect(host,port)` | `(str,int)->int` | 连接句柄，失败 0 |
| `tcp_listen(port)` | `(int)->int` | 监听句柄 |
| `accept(l)` | `(int)->int` | 接受连接 |
| `net_send(conn,s)` | `(int,str)->int` | 发送，返回字节数 |
| `net_recv(conn,max)` | `(int,int)->str` | 接收最多 max 字节 |
| `recv_all(conn)` | `(int)->str` | 读到对端关闭 |
| `net_close(conn)` | `(int)->void` | 关闭连接 |
| `close_listener(l)` | `(int)->void` | 关闭监听 |
| `peer_addr(conn)` | `(int)->str` | 对端地址 |

### 15.9 http

```gt
import http

body := http_get("https://example.com")
http_post("https://api.example.com", "{\"k\":1}")
status := http_status(url)
```

| 函数 | 签名 | 说明 |
|---|---|---|
| `http_get(url)` | `(str)->str` | GET 响应体 |
| `http_post(url,body)` | `(str,str)->str` | POST |
| `http_put(url,body)` | `(str,str)->str` | PUT |
| `http_delete(url)` | `(str)->str` | DELETE |
| `http_request(method,url,body)` | `(str,str,str)->str` | 通用请求 |
| `http_download(url,path)` | `(str,str)->bool` | 下载到文件 |
| `http_status(url)` | `(str)->int` | 状态码 |

HTTP 使用 TCP；HTTPS 使用 Windows WinHTTP。

### 15.10 web

```gt
import web

routes := "GET / =" + web.html_page("首页", "<h1>你好</h1>") + "\n" +
          "GET /hello/:name =你好 {{param:name}}\n" +
          "GET /static/* =@dir:static\n" +
          "POST /echo =收到：{{body}}\n" +
          "ANY / =未找到"

web.serve(8080, routes)
```

路由行格式：

```text
METHOD /path = 响应
```

- 方法：`GET`、`POST`、`PUT`、`DELETE`、`PATCH`、`HEAD`、`OPTIONS`、`ANY`。
- 响应可以是多行文本；下一条 `METHOD /path =` 开始新路由。
- 以 `#` 开头的行是注释。

路径匹配：

| 写法 | 含义 |
|---|---|
| `/hello/:name` | 匹配单段，注入参数 `name` |
| `/static/*` | 贪婪匹配剩余路径，作为静态目录相对路径 |
| `/files/*path` | 贪婪匹配剩余路径，并注入参数 `path` |

响应前缀：

| 前缀 | 含义 |
|---|---|
| `{404}` | 状态码 |
| `{Content-Type: application/json}` | 响应头 |
| `{Set-Cookie: a=1}` | 自定义响应头 |
| `@file:路径` | 返回文件内容，按扩展名猜 MIME |
| `@dir:目录` | 按 URL 路径返回目录下文件 |

占位符：

| 占位符 | 含义 |
|---|---|
| `{{body}}` | 请求体 |
| `{{param:name}}` | 路由参数 |
| `{{query:name}}` | 查询参数 |
| `{{header:Name}}` | 请求头 |
| `{{cookie:Name}}` | Cookie 值 |
| `{{form:Name}}` | 表单字段（`application/x-www-form-urlencoded`） |

辅助函数：

| 函数 | 签名 | 说明 |
|---|---|---|
| `html_escape(s)` | `(str)->str` | HTML 转义 |
| `url_encode(s)` / `url_decode(s)` | `(str)->str` | URL 编解码 |
| `parse_query(q)` | `(str)->str` | `a=1&b=2` → `a=1;b=2` |
| `build_query(qs)` | `(str)->str` | `a=1;b=2` → `a=1&b=2` |
| `html_page(title,body)` | `(str,str)->str` | 生成完整 HTML 页面 |
| `route_match(pat,path)` | `(str,str)->str` | 路由匹配，返回 `k=v;k=v` |
| `query_get(qs,key)` | `(str,str)->str` | 取查询参数 |
| `serve(port,routes)` | `(int,str)->int` | 阻塞式 HTTP 服务 |
| `match_route(routes,method,path)` | `(str,str,str)->str` | 纯函数式路由匹配 |
| `serve_fn(port,handler)` | `(int,int)->int` | 处理函数回调；AOT 下不推荐，使用 `serve` |

MIME 猜测：`html/htm`、`css`、`js`、`json`、`png`、`jpg/jpeg`、`gif`、`svg`、`txt/md`，其它为 `application/octet-stream`。

### 15.11 sql

```gt
import sql

db := sql_open("app.db")
sql_exec(db, "CREATE TABLE t (id INTEGER, name TEXT)")
sql_exec(db, "INSERT INTO t VALUES (1, 'a')")
rows := sql_query(db, "SELECT id, name FROM t")
put(rows)
sql_close(db)
```

| 函数 | 签名 | 说明 |
|---|---|---|
| `sql_open(path)` | `(str)->int` | 打开/创建数据库，`:memory:` 内存库，失败 0 |
| `sql_close(db)` | `(int)->void` | 关闭 |
| `sql_exec(db,sql)` | `(int,str)->int` | 执行一条，返回 0 成功 |
| `sql_exec_many(db,text)` | `(int,str)->int` | 单事务执行多行（`\n` 分隔），返回出错行号或 0 |
| `sql_query(db,sql)` | `(int,str)->str` | 查询，返回 `列1\t列2\n行...` |
| `sql_run(db,sql)` | `(int,str)->int` | 执行，成功 1 |
| `sql_error(db)` | `(int)->str` | 最近错误 |
| `sql_begin/commit/rollback(db)` | `(int)->int` | 事务控制 |

底层使用 Windows 自带 `winsqlite3.dll`。

### 15.12 crypto

```gt
import crypto

sha256("abc")
hmac_sha256("key", "msg")
hex_encode("AB")
```

| 函数 | 签名 | 说明 |
|---|---|---|
| `sha256/ sha512 / sha1 / md5` | `(str)->str` | 十六进制摘要 |
| `hmac_sha256(key,msg)` | `(str,str)->str` | HMAC-SHA256 |
| `sha256_hexlen()` / `sha512_hexlen()` | `()->int` | 摘要十六进制长度 |
| `hex_encode(s)` / `hex_decode(s)` | `(str)->str` | 十六进制编解码 |
| `password_hash(pwd,salt)` | `(str,str)->str` | 迭代 SHA-256（20000 轮），格式 `v2$rounds$salt$hash` |
| `password_verify(pwd,stored)` | `(str,str)->bool` | 恒定时间校验，兼容旧格式 |

### 15.13 entropy

```gt
import entropy

entropy_random_hex(16)
entropy_uuid()
entropy_random_int(100)
entropy_random_bytes(8)
```

- 基于 Windows `BCryptGenRandom`（系统 CSPRNG）。
- `random_hex(n)` 返回 2n 个十六进制字符。
- `random_int(max)` 返回 `[0, max)`，max <= 0 返回 0。
- `random_bytes(n)` 把原始字节装入字符串返回。
- `uuid()` 返回 RFC 4122 v4 UUID。

### 15.14 session

```gt
import sql
import session

db := sql_open("app.db")
sid := session_create(db, "alice", 3600)
user := session_get(db, sid)
session_destroy(db, sid)
session_gc(db)
session_count(db)
```

| 函数 | 签名 | 说明 |
|---|---|---|
| `session_create(db,user,ttl)` | `(int,str,int)->str` | 生成会话 id（48 字符） |
| `session_get(db,sid)` | `(int,str)->str` | 取用户名，过期/不存在空串 |
| `session_destroy(db,sid)` | `(int,str)->void` | 删除 |
| `session_gc(db)` | `(int)->void` | 清理过期 |
| `session_count(db)` | `(int)->int` | 有效会话数 |

会话存 SQLite 的 `sessions` 表，id 由 entropy 生成。

### 15.15 core

| 函数 | 签名 | 说明 |
|---|---|---|
| `core_free(p)` | `(str)->void` | 释放标准库分配的字符串 |
| `core_version()` | `()->str` | 版本字符串 |
| `core_echo(s)` | `(str)->str` | 原样返回 |

### 15.16 ast

`ast` 模块提供纯 C 的 AST 构造/遍历 API，符号前缀 `gto_ast_`。主要用于在 GTLang 中生成 AST 或做元编程实验。

分组：

| 类别 | 函数 |
|---|---|
| 字面量 | `ast_lit_int/float/str/char/bool` |
| 标识符/名字 | `ast_id`、`ast_name`、`ast_type_name` |
| 表达式 | `ast_binary`、`ast_unary`、`ast_call`、`ast_add_arg`、`ast_member`、`ast_index`、`ast_slice`、`ast_tuple`、`ast_add_elem`、`ast_cast` |
| 控制流 | `ast_if`、`ast_while`、`ast_for`、`ast_loop`、`ast_loopn`、`ast_break`、`ast_continue`、`ast_match`、`ast_add_arm`、`ast_arm` |
| 函数/块 | `ast_fn`、`ast_add_param`、`ast_ret`、`ast_block`、`ast_add_stmt` |
| 变量/赋值 | `ast_let`、`ast_assign`、`ast_assign_expr` |
| 其它语句 | `ast_import`、`ast_enum_val`、`ast_defer`、`ast_asm`、`ast_none`、`ast_some` |
| 位置/访问 | `ast_set_line`、`ast_line`、`ast_type`、`ast_tag`、`ast_ival`、`ast_fval`、`ast_sval`、`ast_a/b/c/d`、`ast_nkids`、`ast_kid` |
| 生命周期 | `ast_free`、`ast_str_free`、`ast_walk`、`ast_walk_next`、`ast_walk_free` |
| 输出 | `ast_dump` |

> 该模块与宿主 C 运行时/动态库绑定较紧，使用前请确认 `res/lib` 中存在对应的 `ast.dll`。

---

## 16. 内存模型与 GC

### 16.1 表示

| 对象 | 表示 |
|---|---|
| `int` / `bool` | 原生 64 位 / 1 位值 |
| `f64` | 原生 double |
| `str` | NUL 结尾 UTF-8 字节串，堆分配 |
| `list` / `set` / `map` | 堆结构体 + 数据数组/哈希表，引用语义 |
| `struct` | 堆块，字段各 8 字节 |
| `tuple` | 堆块，元素各 8 字节 |
| `enum` / `Option` / `Result` | 堆块 `[tag, payload...]` |
| 闭包 | 堆块 `[fn_ptr, captures...]` |
| `dyn Trait` | 堆块 `[data, vtable_entries...]` |
| `decimal` | 堆结构体 + 十进制数字数组 |

### 16.2 分配与回收

- 运行时使用统一分配器；容器元素在 `elem_ptr` 标记为真时做引用计数 `gc_inc`/`gc_dec`。
- 容器本身在引用计数归零时释放内部缓冲。
- `gc.c` 包含 Bacon-Rajan 风格的环回收实现，但 `GC_COLLECT_ON` 默认为 0：环回收默认**不执行**，避免把未插桩的外部引用误判为垃圾。
- 因此容器/字符串等堆对象通常存活到进程退出；不要依赖自动回收来释放大对象。
- `--no-gc` / `-fno-gc`：在生成的 `main` 入口调用 `gt_rt_set_gc(0)`，后续分配不再纳入 GC 管理，靠进程结束回收。

### 16.3 运行时检查

- 数组/list/str 下标：越界调用 `gt_bounds`，打印行号并 `exit(1)`。
- 整数除零：`gt_div_zero`，打印行号并 `exit(1)`。
- `assert`：`gt_assert`，打印行号/消息并 `exit(1)`。
- 整数溢出：当前 `int` 加/减/乘直接使用 LLVM `add/sub/mul`，**溢出回绕**；`gt_overflow` 存在但默认路径不调用。

---

## 17. 诊断与静态检查

### 17.1 诊断形式

- 使用 ariadne 渲染源码片段、精确列、颜色。
- 默认英文；命令行末尾加 `zh` 切换中文（编译时也会让运行时诊断使用中文）。
- `--no-color` 关闭颜色。
- 语法阶段支持 panic-mode 恢复，一次报告多个顶层错误。
- 类型/所有权阶段可一次返回多个错误。
- 未定义变量/函数/类型时，按 Levenshtein 距离 ≤ 2 给出“是否想用 X？”建议（中英双语）。
- 常见类型错误会附加 `Help` 修复建议（如 `str(x)`、`int(x)`）。
- `gtc --explain EXXX` 查询错误码含义。

### 17.2 稳定错误码

| 错误码 | 类别 | 含义 |
|---|---|---|
| `E001` | 词法/语法 | 词法错误（非法字面量、未闭合字符串等） |
| `E002` | 词法/语法 | 语法错误（期望符号/表达式） |
| `E101` | 名字解析 | 未定义变量 |
| `E102` | 名字解析 | 未定义函数 |
| `E103` | 名字解析 | 未定义类型/结构体 |
| `E201` | 类型 | 类型不匹配 |
| `E202` | 类型 | 赋值类型不兼容 |
| `E203` | 类型 | 运算符不支持该类型 |
| `E204` | 类型 | 不可变变量/常量赋值 |
| `E205` | 类型 | 条件不是 bool |
| `E206` | 类型 | 无法推断类型 |
| `E301` | 控制流 | 函数缺少返回值 |
| `E302` | 控制流 | `return` 出现在函数外 |
| `E303` | 控制流 | `break`/`continue` 出现在循环外 |
| `E304` | 控制流 | 不可达代码 |
| `E401` | 容器 | 下标不是整数 |
| `E402` | 容器 | 类型不支持下标 |
| `E403` | 容器 | 不可变容器元素赋值 |
| `E404` | 容器 | 不可遍历 |
| `E405` | 容器 | 内置函数参数错误 |
| `E501` | 结构体 | 不是结构体 |
| `E502` | 结构体 | 没有该字段 |
| `E503` | 结构体 | 结构体字面量缺字段/未知字段 |
| `E504` | 结构体 | match 不穷尽 |
| `E601` | 调用 | 参数个数不符 |
| `E602` | 调用 | 实参类型不符 |
| `E603` | 调用 | 调用不可调用对象 |
| `E701` | 模块 | 找不到模块 |
| `E702` | 模块 | 模块循环依赖 |
| `E703` | 模块 | 访问未导出符号 |
| `E801` | 所有权 | 使用已移动的值 |
| `E802` | 所有权 | 借用冲突 |
| `E000` | 其它 | 未归类 |

### 17.3 gtc --lint

检查项：

- 从未被调用的顶层函数（`main`、含 `__` 的内部名字除外）；
- 不可达代码（`return`/`break`/`continue`/`throw` 之后）；
- 空 `if` 两个分支都为空；
- 常量条件：`if true/false`、`while false`；
- 自比较：`x == x` / `x != x`；
- 未使用参数；
- 未使用局部变量；
- 循环内字符串自追加：`s = s + x` / `s += x`（O(n²) 复制），建议 `sb_new`/`sb_push_str`/`sb_finish`。

参数：

```bat
gtc --lint file.gt                  :: 普通输出
gtc --lint --strict file.gt         :: 有提示即退出码 1
gtc --lint --json file.gt           :: JSON 数组，便于 CI
```

JSON 形状：

```json
[{"file":"t.gt","line":3,"message":"函数 'foo' 从未被调用"}]
```

---

## 18. 优化、CLI 与构建

### 18.1 优化等级

`-O0..-O4` 同时驱动 GTLang AST 优化器和 clang 后端。

| 等级 | AST 优化 | clang |
|---|---|---|
| `-O0` | 不做 AST 优化 | `-O0` |
| `-O1` | 常量折叠 + 常量传播 + 死代码消除 | `-O1` |
| `-O2`（默认） | O1 + if 常量剪枝 + 无用变量删除 + CSE | `-O2` |
| `-O3` | O2 + 函数内联 + 多轮折叠 + LICM | `-O3` |
| `-O4` | O3 + 更激进的多次内联/折叠 | `-O3` + `-march=native` |

说明：

- AST 优化分两段：类型检查前做折叠/传播/内联，类型检查后做 if 剪枝、无用变量、CSE、LICM、死代码消除。
- 内联候选：非泛型、非 `pub`、无属性、函数体不超过 6 条语句、最后一条是表达式。
- `--native`：任意 `-O` 等级都追加 `-march=native`，并关闭栈保护/异步 unwind 表。
- `--emit-optimized-gt[=DIR]`：把优化后的扁平 `.gt` 源码写回，可再次编译。
- 优化器承诺不改变语义；已有 `opt_equivalence` 测试覆盖。

### 18.2 CLI 完整参数

| 参数 | 说明 |
|---|---|
| `--c` / `--compile` | 编译为可执行文件（默认） |
| `--check` | 只做检查，不产出 |
| `--lint` | 静态检查 |
| `--strict` | lint 警告视为错误 |
| `--json` | lint JSON 输出 |
| `--emit-llvm` | 只生成 `.ll` |
| `--emit-llvm-opt` / `--ir-ugly` | 生成优化后的 LLVM IR |
| `-o <path>` | 输出路径 |
| `-O <0..4>` | 优化等级，默认 2 |
| `--emit-optimized-gt[=DIR]` | 输出优化后的 `.gt` |
| `--watch` / `-w` | 监控源文件及同目录 `.gt` 变更 |
| `--keep-tmp` | 保留临时目录 |
| `--native` | `-march=native` |
| `--no-color` | 关闭诊断颜色 |
| `--no-overflow-check` / `-fno-overflow` | 关闭整数溢出检查（当前算术已回绕，见 19 节） |
| `--no-gc` / `-fno-gc` | 关闭 GC 管理 |
| `--verbose` | 详细日志 |
| `--explain EXXX` / `-e` | 查询错误码 |
| `-h` / `--help` | 帮助 |
| `-v` / `-V` / `--version` | 版本 |
| `zh` | 作为最后参数切换中文 |

### 18.3 构建与运行环境

构建：

```bat
build.bat
```

产物：

```text
target\release\gtc.exe     编译器
res\lib\*.dll              标准库 + gto.dll
res\runtime\*              运行时源码/对象
```

运行时查找：

- clang：`GTC_CLANG` → `res/llvm/bin/clang.exe` → `toolchain/llvm/bin/clang.exe` → 常见 LLVM 安装目录 → PATH。
- 标准库 DLL：`GTC_STDLIB_DIR` → exe 同目录 → `res/lib` → 逐级向上 8 层。
- `GTO`/`gto.dll`：同上策略。
- `GT_PATH`：用户模块搜索路径（`;` 分隔）。
- `GTC_NO_LTO`：设置后禁用含 C 块时的 `-flto`。
- `GT_ENTRY_DIR`：入口文件目录，供 `web` 的 `@file:` / `@dir:` 相对路径回退。

产物只依赖系统 DLL（`kernel32`、`ws2_32`、`ntdll`、`userenv`、`advapi32`、`bcrypt`、`synchronization` 等），不链接标准库 `.lib`。

---

## 19. 已知限制与未实现项

### 19.1 语言/语法

| 限制 | 说明 |
|---|---|
| `mod` 保留字 | 没有顶层模块声明语法，使用 `import` |
| 没有类型别名声明 | 只有 trait/impl 内的关联类型 `type Item` |
| 没有结构体/元组解构模式 | `match` 不支持；`let (a,b) = t` 是语句级解构 |
| 没有 `n @ pattern` | 用守卫或嵌套 match 替代 |
| `match` 分支必须是块 | `1 => 2` 不合法，必须 `1 => { 2 }` |
| 没有 `or` 默认值运算符 | 用 `??` 代替 |
| 没有 Python 真值判断 | 条件必须是 `bool` |
| `while` 没有 `else` | 只有 `for ... else` |
| 裸 `{}` 块不引入作用域 | 依赖此实现元组解构 |
| 泛型结构体字面量不写 `[T]` | 用字段值推断 |
| 泛型枚举 | 语法可解析，单态化覆盖有限 |
| `impl[T]`/blanket/关联类型 | 已接入但建议小例子验证 |
| `impl` 不能扩展内置类型 | `impl int { ... }` 的方法无法按 `x.m()` 调用 |
| 方法调用不支持命名参数重排 | 用位置参数 |
| 默认参数应放末尾 | 避免中间缺省与命名参数混用 |

### 19.2 表达式/求值

| 限制 | 说明 |
|---|---|
| 整数溢出回绕 | `int` 是裸 i64，`+/-/*` 溢出回绕；`--no-overflow-check` 当前不改变生成代码 |
| 带参容器构造 | `list(x)` / `set(x)` / `map(k,v)` 可通过类型检查，但运行时不会填充元素；请用 `push`/`insert` |
| `int` 的 `//` 等同 `/` | 向零截断，不是数学 floor |
| `decimal` 的 `%`/`//` | 代码生成落到除法；不建议使用 |
| `decimal` 一元负号 | 代码生成按整数路径处理，不建议使用；用 `0d - x` 规避 |
| 字符串索引/切片按字节 | `len` 也是字节数；字符数用 `utf8_len` |
| `upper`/`lower` 仅 ASCII | Unicode 大小写请用 string 模块的 `capitalize/title/swapcase` |
| 容器插值 | 没有通用 `to_str`，建议 `put()` 或手动拼接 |
| 结构体插值 | 需要 `to_str`（`@derive(Debug)` / `Display`） |
| `min`/`max` | 实际需要 2 个参数 |
| 枚举 `==` | 只比较 tag，不比较载荷 |
| map 键 | 建议 int/str；其它类型按槽值/句柄 |
| `serve_fn` | AOT 下不推荐，使用 `serve` |

### 19.3 并发

| 限制 | 说明 |
|---|---|
| `go` 只接受函数名 | 不能 `go \|x\| ...` 或 `go 表达式` |
| `go` 最多 4 个参数 | 线程入口固定 4 个 i64 |
| 没有 `chan_close`/`select` | 语言内建不提供；GTO C API 有 |
| 通道值按 i64 槽 | 建议只传整数 |
| 无线程 join | fire-and-forget |

### 19.4 内存/运行时

| 限制 | 说明 |
|---|---|
| 环回收默认关闭 | `GC_COLLECT_ON = 0`，堆对象通常存活到进程退出 |
| `--no-gc` | 进一步关闭 GC 管理，分配不回收 |
| 无跨平台 | 当前 Windows x64；运行时大量使用 Win32 API |
| 无完整 GC 插桩 | 引用计数只覆盖容器元素 |
| 运行时错误直接退出 | 除零/越界/断言失败不可恢复 |

### 19.5 模块/C 互操作

| 限制 | 说明 |
|---|---|
| 跨模块导出 | 当前覆盖 `pub fn`/`pub const`/`pub struct`；`pub enum`/`pub trait` 未纳入导出表 |
| C 块位置 | 必须行首 `C {` |
| C 块跨单元 | 默认不内联；有 C 块时才尝试 LTO |
| `import c` | 适合项目内简单头；系统头请用 C 块包装 |
| C 回调 | 依赖 `main` 入口填桥接槽，不能用于全局构造阶段 |

### 19.6 未实现/Not Planned

- `async` / `await`（与 `go` 定位重复）。
- 过程宏（当前只有声明式 `macro` + `@derive`）。
- 完整 Hindley-Milner 全程序推断（当前是局部推断 + 单态化）。
- 交叉编译 / Linux / macOS 运行。
- 完整 GC 并发写屏障与自动环回收。
- 运算符重载中的下标/调用/逻辑运算。
- trait 向下转型。
- 内联汇编的可移植封装（`asm` 原样交给 LLVM）。

---

## 20. 附录 A：文法摘要（EBNF 风格）

> 这是根据当前递归下降解析器整理的**近似文法**，用于快速查阅；细节以第 2–9 节为准。

```ebnf
program      := item* EOF ;

item         := [ "pub" ] attr* ( fn | struct | enum | trait | impl | macro | const | extern | import ) ;

attr         := "@" ident [ "(" attr_args ")" ] ;

import       := "import" ( "c" string [ "as" ident ]
                        | string [ "as" ident ]
                        | ident ( ("." | "::") ident )* [ "as" ident ] ) ;

fn           := "fn" ident [ "[" tparams "]" ] "(" [ params ] ")"
                [ "->" [ "!" ] type ] [ "where" bounds ] block ;

params       := param ( "," param )* [ "," ] ;
param        := [ "&" [ "mut" ] ] ident [ ":" type ] [ "=" expr ] ;

tparams      := tparam ( "," tparam )* ;
tparam       := ident [ ":" ident ( "+" ident )* ] ;

bounds       := bound ( "," bound )* ;
bound        := ident ":" ident ;

struct       := "struct" ident [ "[" idents "]" ] "{" field* "}" ;
field        := ident [ ":" type ] [ "," ] ;

enum         := "enum" ident [ "[" idents "]" ] "{" variant* "}" ;
variant      := ident [ "(" type ( "," type )* ")" ] [ "," ] ;

trait        := "trait" ident [ ":" ident ( "," ident )* ] "{" trait_member* "}" ;
trait_member := [ "pub" ] ( "fn" ident "(" trait_params ")" [ "->" type ] ( block | [ ";" | "," ] )
                          | "type" ident [ ";" | "," ] ) ;

impl         := "impl" [ "[" idents "]" ] ident [ "[" types "]" ] [ "for" ident [ "[" types "]" ] ]
                "{" impl_member* "}" ;
impl_member  := [ "pub" ] ( fn | "type" ident "=" type [ ";" | "," ] ) ;

macro        := "macro" ident "(" [ idents ] ")" "{" expr "}" ;

const        := "const" ident [ ":" type ] "=" expr ;

extern       := "extern" [ string ] "{" extern_fn* "}" ;
extern_fn    := "fn" ident "(" [ extern_params ] ")" [ "->" [ "!" ] type ] ;
extern_params:= ident [ ":" type ] ( "," ident [ ":" type ] )* ;

block        := "{" stmt* "}" ;

stmt         := let
              | "const" ident [ ":" type ] "=" expr
              | "go" ident "(" [ exprs ] ")"
              | if_stmt
              | while_stmt
              | do_while
              | for_stmt
              | loop_stmt
              | label_stmt
              | "return" [ expr ]
              | "break" [ ident ]
              | "continue" [ ident ]
              | "throw" expr
              | "raise" expr
              | try_stmt
              | "with" expr [ "as" ident ] block
              | "defer" expr
              | "asm" "{" ... "}"
              | "fn" ident ... block
              | block
              | assign
              | expr ;

let          := "let" [ "mut" ] ( "(" ident ( "," ident )* ")" | ident [ ":" type ] ) "=" expr ;

assign       := ident ( "[" expr "]" | "." ident )? assign_op expr
              | ident ( "++" | "--" )
              | ident ( "," ident )+ "=" expr ( "," expr )* ;

assign_op    := "=" | "+=" | "-=" | "*=" | "/=" | "%="
              | "&=" | "|=" | "^=" | "<<=" | ">>=" ;

if_stmt      := "if" [ "let" pattern "=" ] expr block
                ( "elif" expr block )*
                [ "else" ( block | if_stmt ) ] ;

while_stmt   := "while" [ "let" pattern "=" ] expr block ;

do_while     := "do" block "while" expr ;

for_stmt     := "for" ident "in" expr [ ".." expr ] block [ "else" block ] ;

loop_stmt    := "loop" [ expr ] block ;

label_stmt   := ident ":" ( for_stmt | while_stmt ) ;

try_stmt     := "try" block
                ( ( "expt" | "except" ) [ ident ] [ "if" expr ] block )*
                [ ( "fily" | "finally" ) block ] ;

expr         := ternary | logic_or ;

ternary      := expr "if" expr "else" expr ;

logic_or     := logic_and ( "||" logic_and )* ;
logic_and    := bit_or ( "&&" bit_or )* ;
bit_or       := bit_xor ( "|" bit_xor )* ;
bit_xor      := bit_and ( "^" bit_and )* ;
bit_and      := equality ( "&" equality )* ;
equality     := compare ( ("==" | "!=") compare )* ;
compare      := shift ( ("<" | "<=" | ">" | ">=") shift )* ;
shift        := additive ( ("<<" | ">>") additive )* ;
additive     := multiplicative ( ("+" | "-") multiplicative )* ;
multiplicative := unary ( ("*" | "/" | "//" | "%") unary )* ;

unary        := ( "-" | "!" | "~" | "&" [ "mut" ] ) unary | postfix ;

postfix      := primary ( "?" | "?." ident | "." ( ident | int )
                        | "[" expr [ ".." expr ] "]" | "(" [ args ] ")" )* ;

primary      := literal
              | ident
              | "dyn" ident "(" expr ")"
              | "if" ... | "match" ... | "try" ...
              | "comptime" block
              | "do" block
              | closure
              | "(" expr [ "," exprs ] ")"
              | "[" expr "for" ident "in" expr [ "if" expr ] "]"
              | "[" [ exprs ] "]"
              | ident "{" fields "}"
              | ident "::" ident [ "(" [ exprs ] ")" ] ;

closure      := "|" [ closure_params ] "|" [ "->" type ] ( block | expr )
              | ident "=>" expr ;

match        := "match" expr "{" arm* "}" ;
arm          := ( "_" | expr [ ".." expr ] ) [ "if" expr ] "=>" block [ "," ] ;

type         := "|" types "|" [ "->" type ]
              | "?" type
              | "&" [ "mut" ] type
              | "dyn" ident
              | "impl" ident
              | "(" types ")"
              | "[" type ";" int "]"
              | ident [ "[" types "]" ] ;
```

---

## 21. 附录 B：完整示例

### 21.1 语言特性综合

```gt
@derive(Debug, Clone, Eq)
struct 点 { x: int, y: int }

enum 形状 {
    Circle(f64)
    Rect(f64, f64)
    Unit
}

trait 面积 {
    fn area(self) -> f64
}

impl 面积 for 形状 {
    fn area(self) -> f64 {
        match self {
            形状::Circle(r) => { return 3.14159 * r * r }
            形状::Rect(w, h) => { return w * h }
            形状::Unit => { return 0.0 }
        }
    }
}

fn 映射[T](xs: list, f) -> list {
    r := list()
    for x in xs {
        push(r, f(x))
    }
    return r
}

fn 造乘(n: int) {
    return |x: int| x * n
}

fn main() {
    p := 点 { x: 3, y: 4 }
    put(p)                         // 点 { x: 3, y: 4 }
    put(p == 点 { x: 3, y: 4 })    // true

    平方 := [x * x for x in 0..6]
    put(平方)                       // [0, 1, 4, 9, 16, 25]

    s := 形状::Circle(2.0)
    d := dyn 面积(s)               // 枚举 receiver 需装箱为 dyn Trait 后调用
    put(d.area())                  // 12.5664（put 的 f64 用 %g 格式）

    m3 := 造乘(3)
    put(m3(10))                    // 30

    ch := chan()
    go 生产者(ch)
    put(chan_recv(ch))             // 42
}

fn 生产者(ch) {
    chan_send(ch, 42)
}
```

### 21.2 HTTP 服务

```gt
import web

fn main() {
    routes := "GET / =" + web.html_page("首页", "<h1>你好</h1>") + "\n" +
              "GET /hello/:name =你好，{{param:name}}\n" +
              "GET /static/* =@dir:static\n" +
              "POST /echo =收到：{{body}}\n" +
              "ANY / =未找到"

    web.serve(8080, routes)
}
```

### 21.3 SQLite + 会话

```gt
import sql
import session
import crypto

fn main() {
    db := sql_open("app.db")
    sql_exec(db, "CREATE TABLE IF NOT EXISTS users (name TEXT, hash TEXT)")

    h := password_hash("pw", "salt")
    sql_exec(db, "INSERT INTO users VALUES ('alice', '" + h + "')")

    sid := session_create(db, "alice", 3600)
    put(session_get(db, sid))     // alice
    put(session_count(db))

    sql_close(db)
}
```

---

## 22. 附录 C：实现对照

本文主要依据以下源码整理：

| 主题 | 源码 |
|---|---|
| 词法 | `src/lexer.rs` |
| 语法 | `src/parser.rs`、`parser_expr.rs`、`parser_stmt.rs`、`parser_item.rs`、`parser_type.rs`、`parser_util.rs` |
| AST | `src/ast.rs` |
| 类型 | `src/type/mod.rs`、`src/type/type_gtlib.rs` |
| 语义/推断 | `src/sema/sema_infer.rs`、`sema_stmt.rs`、`sema_match.rs`、`sema_const.rs` |
| 所有权 | `src/own/mod.rs` |
| 宏/派生/常量降级 | `src/opt/mod.rs`、`src/opt_lower.rs`、`src/frontend.rs` |
| 单态化 | `src/mono.rs` |
| 代码生成 | `src/codegen/*.rs` |
| 运行时 | `src/runtime/gt_rt.c`、`gc.c` |
| 标准库 | `src/gtlib/*.rs` |
| C 互操作 | `src/cblock.rs`、`src/stdlib_shim.rs` |
| 模块 | `src/module.rs` |
| 诊断 | `src/error.rs`、`src/diag.rs`、`src/main.rs` |
| 静态检查 | `src/lint.rs` |
| CLI/驱动 | `src/main.rs`、`src/driver.rs`、`src/unit.rs` |
| 并发 | `src/GTO/gto.c` |

---

**文档结束。**
