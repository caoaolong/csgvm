#Requires -Version 5.1
<#
    P1 语法/AST 冒烟：用 --parse-only --ast 解析 tests/p1_syntax.java，
    再检查新增语法结构是否进入 AST JSON。只验证词法/语法与 AST 形状，
    不触发 sema/lower（这些切片属于 P2）。
#>
[CmdletBinding()]
param()
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$root = Split-Path -Parent $PSScriptRoot
$csgc = Join-Path $root 'build\csgc.exe'
if (-not (Test-Path -LiteralPath $csgc)) { throw "missing $csgc (run make first)" }
$src = Join-Path $root 'tests\p1_syntax.java'
$work = Join-Path $root 'build\tests'
New-Item -ItemType Directory -Path $work -Force | Out-Null
$jsonPath = Join-Path $work 'p1_syntax.ast.json'
if (Test-Path -LiteralPath $jsonPath) { Remove-Item -LiteralPath $jsonPath -Force }

$out = & $csgc --parse-only --ast $src -o $jsonPath 2>&1
if ($LASTEXITCODE -ne 0) {
    ($out | Out-String).Trim() | Write-Host
    throw "P1 syntax parse failed: tests/p1_syntax.java"
}
$raw = Get-Content -LiteralPath $jsonPath -Raw -Encoding UTF8
$j = $raw | ConvertFrom-Json
$checks = @(
    'AST_EX_SWITCH', 'AST_EX_ARRAY_INIT', 'AST_EX_ASSIGN',
    'AST_ST_YIELD', 'AST_ST_LOCAL_CLASS', 'AST_EX_INSTANCEOF',
    '"pattern":', '"arrow":', '"is_static":', '"is_sealed":',
    '"is_record":', '"is_annotation"', '"record_params":'
)
$missing = @()
foreach ($k in $checks) {
    if ($raw.IndexOf($k, [StringComparison]::Ordinal) -lt 0) { $missing += $k }
}
if ($j.class_count -lt 1 -or $j.classes[0].name -ne 'P1Syntax') {
    throw 'P1 syntax AST top-level class mismatch'
}
if (-not $j.imports[0].is_static) { $missing += 'imports[0].is_static' }
$nested = @()
if ($j.classes[0].PSObject.Properties.Name -contains 'nested') { $nested = $j.classes[0].nested }
$topNames = @($j.classes | ForEach-Object { $_.name })
foreach ($nm in @('Ann', 'I', 'Pair', 'E', 'Sub', 'Inner', 'Local', 'Outer')) {
    $flat = "P1Syntax`$$nm"
    $found = ($nested | Where-Object { $_.name -eq $nm }) -or ($topNames -contains $flat)
    if (-not $found) { $missing += "nested $nm" }
}
if ($missing.Count -gt 0) {
    throw ('P1 AST JSON missing: ' + ($missing -join ', '))
}
Write-Host 'P1 syntax/AST smoke: PASS'