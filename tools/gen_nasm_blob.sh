#!/usr/bin/env bash
# 生成 build/nasm_blob.c：把宿主平台的 NASM 发行版可执行文件以 base64 内嵌进 gtc（CI/Linux）。
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p build

case "$(uname -s)" in
  MINGW*|MSYS*|CYGWIN*) REL="vendor/nasm/win64/nasm.exe" ;;
  *) REL="vendor/nasm/linux64/nasm" ;;
esac
DST="build/nasm_blob.c"

{
  echo '/* 由 tools/gen_nasm_blob.sh 生成：内嵌 NASM 发行版（宿主平台）。请勿手工编辑。 */'
  echo '#include <stddef.h>'
  if [[ -f "$REL" ]]; then
    echo "/* 来源: $REL */"
    echo 'const char gt_nasm_b64[] ='
    if base64 --help 2>/dev/null | grep -q -- '-w'; then
      base64 -w 96 "$REL" | sed 's/^/    "/; s/$/"/'
    else
      base64 "$REL" | tr -d '\n' | fold -w 96 | sed 's/^/    "/; s/$/"/'
    fi
    echo ';'
    echo "const size_t gt_nasm_b64_len = $(base64 "$REL" | tr -d '\n' | wc -c);"
  else
    echo "[nasm-blob] WARN: 未找到 $REL，内联汇编与运行时桩将不可用" >&2
    echo 'const char gt_nasm_b64[] = "";'
    echo 'const size_t gt_nasm_b64_len = 0;'
  fi
} > "$DST"
echo "[nasm-blob] $DST（来源 $REL）"
