#!/usr/bin/env bash
# 构建 gtc（Linux / Git-Bash + MinGW 环境）
set -euo pipefail
cd "$(dirname "$0")/.."

mode="${1:---release}"
jobs="$( (command -v nproc >/dev/null && nproc) || echo 2 )"

if [[ "$mode" == "--dev" ]]; then
  make -j"$jobs" CFLAGS="-std=c99 -O0 -g -Wall -Wextra -Wno-unused-parameter -Iinclude"
else
  make -j"$jobs"
fi

echo "[build] artifacts:"
ls -1 build/ 2>/dev/null || true
