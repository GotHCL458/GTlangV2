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
