#!/usr/bin/env bash
# 构建内嵌用 TinyCC 静态库（vendor/tinycc/libtcc.a）
set -euo pipefail
cd "$(dirname "$0")/.."
ROOT="$PWD"

TCC_SRC="$ROOT/vendor/tinycc"
JOBS="$( (command -v nproc >/dev/null && nproc) || echo 2 )"

build_unix() {
  cd "$TCC_SRC"
  if [[ ! -f config.h ]]; then
    sh ./configure --enable-static --prefix="$TCC_SRC/dist" --cc=gcc
  fi
  make -j"$JOBS" libtcc.a
  make install >/dev/null 2>&1 || true
  echo "[tcc] libtcc.a: $TCC_SRC/libtcc.a"
  if [[ -d "$TCC_SRC/dist/lib/tcc" ]]; then
    echo "[tcc] runtime dir: $TCC_SRC/dist/lib/tcc"
  fi
}

build_win() {
  cd "$TCC_SRC"
  # 直接以 PE 目标编译单文件版 libtcc，避免 MSYS 下 configure 把目标误判为 Linux（产出 ELF 而非 COFF）
  cat > config.h <<'EOF'
#define TCC_VERSION "0.9.28"
#define CONFIG_TCCDIR "C:/gtc/tcc"
EOF
  # 生成内嵌预定义头（tccdefs_.h），否则运行时需要 tccdefs.h 文件
  if [[ ! -f tccdefs_.h ]]; then
    gcc -DC2STR conftest.c -o c2str.exe
    ./c2str.exe include/tccdefs.h tccdefs_.h
  fi
  # 运行期 lib 目录（include/tccdefs.h 等）
  mkdir -p dist/lib/tcc
  cp -r include dist/lib/tcc/include
  gcc -O2 -I. -DTCC_TARGET_X86_64 -DTCC_TARGET_PE -DONE_SOURCE=1 \
      -c libtcc.c -o libtcc_pe.o
  ar rcs libtcc.a libtcc_pe.o
  echo "[tcc] libtcc.a (PE target): $TCC_SRC/libtcc.a"
}

case "$(uname -s)" in
  MINGW*|MSYS*|CYGWIN*) build_win ;;
  *) build_unix ;;
esac

ls -l "$TCC_SRC/libtcc.a"

# 四目标内嵌 TCC（纯 C 后端）
cd "$ROOT"
bash tools/gen_tcc_blob.sh
