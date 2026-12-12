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
