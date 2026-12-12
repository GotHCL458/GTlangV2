# 生成 build/nasm_blob.c：把宿主平台的 NASM 发行版可执行文件以 base64 内嵌进 gtc。
# Windows 宿主取 vendor/nasm/win64/nasm.exe，其它宿主取 vendor/nasm/linux64/nasm。
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$build = Join-Path $root 'build'
New-Item -ItemType Directory -Force -Path $build | Out-Null

if ($IsWindows -or $env:OS -eq 'Windows_NT') {
    $rel = 'vendor/nasm/win64/nasm.exe'
} else {
    $rel = 'vendor/nasm/linux64/nasm'
}
$bin = Join-Path $root $rel
$dst = Join-Path $build 'nasm_blob.c'

$sb = New-Object System.Text.StringBuilder
[void]$sb.AppendLine('/* 由 tools/gen_nasm_blob.ps1 生成：内嵌 NASM 发行版（宿主平台）。请勿手工编辑。 */')
[void]$sb.AppendLine('#include <stddef.h>')
if (Test-Path $bin) {
    $bytes = [System.IO.File]::ReadAllBytes($bin)
    $b64 = [Convert]::ToBase64String($bytes)
    [void]$sb.AppendLine("/* 来源: $rel（$($bytes.Length) 字节，base64 $($b64.Length) 字符） */")
    [void]$sb.AppendLine('const char gt_nasm_b64[] =')
    for ($i = 0; $i -lt $b64.Length; $i += 96) {
        $n = [Math]::Min(96, $b64.Length - $i)
        [void]$sb.AppendLine('    "' + $b64.Substring($i, $n) + '"')
    }
    [void]$sb.AppendLine(';')
    [void]$sb.AppendLine("const size_t gt_nasm_b64_len = $($b64.Length);")
} else {
    Write-Host "[nasm-blob] WARN: 未找到 $rel，内联汇编与运行时桩将不可用"
    [void]$sb.AppendLine('const char gt_nasm_b64[] = "";')
    [void]$sb.AppendLine('const size_t gt_nasm_b64_len = 0;')
}
[System.IO.File]::WriteAllText($dst, $sb.ToString(), [System.Text.Encoding]::ASCII)
Write-Host "[nasm-blob] build\nasm_blob.c（来源 $rel）"
