#Requires -Version 5.1
<#
    CSIT 基线即时编译器回归（x86_64 JIT）

    对每个夹具分别用三种方式运行 csgv：
      1. CSG_CSIT=0                解释器基线（语义参照）
      2. CSG_CSIT=1 默认阈值        热方法计数达到默认阈值后编译并进入 CSIT
      3. CSG_CSIT_THRESHOLD=1      首次进入即编译，覆盖尽量多的机器码生成路径
    校验 2/3 的 stdout 与 1 完全一致，并检查 CSIT 统计确有编译与进入记录。
    另测：CSG_CSIT=0 关闭开关、CSG_PROF=1 慢速钩子下自动禁用、热循环基准加速比。

    用法：
        powershell -NoProfile -ExecutionPolicy Bypass -File tests/csit.ps1
        make csit
#>
[CmdletBinding()]
param()

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
try { [Console]::OutputEncoding = [System.Text.UTF8Encoding]::new($false) } catch { }

$Root     = Split-Path -Parent $PSScriptRoot
$SrcDir   = Join-Path $Root 'tests\csit'
$WorkDir  = Join-Path $Root 'build\csit'

$script:Pass = 0
$script:Fail = 0
$script:Skip = 0

function Resolve-Tool {
    param([Parameter(Mandatory)][string]$Name)
    foreach ($c in @((Join-Path $Root "build\$Name"), (Join-Path $Root "build\$Name.exe"))) {
        if (Test-Path -LiteralPath $c -PathType Leaf) { return $c }
    }
    throw "缺少可执行文件：build\$Name（请先 make）"
}

function ConvertTo-Arg {
    param([string]$Value)
    if ($Value -match '[\s"]') { return '"' + ($Value -replace '"', '\"') + '"' }
    return $Value
}

function Write-Ok {
    param([string]$Name, [string]$Text)
    $script:Pass++
    Write-Output ('  ok   {0,-28} {1}' -f $Name, $Text)
}

function Write-Fail {
    param([string]$Name, [string]$Reason, [string]$Detail = '')
    $script:Fail++
    Write-Output ('  FAIL {0,-28} {1}' -f $Name, $Reason)
    if ($Detail) {
        foreach ($line in ($Detail -split "`r?`n" | Select-Object -First 5)) {
            if ($line) { Write-Output ('         ' + $line) }
        }
    }
}

function Write-Skip {
    param([string]$Name, [string]$Reason)
    $script:Skip++
    Write-Output ('  skip {0,-28} {1}' -f $Name, $Reason)
}

function Get-Normalized {
    param([AllowEmptyString()][string]$Text)
    $t = $Text -replace "`r`n", "`n"
    $t = $t -replace "`n+$", ""
    return $t + "`n"
}

# 运行 csgv：独立控制 CSIT 相关环境变量，分别捕获 stdout / stderr / 退出码
function Invoke-Csgv {
    param(
        [Parameter(Mandatory)][string]$ClassPath,
        [Parameter(Mandatory)][string]$MainClass,
        [hashtable]$Env = @{}
    )
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $script:Csgv
    $psi.Arguments = '-cp ' + (ConvertTo-Arg $ClassPath) + ' ' + (ConvertTo-Arg $MainClass)
    $psi.UseShellExecute = $false
    $psi.CreateNoWindow = $true
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $utf8 = New-Object System.Text.UTF8Encoding $false
    $psi.StandardOutputEncoding = $utf8
    $psi.StandardErrorEncoding = $utf8
    foreach ($k in @('CSG_CSIT', 'CSG_CSIT_THRESHOLD', 'CSG_CSIT_STATS', 'CSG_PROF')) {
        if ($psi.EnvironmentVariables.ContainsKey($k)) { $psi.EnvironmentVariables.Remove($k) }
    }
    foreach ($k in $Env.Keys) { $psi.EnvironmentVariables[$k] = [string]$Env[$k] }
    $sw = [System.Diagnostics.Stopwatch]::StartNew()
    $proc = [System.Diagnostics.Process]::Start($psi)
    $outTask = $proc.StandardOutput.ReadToEndAsync()
    $errTask = $proc.StandardError.ReadToEndAsync()
    $proc.WaitForExit()
    $sw.Stop()
    [pscustomobject]@{
        ExitCode = $proc.ExitCode
        StdOut   = $outTask.Result
        StdErr   = $errTask.Result
        Ms       = $sw.ElapsedMilliseconds
    }
}

function Get-CsitStat {
    param([string]$StdErr)
    if ($StdErr -match '\[csit\] compiled=(\d+) skipped=(\d+) bc_kb=([\d.]+) native_kb=([\d.]+) enters=(\d+) deopts=(\d+)') {
        return [pscustomobject]@{
            Compiled = [int]$Matches[1]
            Skipped  = [int]$Matches[2]
            BcKb     = [double]$Matches[3]
            NativeKb = [double]$Matches[4]
            Enters   = [int]$Matches[5]
            Deopts   = [int]$Matches[6]
        }
    }
    return $null
}

try {
    $script:Csgv = Resolve-Tool 'csgv'
}
catch {
    Write-Output $_.Exception.Message
    exit 1
}

$javac = Get-Command javac -ErrorAction SilentlyContinue
if (-not $javac) {
    Write-Output '未找到 javac，跳过 CSIT 回归'
    exit 0
}

if (-not (Test-Path -LiteralPath $SrcDir -PathType Container)) {
    Write-Output "找不到夹具目录：$SrcDir"
    exit 1
}

if (Test-Path -LiteralPath $WorkDir) { Remove-Item -LiteralPath $WorkDir -Recurse -Force }
New-Item -ItemType Directory -Path $WorkDir -Force | Out-Null

$cases = @('ArithOps', 'HotLoops', 'LambdaExceptions', 'InlineT', 'VCallT', 'VCallT2', 'ICallT', 'BlockT')
Write-Output "CSIT 即时编译回归`n"
Write-Output '— 语义差分（JIT vs 解释器） —'

foreach ($name in $cases) {
    $src = Join-Path $SrcDir "$name.java"
    $dest = Join-Path $WorkDir $name
    New-Item -ItemType Directory -Path $dest -Force | Out-Null
    $jc = & $javac.Source -encoding UTF-8 -d $dest $src 2>&1
    if ($LASTEXITCODE -ne 0) {
        Write-Fail $name 'javac 编译失败' ($jc -join "`n")
        continue
    }

    $off = Invoke-Csgv -ClassPath $dest -MainClass $name -Env @{ CSG_CSIT = '0' }
    if ($off.ExitCode -ne 0) {
        Write-Fail $name '解释器基线运行失败' $off.StdErr
        continue
    }

    # 默认阈值：验证热方法计数触发路径与正常默认开关
    $def = Invoke-Csgv -ClassPath $dest -MainClass $name -Env @{
        CSG_CSIT = '1'; CSG_CSIT_STATS = '1'
    }
    if ($def.ExitCode -ne 0) {
        Write-Fail $name '默认阈值运行失败' $def.StdErr
        continue
    }
    if ((Get-Normalized $def.StdOut) -ne (Get-Normalized $off.StdOut)) {
        Write-Fail $name '默认阈值输出与解释器不一致' ("want:`n" + $off.StdOut + "`ngot:`n" + $def.StdOut)
        continue
    }
    $sd = Get-CsitStat $def.StdErr
    if (-not $sd -or $sd.Compiled -lt 1 -or $sd.Enters -lt 1) {
        Write-Fail $name '默认阈值未触发 CSIT 编译/进入' $def.StdErr
        continue
    }

    # 阈值 1：首次进入即编译，放大机器码生成覆盖面
    $thr = Invoke-Csgv -ClassPath $dest -MainClass $name -Env @{
        CSG_CSIT = '1'; CSG_CSIT_THRESHOLD = '1'; CSG_CSIT_STATS = '1'
    }
    if ($thr.ExitCode -ne 0) {
        Write-Fail $name '阈值 1 运行失败' $thr.StdErr
        continue
    }
    if ((Get-Normalized $thr.StdOut) -ne (Get-Normalized $off.StdOut)) {
        Write-Fail $name '阈值 1 输出与解释器不一致' ("want:`n" + $off.StdOut + "`ngot:`n" + $thr.StdOut)
        continue
    }
    $st = Get-CsitStat $thr.StdErr
    if (-not $st -or $st.Compiled -lt 1 -or $st.Enters -lt 1) {
        Write-Fail $name '阈值 1 未触发 CSIT 编译/进入' $thr.StdErr
        continue
    }
    Write-Ok $name ("输出一致；默认 compiled={0} enters={1}；阈值1 compiled={2} deopts={3}" -f `
                   $sd.Compiled, $sd.Enters, $st.Compiled, $st.Deopts)
}

Write-Output "`n— 开关与禁用条件 —"
$arithDir = Join-Path $WorkDir 'ArithOps'
if (Test-Path -LiteralPath $arithDir) {
    $offStat = Invoke-Csgv -ClassPath $arithDir -MainClass 'ArithOps' -Env @{
        CSG_CSIT = '0'; CSG_CSIT_STATS = '1'; CSG_CSIT_THRESHOLD = '1'
    }
    $os = Get-CsitStat $offStat.StdErr
    if ($offStat.ExitCode -eq 0 -and $os -and $os.Compiled -eq 0 -and $os.Enters -eq 0) {
        Write-Ok 'CSG_CSIT=0' '关闭后不编译、不进入 JIT'
    }
    else {
        Write-Fail 'CSG_CSIT=0' '关闭开关后仍有编译/进入' $offStat.StdErr
    }

    $prof = Invoke-Csgv -ClassPath $arithDir -MainClass 'ArithOps' -Env @{
        CSG_CSIT = '1'; CSG_CSIT_THRESHOLD = '1'; CSG_CSIT_STATS = '1'; CSG_PROF = '1'
    }
    $ps = Get-CsitStat $prof.StdErr
    if ($prof.ExitCode -eq 0 -and $ps -and $ps.Compiled -eq 0 -and $ps.Enters -eq 0) {
        Write-Ok 'CSG_PROF=1' '慢速钩子开启时自动禁用 CSIT'
    }
    else {
        Write-Fail 'CSG_PROF=1' '性能统计模式下仍进入 CSIT' $prof.StdErr
    }
}
else {
    Write-Skip 'CSG_CSIT=0' 'ArithOps 未编译'
    Write-Skip 'CSG_PROF=1' 'ArithOps 未编译'
}

Write-Output "`n— 热循环基准 —"
$benchSrc = Join-Path $SrcDir 'Bench.java'
$benchDir = Join-Path $WorkDir 'Bench'
New-Item -ItemType Directory -Path $benchDir -Force | Out-Null
$bjc = & $javac.Source -encoding UTF-8 -d $benchDir $benchSrc 2>&1
if ($LASTEXITCODE -ne 0) {
    Write-Fail 'Bench' 'javac 编译失败' ($bjc -join "`n")
}
else {
    $bOff = Invoke-Csgv -ClassPath $benchDir -MainClass 'Bench' -Env @{ CSG_CSIT = '0' }
    $bOn  = Invoke-Csgv -ClassPath $benchDir -MainClass 'Bench' -Env @{
        CSG_CSIT = '1'; CSG_CSIT_STATS = '1'
    }
    $bs = Get-CsitStat $bOn.StdErr
    if ($bOff.ExitCode -ne 0 -or $bOn.ExitCode -ne 0) {
        Write-Fail 'Bench' '运行失败' ($bOff.StdErr + $bOn.StdErr)
    }
    elseif ((Get-Normalized $bOff.StdOut) -ne (Get-Normalized $bOn.StdOut)) {
        Write-Fail 'Bench' 'JIT 输出与解释器不一致' ("want=" + $bOff.StdOut + "got=" + $bOn.StdOut)
    }
    elseif (-not $bs -or $bs.Compiled -lt 1 -or $bs.Enters -lt 1) {
        Write-Fail 'Bench' '热循环未进入 CSIT' $bOn.StdErr
    }
    else {
        $speed = if ($bOn.Ms -gt 0) { [math]::Round($bOff.Ms / $bOn.Ms, 2) } else { 0 }
        if ($speed -lt 1.0) {
            Write-Fail 'Bench' ("CSIT 未取得加速：解释器 {0}ms，CSIT {1}ms" -f $bOff.Ms, $bOn.Ms)
        }
        else {
            Write-Ok 'Bench' ("输出一致；解释器 {0}ms，CSIT {1}ms，加速 {2}x（compiled={3} enters={4}）" -f `
                              $bOff.Ms, $bOn.Ms, $speed, $bs.Compiled, $bs.Enters)
        }
    }
}

Write-Output ("`n通过 {0} 个，失败 {1} 个，跳过 {2} 个" -f $script:Pass, $script:Fail, $script:Skip)
if ($script:Fail -gt 0) { exit 1 }
exit 0