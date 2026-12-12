#!/usr/bin/env bash
# 构建四份目标 TCC 可执行文件并生成 build/tcc_blob.c（CI/Linux）
set -euo pipefail
cd "$(dirname "$0")/.."
ROOT="$PWD"
BUILD="$ROOT/build"
TCC="$ROOT/vendor/tinycc"
CC="${CC:-}"
if [[ -z "$CC" ]]; then
  if command -v gcc >/dev/null 2>&1; then CC=gcc
  elif command -v clang >/dev/null 2>&1; then CC=clang
  else CC=cc; fi
fi
mkdir -p "$BUILD"

if [[ ! -f "$TCC/config.h" ]]; then
  printf '#define TCC_VERSION "0.9.28"\n#define CONFIG_TCCDIR "C:/gtc/tcc"\n' > "$TCC/config.h"
fi
if [[ ! -f "$TCC/tccdefs_.h" ]]; then
  ( cd "$TCC" && "$CC" -DC2STR conftest.c -o c2str 2>/dev/null && ./c2str include/tccdefs.h tccdefs_.h ) || true
fi

build_one() {
  local name="$1"; shift
  local out="$BUILD/$name"
  if [[ ! -f "$out" ]]; then
    "$CC" -O2 -DONE_SOURCE=1 "$@" -I"$TCC" -I"$TCC/include" "$TCC/tcc.c" -o "$out" 2>/dev/null || true
  fi
}
build_one tcc_0 -DTCC_TARGET_X86_64 -DTCC_TARGET_PE
build_one tcc_1 -DTCC_TARGET_I386 -DTCC_TARGET_PE
build_one tcc_2 -DTCC_TARGET_X86_64
build_one tcc_3 -DTCC_TARGET_I386

"$CC" -O2 "$ROOT/tools/gen_blob.c" -o "$BUILD/gen_blob"
"$BUILD/gen_blob" "$BUILD/tcc_blob.c" "$BUILD/tcc_0" "$BUILD/tcc_1" "$BUILD/tcc_2" "$BUILD/tcc_3" \
  "$TCC/include/tccdefs.h"
echo "[tcc-blob] build/tcc_blob.c"
