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
EXT=""
LIBS=""
case "$(uname -s)" in
  MINGW*|MSYS*|CYGWIN*) EXT=".exe"; LIBS="-luser32 -lgdi32" ;;
esac
mkdir -p "$BUILD"

if [[ ! -f "$TCC/config.h" ]]; then
  printf '#define TCC_VERSION "0.9.28"\n#define CONFIG_TCCDIR "C:/gtc/tcc"\n' > "$TCC/config.h"
fi
if [[ ! -f "$TCC/tccdefs_.h" ]]; then
  ( cd "$TCC" && "$CC" -DC2STR conftest.c -o c2str 2>/dev/null && ./c2str include/tccdefs.h tccdefs_.h ) || true
fi

build_one() {
  local name="$1"; shift
  local out="$BUILD/$name$EXT"
  if [[ ! -f "$out" ]]; then
    if ! "$CC" -O2 -DONE_SOURCE=1 "$@" -I"$TCC" -I"$TCC/include" "$TCC/tcc.c" -o "$out" $LIBS; then
      echo "[tcc-blob] WARN: 构建 $name 失败"
    fi
  fi
  if [[ -f "$out" ]]; then
    ls -l "$out"
  fi
}
build_one tcc_0 -DTCC_TARGET_X86_64 -DTCC_TARGET_PE
build_one tcc_1 -DTCC_TARGET_I386 -DTCC_TARGET_PE
build_one tcc_2 -DTCC_TARGET_X86_64
build_one tcc_3 -DTCC_TARGET_I386

"$CC" -O2 "$ROOT/tools/gen_blob.c" -o "$BUILD/gen_blob"
"$BUILD/gen_blob" "$BUILD/tcc_blob.c" "$BUILD/tcc_0$EXT" "$BUILD/tcc_1$EXT" "$BUILD/tcc_2$EXT" \
  "$BUILD/tcc_3$EXT" "$TCC/include/tccdefs.h"
echo "[tcc-blob] build/tcc_blob.c"
