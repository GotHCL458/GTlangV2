#!/usr/bin/env bash
# 构建内嵌用 TinyCC 静态库（vendor/tinycc/libtcc.a）
set -euo pipefail
cd "$(dirname "$0")/.."

TCC_SRC="$PWD/vendor/tinycc"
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
  # MinGW + Git-Bash：--config-mingw32 让 configure 生成 WIN32 目标（COFF 输出）
  if [[ ! -f config.mak ]]; then
    sh ./configure --config-mingw32 --enable-static --prefix="$TCC_SRC/dist" --cc=gcc
  fi
  make -f Makefile libtcc.a CC=gcc AR=ar
  echo "[tcc] libtcc.a: $TCC_SRC/libtcc.a"
}

case "$(uname -s)" in
  MINGW*|MSYS*|CYGWIN*) build_win ;;
  *) build_unix ;;
esac

ls -l "$TCC_SRC/libtcc.a"
