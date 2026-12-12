#!/usr/bin/env bash
# 运行单元测试 + 平台差异断言（CI 与本地共用）
set -euo pipefail
cd "$(dirname "$0")/.."

EXE=""
case "$(uname -s)" in
  MINGW*|MSYS*|CYGWIN*) EXE=".exe" ;;
esac

echo "[test] unit tests"
"./build/gtc_unit_tests${EXE}"

echo "[test] gtc --version"
"./build/gtc${EXE}" --version

echo "[test] gtc targets"
"./build/gtc${EXE}" targets

echo "[test] gtc doctor"
doctor_out="$("./build/gtc${EXE}" doctor)"
echo "$doctor_out"

echo "[test] frontend check"
"./build/gtc${EXE}" check tests/gt/demo.gt
if "./build/gtc${EXE}" check tests/gt/bad_syntax.gt >/dev/null 2>&1; then
  echo "[test] FAIL: bad_syntax.gt 应当报错" >&2
  exit 1
fi

echo "[test] frontend hello (strings/put)"
"./build/gtc${EXE}" build tests/gt/hello.gt -o "./build/hello_demo${EXE}"
hello_out="$("./build/hello_demo${EXE}")"
hello_expect="$(printf 'hello, gt world!\n40 + 2 = 42\n-123\ntrue\nfalse')"
if [[ "$hello_out" != "$hello_expect" ]]; then
  echo "[test] FAIL: hello 输出不匹配" >&2
  printf '%s\n' "$hello_out" >&2
  exit 1
fi
rm -f "./build/hello_demo${EXE}"

echo "[test] frontend structs (fields / value copy / put)"
"./build/gtc${EXE}" build tests/gt/structs.gt -o "./build/structs_demo${EXE}"
structs_out="$("./build/structs_demo${EXE}")"
structs_expect="$(printf '7\n12\n3\n100\n用户 { id: 1, name: gt, active: true }\n点 { x: -1, y: 0 }')"
if [[ "$structs_out" != "$structs_expect" ]]; then
  echo "[test] FAIL: structs 输出不匹配" >&2
  printf '%s\n' "$structs_out" >&2
  exit 1
fi
rm -f "./build/structs_demo${EXE}"

echo "[test] frontend enums (match / if let / while let)"
"./build/gtc${EXE}" build tests/gt/enums.gt -o "./build/enums_demo${EXE}"
enums_out="$("./build/enums_demo${EXE}")"
enums_expect="$(printf '颜色::Green\ntrue\ntrue\n形状::Rect(3, 4)\n7\nmid\nnot circle\n1\n2\n3\nfive')"
if [[ "$enums_out" != "$enums_expect" ]]; then
  echo "[test] FAIL: enums 输出不匹配" >&2
  printf '%s\n' "$enums_out" >&2
  exit 1
fi
rm -f "./build/enums_demo${EXE}"

echo "[test] frontend control flow (do-while / labels / for-else)"
"./build/gtc${EXE}" build tests/gt/controlflow.gt -o "./build/cf_demo${EXE}"
cf_out="$("./build/cf_demo${EXE}")"
cf_expect="$(printf '0\n1\n2\n0\n10\n0\n1\ndone')"
if [[ "$cf_out" != "$cf_expect" ]]; then
  echo "[test] FAIL: controlflow 输出不匹配" >&2
  printf '%s\n' "$cf_out" >&2
  exit 1
fi
rm -f "./build/cf_demo${EXE}"

echo "[test] frontend floats (f64 arithmetic / conversions / put)"
"./build/gtc${EXE}" build tests/gt/floats.gt -o "./build/floats_demo${EXE}"
floats_out="$("./build/floats_demo${EXE}")"
floats_expect="$(printf '3.14\n2\n0.0015\n-0.5\n1e+20\n100\n1e-05\n3.75\n0.75\n3.375\n1.5\n3\ntrue\ntrue\ntrue\n-1.5\n3\n3\nfalse\ntrue\n3.75\n12.5664\n4\n点 { x: 1.5, y: 2.5 }\n数值::V(2.5)\n2.5\n2.5\n2\n2.75\n1.5\nmatched\n3.14159\ninf\nnan')"
if [[ "$floats_out" != "$floats_expect" ]]; then
  echo "[test] FAIL: floats 输出不匹配" >&2
  printf '%s\n' "$floats_out" >&2
  exit 1
fi
rm -f "./build/floats_demo${EXE}"

echo "[test] frontend strings (concat/len/index/slice/conversions/interpolation)"
"./build/gtc${EXE}" build tests/gt/strings.gt -o "./build/strings_demo${EXE}"
strings_out="$("./build/strings_demo${EXE}")"
strings_expect="$(cat <<'EOF'
hello world
11
true
true
104
100
hello
world
42
-7
true
3.5
124
5
false
true
raw\n$name
0
你好，世界
1 + 2 = 3
nested=43
escaped=$name
dollar $ end
EOF
)"
if [[ "$strings_out" != "$strings_expect" ]]; then
  echo "[test] FAIL: strings 输出不匹配" >&2
  printf '%s\n' "$strings_out" >&2
  exit 1
fi
rm -f "./build/strings_demo${EXE}"

echo "[test] frontend tuples (literal / field / destructure / multi-assign / return)"
"./build/gtc${EXE}" build tests/gt/tuples.gt -o "./build/tuples_demo${EXE}"
tuples_out="$("./build/tuples_demo${EXE}")"
tuples_expect="$(printf '1\na\n10\n20\n4\n3\n9\n7\n5\n10\n6\n(1, 2)\n(true, 3.5, z)\n100')"
if [[ "$tuples_out" != "$tuples_expect" ]]; then
  echo "[test] FAIL: tuples 输出不匹配" >&2
  printf '%s\n' "$tuples_out" >&2
  exit 1
fi
rm -f "./build/tuples_demo${EXE}"

echo "[test] frontend containers (list/set/map/index/slice/for-in/comprehension)"
"./build/gtc${EXE}" build tests/gt/containers.gt -o "./build/containers_demo${EXE}"
containers_out="$("./build/containers_demo${EXE}")"
containers_expect="$(printf '[1, 2, 3]\n3\n1\n3\n[2, 3]\n10\n7\n[1, 2, 3]\n3\n3\n[1, 2]\n{3, 7}\ntrue\nfalse\n2\n1\n0\n2\ntrue\n[a, b]\n{a: 1, b: 2}\n20\na\nb\n97\n98\n[0, 1, 4, 9, 16]\n[0, 2, 4, 6, 8]\n[0, 1, 2]\n[2, 3, 4]\n15\n[1, 2]\n2\n[7, 8, 9]\n9')"
if [[ "$containers_out" != "$containers_expect" ]]; then
  echo "[test] FAIL: containers 输出不匹配" >&2
  printf '%s\n' "$containers_out" >&2
  exit 1
fi
rm -f "./build/containers_demo${EXE}"

echo "[test] frontend builtins (string/number helpers, assert, defer, str patterns)"
"./build/gtc${EXE}" build tests/gt/builtins.gt -o "./build/builtins_demo${EXE}"
builtins_out="$("./build/builtins_demo${EXE}")"
builtins_expect="$(printf '5\n2.5\n3\n7\n1.5\n2.5\nhello\nworld\n6\n-1\nABC\nabc\nx\nababab\na+b+c\n  7\n7**\n   42\n[a, b, c]\n3\na-b-c\n第一\n第二\n其它\n主体\n收尾二\n收尾一')"
if [[ "$builtins_out" != "$builtins_expect" ]]; then
  echo "[test] FAIL: builtins 输出不匹配" >&2
  printf '%s\n' "$builtins_out" >&2
  exit 1
fi
rm -f "./build/builtins_demo${EXE}"

echo "[test] frontend options (Option/Result, ? propagation, ??, in, pipe)"
"./build/gtc${EXE}" build tests/gt/options.gt -o "./build/options_demo${EXE}"
options_out="$("./build/options_demo${EXE}")"
options_expect="$(printf 'Result::Ok(5)\nResult::Err(不是偶数)\nResult::Ok(104)\nResult::Err(不是偶数)\nOption::Some(5)\nOption::None\n5\n42\ntrue\nfalse\ntrue\ntrue\nfalse\n6\n6\nOption::Some(20)\nOption::None\nOption::Some(用户 { 名字: 张三, 年龄: 30 })\nOption::Some(张三)\nOption::None\n-1\n张三')"
if [[ "$options_out" != "$options_expect" ]]; then
  echo "[test] FAIL: options 输出不匹配" >&2
  printf '%s\n' "$options_out" >&2
  exit 1
fi
rm -f "./build/options_demo${EXE}"

echo "[test] frontend errors (try/expt/fily/throw)"
"./build/gtc${EXE}" build tests/gt/errors.gt -o "./build/errors_demo${EXE}"
errors_out="$("./build/errors_demo${EXE}")"
errors_expect="$(printf '清理\n10\n捕获 负数：-3\n清理\n-1\n内层正常\n内层处理 内层错误\n外层处理 外层错误\n正常路径\n总会执行\n完成')"
if [[ "$errors_out" != "$errors_expect" ]]; then
  echo "[test] FAIL: errors 输出不匹配" >&2
  printf '%s\n' "$errors_out" >&2
  exit 1
fi
rm -f "./build/errors_demo${EXE}"

echo "[test] frontend methods (impl/self/struct params/nested fn)"
"./build/gtc${EXE}" build tests/gt/methods.gt -o "./build/methods_demo${EXE}"
methods_out="$("./build/methods_demo${EXE}")"
methods_expect="$(printf '点 { x: 4, y: 6 }\n52\n点 { x: 10, y: 20 }\n0\n30')"
if [[ "$methods_out" != "$methods_expect" ]]; then
  echo "[test] FAIL: methods 输出不匹配" >&2
  printf '%s\n' "$methods_out" >&2
  exit 1
fi
rm -f "./build/methods_demo${EXE}"

echo "[test] frontend closures (capture/first-class/indirect call)"
"./build/gtc${EXE}" build tests/gt/closures.gt -o "./build/closures_demo${EXE}"
closures_out="$("./build/closures_demo${EXE}")"
closures_expect="$(printf '15\n11\n8\n30\n6\n6\n6\n42\n42\n103')"
if [[ "$closures_out" != "$closures_expect" ]]; then
  echo "[test] FAIL: closures 输出不匹配" >&2
  printf '%s\n' "$closures_out" >&2
  exit 1
fi
rm -f "./build/closures_demo${EXE}"

echo "[test] frontend modern (generics/attributes/do/comptime/with/math/asm)"
"./build/gtc${EXE}" build tests/gt/modern.gt -o "./build/modern_demo${EXE}"
modern_out="$("./build/modern_demo${EXE}")"
modern_expect="$(printf '42\n9\n7\n盒 { v: 7 }\n4\n256\n2\n3\n3\n0\n1\n1\n0\n3\n6\n5')"
if [[ "$modern_out" != "$modern_expect" ]]; then
  echo "[test] FAIL: modern 输出不匹配" >&2
  printf '%s\n' "$modern_out" >&2
  exit 1
fi
rm -f "./build/modern_demo${EXE}"

echo "[test] frontend operators (impl add/sub/mul/div/rem/neg/eq/ne/lt/le/gt/ge)"
"./build/gtc${EXE}" build tests/gt/operators.gt -o "./build/operators_demo${EXE}"
operators_out="$("./build/operators_demo${EXE}")"
operators_expect="$(printf '向量 { x: 4, y: 6 }\n向量 { x: 2, y: 2 }\n向量 { x: 3, y: 8 }\n向量 { x: 3, y: 2 }\n向量 { x: 0, y: 0 }\n向量 { x: -1, y: -2 }\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\n向量 { x: 4, y: 12 }\n只有加法 { v: 7 }\ntrue\ntrue')"
if [[ "$operators_out" != "$operators_expect" ]]; then
  echo "[test] FAIL: operators 输出不匹配" >&2
  printf '%s\n' "$operators_out" >&2
  exit 1
fi
rm -f "./build/operators_demo${EXE}"

echo "[test] frontend stdlib (math/string 扩展、裸内存、字符串构建器)"
"./build/gtc${EXE}" build tests/gt/stdlib.gt -o "./build/stdlib_demo${EXE}"
stdlib_out="$("./build/stdlib_demo${EXE}")"
stdlib_expect="$(printf '1.41421\n0.785398\n1.5\n5\n3\n3\n3\n1.5708\n0\n0.785398\n2.71828\n6\n12\n1024\n12\n24\n120\n55\ntrue\nfalse\n10\ncba\nHello\n2\n1\n1\n1\n0\n4\nab   |\n   ab|\n00042\n  ab  |\n42\n7\n42\n值=42,1.5\nab')"
if [[ "$stdlib_out" != "$stdlib_expect" ]]; then
  echo "[test] FAIL: stdlib 输出不匹配" >&2
  printf '%s\n' "$stdlib_out" >&2
  exit 1
fi
rm -f "./build/stdlib_demo${EXE}"

echo "[test] frontend dyn (trait 对象/动态分发/自动装箱/返回值装箱)"
"./build/gtc${EXE}" build tests/gt/dyn.gt -o "./build/dyn_demo${EXE}"
dyn_out="$("./build/dyn_demo${EXE}")"
dyn_expect="$(printf '圆\n12.5664\n矩形\n12\n28.2743\n圆\n4\n圆')"
if [[ "$dyn_out" != "$dyn_expect" ]]; then
  echo "[test] FAIL: dyn 输出不匹配" >&2
  printf '%s\n' "$dyn_out" >&2
  exit 1
fi
rm -f "./build/dyn_demo${EXE}"

echo "[test] frontend decimal (字面量/算术/比较/转换/格式化)"
"./build/gtc${EXE}" build tests/gt/decimal.gt -o "./build/decimal_demo${EXE}"
dec_out="$("./build/decimal_demo${EXE}")"
dec_expect="$(printf '0.3\ntrue\n3\n0.25\n3.5\n0.333333\n-0.1\ntrue\nfalse\ntrue\n3\n0.5\n2.5\n3.75\n2.25\n0.5\n2.5\ntrue\n123456789012345678\n2')"
if [[ "$dec_out" != "$dec_expect" ]]; then
  echo "[test] FAIL: decimal 输出不匹配" >&2
  printf '%s\n' "$dec_out" >&2
  exit 1
fi
rm -f "./build/decimal_demo${EXE}"

echo "[test] frontend randjson (random/json/toml/entropy/core)"
"./build/gtc${EXE}" build tests/gt/randjson.gt -o "./build/randjson_demo${EXE}"
randjson_out="$("./build/randjson_demo${EXE}")"
randjson_expect="$(cat <<'EOF'
true
true
true
true
true
true
true
"he said \"hi\"\n"
a
b
1
1
42
true
null
[1, 2, 3]
{"a": 1, "b": 2}
{"a":1,"b":[2,3]}
{
  "a": 1
}
a=1;b=x
a = "1"
b = "x"

16
36
true
gtc 0.0.1-d
hi
EOF
)"
if [[ "$randjson_out" != "$randjson_expect" ]]; then
  echo "[test] FAIL: randjson 输出不匹配" >&2
  printf '%s\n' "$randjson_out" >&2
  exit 1
fi
rm -f "./build/randjson_demo${EXE}"

echo "[test] frontend crypto (sha256/hmac/hex)"
"./build/gtc${EXE}" build tests/gt/crypto.gt -o "./build/crypto_demo${EXE}"
crypto_out="$("./build/crypto_demo${EXE}")"
crypto_expect="$(printf 'ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad\n4142\nAB\n64\n2d93cbc1be167bcb1637a4a23cbff01a7878f0c50ee833954ea5221bb1b8c628')"
if [[ "$crypto_out" != "$crypto_expect" ]]; then
  echo "[test] FAIL: crypto 输出不匹配" >&2
  printf '%s\n' "$crypto_out" >&2
  exit 1
fi
rm -f "./build/crypto_demo${EXE}"

echo "[test] frontend modules (import a.b.c / as 别名)"
"./build/gtc${EXE}" build tests/gt/modmain.gt -o "./build/modules_demo${EXE}"
modules_out="$("./build/modules_demo${EXE}")"
modules_expect="$(printf '25\n你好，甲\n3\n你好，乙')"
if [[ "$modules_out" != "$modules_expect" ]]; then
  echo "[test] FAIL: modules 输出不匹配" >&2
  printf '%s\n' "$modules_out" >&2
  exit 1
fi
rm -f "./build/modules_demo${EXE}"

echo "[test] frontend misc (借用透传 / 通道批量 / fn_addr)"
"./build/gtc${EXE}" build tests/gt/misc.gt -o "./build/misc_demo${EXE}"
misc_out="$("./build/misc_demo${EXE}")"
misc_expect="$(printf '10\n3\n[1, 2]\n1\ntrue')"
if [[ "$misc_out" != "$misc_expect" ]]; then
  echo "[test] FAIL: misc 输出不匹配" >&2
  printf '%s\n' "$misc_out" >&2
  exit 1
fi
rm -f "./build/misc_demo${EXE}"

echo "[test] embedded nasm (gtc asm：32/64 位机器码)"
grep -q "内嵌发行版" <<<"$doctor_out" || { echo "[test] FAIL: 未报告内嵌 NASM 发行版" >&2; exit 1; }
printf 'mov rax, 42\n' > build/asm_probe.asm
"./build/gtc${EXE}" asm build/asm_probe.asm -o build/asm_probe.bin --bits=64
test -s build/asm_probe.bin || { echo "[test] FAIL: 64 位 asm 产物为空" >&2; exit 1; }
printf 'mov eax, 42\n' > build/asm_probe32.asm
"./build/gtc${EXE}" asm build/asm_probe32.asm -o build/asm_probe32.bin --bits=32
test -s build/asm_probe32.bin || { echo "[test] FAIL: 32 位 asm 产物为空" >&2; exit 1; }
rm -f build/asm_probe.asm build/asm_probe.bin build/asm_probe32.asm build/asm_probe32.bin

echo "[test] frontend asm (内联汇编：立即数/循环/乘法)"
"./build/gtc${EXE}" build tests/gt/asm.gt -o "./build/asm_demo${EXE}"
asm_out="$("./build/asm_demo${EXE}")"
asm_expect="$(printf '42\n55\n42')"
if [[ "$asm_out" != "$asm_expect" ]]; then
  echo "[test] FAIL: asm 输出不匹配" >&2
  printf '%s\n' "$asm_out" >&2
  exit 1
fi
rm -f "./build/asm_demo${EXE}"

echo "[test] frontend asm32 (32 位内联汇编)"
if [[ -n "$EXE" ]]; then ASM32_TARGET="i686-win32"; else ASM32_TARGET="i686-linux"; fi
"./build/gtc${EXE}" build tests/gt/asm32.gt --target="$ASM32_TARGET" -o "./build/asm32_demo${EXE}"
asm32_out="$("./build/asm32_demo${EXE}")"
if [[ "$asm32_out" != "$asm_expect" ]]; then
  echo "[test] FAIL: asm32 输出不匹配（$ASM32_TARGET）" >&2
  printf '%s\n' "$asm32_out" >&2
  exit 1
fi
rm -f "./build/asm32_demo${EXE}"

echo "[test] bare-metal (i686-none 带 Multiboot 头 / x86_64-none)"
"./build/gtc${EXE}" build tests/gt/bare.gt --target=i686-none -o "./build/bare32.elf"
test -s "./build/bare32.elf" || { echo "[test] FAIL: 裸机 ELF32 未生成" >&2; exit 1; }
od -An -tx1 -j 4096 -N 4 "./build/bare32.elf" | tr -d ' \n' | grep -q '02b0ad1b' || {
  echo "[test] FAIL: 缺少 Multiboot v1 头（magic 0x1BADB002）" >&2
  exit 1
}
"./build/gtc${EXE}" inspect "./build/bare32.elf" | grep -q "ELF32 可执行" || {
  echo "[test] FAIL: 裸机镜像不是 ELF32 可执行" >&2
  exit 1
}
"./build/gtc${EXE}" build tests/gt/bare64.gt --target=x86_64-none -o "./build/bare64.elf"
test -s "./build/bare64.elf" || { echo "[test] FAIL: 裸机 ELF64 未生成" >&2; exit 1; }
"./build/gtc${EXE}" inspect "./build/bare64.elf" | grep -q "ELF64 可执行" || {
  echo "[test] FAIL: 裸机镜像不是 ELF64 可执行" >&2
  exit 1
}
rm -f ./build/bare32.elf ./build/bare64.elf

echo "[test] embedded tcc assertion"
if [[ -f vendor/tinycc/libtcc.a ]]; then
  grep -q "TinyCC" <<<"$doctor_out" || { echo "[test] FAIL: embedded tcc expected but not reported" >&2; exit 1; }
else
  echo "[test] skip: vendor/tinycc/libtcc.a not built"
fi

help_out="$("./build/gtc${EXE}" help)"
echo "[test] help platform assertions"
if [[ -n "$EXE" ]]; then
  grep -q "PE32+" <<<"$help_out"
  grep -q "kernel32.dll" <<<"$help_out"
  grep -q "link.exe" <<<"$help_out"
  if grep -q "ELF64" <<<"$help_out"; then
    echo "[test] FAIL: windows help must not mention ELF64" >&2
    exit 1
  fi
else
  grep -q "ELF64" <<<"$help_out"
  grep -q "syscall" <<<"$help_out"
  if grep -q "kernel32.dll" <<<"$help_out"; then
    echo "[test] FAIL: linux help must not mention kernel32.dll" >&2
    exit 1
  fi
fi
echo "[test] ok"
