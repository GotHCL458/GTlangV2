# 构建四份目标 TCC 可执行文件并生成 build/tcc_blob.c（Windows 本地/CI）
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$build = Join-Path $root 'build'
$tcc = Join-Path $root 'vendor/tinycc'
$cc = if ($env:CC) { $env:CC } else { 'clang' }
New-Item -ItemType Directory -Force -Path $build | Out-Null

if (-not (Test-Path (Join-Path $tcc 'config.h'))) {
    @('#define TCC_VERSION "0.9.28"', '#define CONFIG_TCCDIR "C:/gtc/tcc"') |
        Set-Content -Encoding ascii (Join-Path $tcc 'config.h')
}
if (-not (Test-Path (Join-Path $tcc 'tccdefs_.h'))) {
    Push-Location $tcc
    try {
        & $cc -DC2STR conftest.c -o c2str.exe 2>$null
        if (Test-Path c2str.exe) { & .\c2str.exe include/tccdefs.h tccdefs_.h 2>$null }
    } finally { Pop-Location }
}

$variants = @(
    @{ Name = 'tcc_0'; Defs = @('-DTCC_TARGET_X86_64', '-DTCC_TARGET_PE') },
    @{ Name = 'tcc_1'; Defs = @('-DTCC_TARGET_I386', '-DTCC_TARGET_PE') },
    @{ Name = 'tcc_2'; Defs = @('-DTCC_TARGET_X86_64') },
    @{ Name = 'tcc_3'; Defs = @('-DTCC_TARGET_I386') }
)
$bins = @()
foreach ($v in $variants) {
    $out = Join-Path $build ($v.Name + '.exe')
    if (-not (Test-Path $out)) {
        & $cc -O2 -DONE_SOURCE=1 @($v.Defs) "-I$tcc" "-I$($tcc)/include" (Join-Path $tcc 'tcc.c') -o $out 2>$null
    }
    $bins += $out
}

$gen = Join-Path $build 'gen_blob.exe'
& $cc -O2 (Join-Path $root 'tools/gen_blob.c') -o $gen
if ($LASTEXITCODE -ne 0) { throw 'gen_blob build failed' }
$blob = Join-Path $build 'tcc_blob.c'
& $gen $blob $bins[0] $bins[1] $bins[2] $bins[3] (Join-Path $tcc 'include/tccdefs.h')
if ($LASTEXITCODE -ne 0) { throw 'gen_blob run failed' }
Write-Host '[tcc-blob] build\tcc_blob.c'
