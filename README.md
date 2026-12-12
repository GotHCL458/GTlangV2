# GTLang V2

**GTLang V2 is a statically-typed, compiled, expression-oriented programming language with native Chinese identifiers.**
The compiler is self-contained (C99): the frontend lowers to LIR, a **pure C backend** emits portable
C, and four embedded TinyCC builds (PE32+/PE32/ELF64/ELF32) compile it to objects that the self-made
PE/ELF linkers turn into executables — no LLVM, no system `ld`, no libc. An **embedded NASM
distribution** (Windows/Linux hosts, 32/64-bit output) assembles inline `asm {}` blocks,
`gtc asm`, and the runtime stubs.

> 🚧 **Work in progress.** The pure C backend (four targets, PE/ELF on both hosts) and a GTLang
> syntax subset frontend are in place.

[中文](README.zh.md) | English

---

## Status

| Item | State |
| --- | --- |
| Backend (pure C → embedded TCC → self-made linkers) | ✅ x86_64-win64 / x86_64-linux / i686-win32 / i686-linux |
| Assembly (embedded NASM + inline `asm {}`) | ✅ Windows/Linux hosts × 32/64-bit targets |
| Frontend (lexer/parser/types/LIR) | 🚧 syntax subset (below); unsupported constructs report E00x |
| Viewer & multi-object linking | ✅ `gtc inspect` / `gtc link` |
| Embedded TinyCC | ✅ `gtc cc` (Windows/Linux) |
| Unit tests & dual-platform CI | ✅ `tools/run_tests.sh`, GitHub Actions |
| License | ✅ MIT |

## Commands

```text
gtc build <src.gt> -o <out> [--target=<id>]   compile+link to PE32+/PE32 or static ELF64/ELF32
                                              bare metal: --target=i686-none / x86_64-none
gtc check <src.gt>                            lexer/parser/type/LIR checks only
gtc inspect <obj|exe>                         sections/symbols/relocs/imports/phdrs
gtc link <a.o> ... -o <out> [--entry=<sym>]   link multiple object files
gtc asm <file.asm> -o <out.bin> [--bits=32|64]  assemble flat machine code via embedded NASM
gtc cc [-c] <file.c> [-o <out>]               compile C via embedded TCC
gtc targets | doctor | help | --version       environment and target info
```

## Bare metal (OS development)

`--target=i686-none` / `--target=x86_64-none` emit static ELF images based at `0x100000`:

- **32-bit**: carries a Multiboot v1 header at file offset 4 KB (magic `0x1BADB002`), bootable by GRUB or
  `qemu-system-i386 -kernel`; `_start` sets a 16 KB stack, calls `main`, then `cli; hlt` on return.
- **64-bit**: plain ELF64 for a loader that already switched to long mode before jumping to `_start`.
- **No OS, no libc, no syscalls**: `put`/`print` write straight to COM1 (115200 8N1) for debugging.
- **Bare-metal builtins**: `outb(port, v)`, `inb(port)`, `cli()`, `sti()`, `hlt()` (only on `*-none`).
- Memory: 16 KB stack plus a 1 MB static arena (`gt_alloc`), so lists/strings still work.

```gt
fn main() -> i64 {
    put("hello, bare metal")
    outb(0x80, 0x41)          // POST port, no side effects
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

CI installs QEMU on the Linux runner, boots the 32-bit image and asserts the serial output;
the Windows runner verifies both images build and have the expected shape.

## Current syntax subset

- Items: `fn`, `const`, `struct`, `enum`, `import` (parsed, not loaded yet); `pub` accepted.
- Types: `i64`/`int` (integer aliases), `f64`/`float`/`double`, `f32`, `bool`, `str`/`string`,
  `void` (`-> !` is void), named structs and enums; default return type is `i64`.
  Numeric promotion follows the docs (int/bool → f64/f32, f32 → f64); `int()/i64()`, `f64()/float()`,
  `f32()`, `bool()` conversions are built in. Floats work on all four targets through the C backend.
- Variables: `x := v`, `let [mut] x [: T] = v`, `const K = v`, bare assignment auto-declares,
  compound assignment and `++/--`.
- Control flow: `if/elif/else`, `while`, `do { } while cond`, `loop [N]`, `for i in a..b` with
  `else` (runs only on normal completion), labeled `for`/`while` with `break/continue label`,
  `break`, `continue`, `return`.
- Expressions: integer literals (dec/hex/bin/oct, `_` separators), float literals (`3.14`, `1.5e-3`),
  string literals (UTF-8 with escapes), char literals, `true/false`, calls, parentheses, unary `- ! ~`,
  arithmetic `+ - * / // %` (float `//` is floor division), comparisons, short-circuit `&& ||`,
  bitwise/shifts, ternary `a if cond else b`, and `if` expressions. Function bodies return their last
  expression implicitly.
- Structs: `struct Name { f: T, ... }` (fields `i64`/`bool`/`str`; type defaults to `i64`),
  literal `Name { f: v, ... }` with zero/empty defaults, field read/write (`p.x`, `p.x = v`),
  value-copy assignment and whole-struct output.
- Enums: `enum Name { V, V(T, ...) }`, `Name::Variant(args)`, `put` prints `Name::Variant(...)`,
  `==`/`!=` compare tags; `match` (literal/range/`|`/wildcard/binding/variant patterns + guards,
  exhaustiveness check E208) and `if let` / `while let` with the same patterns.
  Enum payloads currently accept `i64`/`bool`/`str`.
- Strings: escapes, raw strings `r"..."`, interpolation `$name` / `${expr}`, concat `+`, `==` / `!=`,
  `len(s)`, byte indexing `s[i]` (negative allowed), byte slicing `s[a..b]` / `s[a..]`, and
  `str()/int()/f64()/bool()` conversions (parse numeric prefix / non-empty truth).
- Output: `put(x)` prints with newline, `print(x)` without; supports `int`/`f64`/`f32`/`bool`/`str`/
  struct/enum (WriteFile on PE, `write` syscall on ELF). Structs print as `Name { f: v, ... }`;
  floats use `%g` style (6 significant digits, scientific outside `[-4, 6)`), including `inf`/`nan`.
- Diagnostics: E001 lexical, E002 syntax, E004 unsupported type/literal, E101/E102 undefined,
  E201/E202/E203/E204/E205 type & mutability, E303 break/continue outside loops,
  E405 unsupported put/print argument type.

Not supported yet (clear diagnostics): decimal/traits/impl/closures/generics/borrows/exceptions/
`for x in container`/indexing, aggregate (struct/enum) parameters/returns, struct fields of aggregate
type, and enum payloads of aggregate type.

See [docs/GTLang_语法与特性大全.md](docs/GTLang_语法与特性大全.md) for the reference language manual.

The previous generation of the project lives at [GotHCL458/GTlang](https://github.com/GotHCL458/GTlang) and is **no longer maintained**.

---

## License

This project is licensed under the [MIT License](LICENSE).
