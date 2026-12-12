# 本地（Windows）开发构建：使用 clang（不依赖 MinGW）；CI 使用 make + MinGW
param(
    [switch]$Dev
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$build = Join-Path $root 'build'
New-Item -ItemType Directory -Force -Path $build | Out-Null

# 四目标内嵌 TCC blob（C 后端）
& (Join-Path $PSScriptRoot 'gen_tcc_blob.ps1')
if ($LASTEXITCODE -ne 0) { throw 'gen_tcc_blob failed' }

$srcs = @(
    'src/back/cgen.c', 'src/back/tccrt.c',
    'src/common.c', 'src/diag.c', 'src/platform.c', 'src/encoding.c',
    'src/ir/lir.c', 'src/ir/verify.c', 'src/ir/dump.c', 'src/ir/opt.c',
    'src/x64/encode.c', 'src/x64/disasm.c', 'src/x64/stubs.c', 'src/x64/regalloc.c', 'src/x64/isel.c',
    'src/x64/abi.c',
    'src/obj/obj.c', 'src/obj/coff.c', 'src/obj/elf.c', 'src/obj/read.c', 'src/obj/inspect.c',
    'src/link/pe.c', 'src/link/elf64.c',
    'src/front/lexer.c', 'src/front/parser.c', 'src/front/lower.c', 'src/front/front.c',
    'src/runtime/minirt.c', 'src/runtime/putrt.c', 'src/demo/hello_pe.c', 'src/demo/isel_pe.c', 'src/demo/cinterop.c',
    'src/cc/tcc_bridge.c'
) | ForEach-Object { Join-Path $root $_ }
$srcs += Join-Path $build 'tcc_blob.c'

$common = @('-std=c99', '-Wall', '-Wextra', '-Wno-unused-parameter', "-I$(Join-Path $root 'include')", '-DGT_NO_TCC', '-DGT_EMBED_TCC', '-D_CRT_SECURE_NO_WARNINGS')
if ($Dev) { $common += @('-O0', '-g') } else { $common += '-O2' }

Push-Location $root
try {
    & clang @common @srcs (Join-Path $root 'src/gtc.c') -o (Join-Path $build 'gtc.exe')
    if ($LASTEXITCODE -ne 0) { throw 'clang: gtc build failed' }

    & clang @common @srcs (Join-Path $root 'tests/unit/test_main.c') -o (Join-Path $build 'gtc_unit_tests.exe')
    if ($LASTEXITCODE -ne 0) { throw 'clang: unit tests build failed' }
} finally {
    Pop-Location
}

Write-Host '[build] build\gtc.exe, build\gtc_unit_tests.exe'
