param(
    [int]$RunId = 123,
    [switch]$LegacyNio,
    [switch]$Prof,
    [switch]$ProfPc,
    [switch]$CsitStats,
    [int]$CsitStatsMs = 5000,
    [int]$PcSnapMs = 10000,
    [switch]$DebugTrace,
    [switch]$StopExisting = $true
)

$ErrorActionPreference = 'Continue'
$root = Split-Path -Parent $PSScriptRoot
Set-Location $root

if ($StopExisting) {
    Get-Process csgv -ErrorAction SilentlyContinue | ForEach-Object {
        Write-Host "Stopping existing csgv PID=$($_.Id)"
        Stop-Process -Id $_.Id -Force -ErrorAction SilentlyContinue
    }
}

$dbOk = $false
try {
    $tcp = New-Object System.Net.Sockets.TcpClient
    try {
        $ar = $tcp.BeginConnect('192.168.10.92', 3306, $null, $null)
        if ($ar.AsyncWaitHandle.WaitOne(1000) -and $tcp.Connected) { $dbOk = $true }
    } finally { $tcp.Close() }
} catch {}
if (-not $dbOk) { throw "MySQL 192.168.10.92:3306 is not reachable. Start DB before running pig." }

Get-ChildItem Env: | Where-Object { $_.Name -like 'CSG_*' } | ForEach-Object {
    Remove-Item "Env:$($_.Name)" -ErrorAction SilentlyContinue
}

$jdk17 = if ($env:CSG_JDK17 -and (Test-Path (Join-Path $env:CSG_JDK17 'bin\java.exe'))) {
    $env:CSG_JDK17
} elseif (Test-Path 'C:\Program Files\Amazon Corretto\jdk17.0.20_10\bin\java.exe') {
    'C:\Program Files\Amazon Corretto\jdk17.0.20_10'
} elseif (Test-Path 'D:\Amazon Corretto\jdk17.0.20_10\bin\java.exe') {
    'D:\Amazon Corretto\jdk17.0.20_10'
} else { throw 'JDK17 not found: set CSG_JDK17' }
$env:CSG_JDK17 = $jdk17
$env:JAVA_HOME = $jdk17
$env:CSG_R3_LEGACY = if ($LegacyNio) { '1' } else { '0' }
if ($Prof) {
    $env:CSG_PROF = '1'
    $env:CSG_WATCHDOG = '1'
}
if ($ProfPc) {
    # PC-only 采样：新 profiler 不要求 CSG_PROF=1；设置后也会自动关闭计数钩子。
    $env:CSG_PROF_PC = '1'
    $env:CSG_PROF_PC_OUT = "build\tmp\pcprof_pig_$RunId.txt"
    $env:CSG_PROF_PC_SNAP_MS = "$PcSnapMs"
}
if ($CsitStats) {
    $env:CSG_CSIT_STATS = '1'
    $env:CSG_CSIT_STATS_MS = "$CsitStatsMs"
    $env:CSG_CSIT_STATS_OUT = "build\tmp\csit-run$RunId.log"
}
if ($DebugTrace) {
    $env:CSG_FATAL_FRAMES = '100'
    $env:CSG_EXC = '1'
    $env:CSG_EXEC_FAIL = '1'
    $env:CSG_WATCHDOG = '1'
    $env:CSG_DEBUG_REFRESH = '1'
    $env:CSG_DEBUG_CTX = '1'
    $env:CSG_DEBUG_EXIT = '1'
    $env:CSG_DEBUG_TOMCAT_EXC = '1'
}

$W = Join-Path $root 'build\pig-csgc'
$J = Join-Path $root 'java\pig'
$cp = @(
    "$W\patch-classes\jcl",
    "$W\runtime-resources"
)

$modules = @(
    'pig-common-core','pig-common-sentinel','pig-common-feign','pig-common-excel',
    'pig-upms-api','pig-common-log','pig-common-security','pig-common-data','pig-auth',
    'pig-common-swagger','pig-common-oss','pig-common-xss','pig-upms-biz',
    'pig-common-datasource','pig-codegen','pig-quartz','pig-boot'
)
foreach ($m in $modules) { $cp += "$W\mods\$m" }

$resources = @(
    'pig-common\pig-common-core','pig-common\pig-common-sentinel',
    'pig-common\pig-common-feign','pig-common\pig-common-excel',
    'pig-upms\pig-upms-api','pig-common\pig-common-log',
    'pig-common\pig-common-security','pig-common\pig-common-data',
    'pig-auth',
    'pig-common\pig-common-swagger','pig-common\pig-common-oss',
    'pig-common\pig-common-xss','pig-upms\pig-upms-biz',
    'pig-common\pig-common-datasource','pig-visual\pig-codegen',
    'pig-visual\pig-quartz'
)
foreach ($r in $resources) { $cp += "$J\$r\src\main\resources" }
$cp += "$W\thirdparty\*"
$cpText = $cp -join ';'

$tmpDir = Join-Path $root 'build\tmp'
New-Item -ItemType Directory -Force $tmpDir | Out-Null
$outFile = Join-Path $tmpDir "pig-run$RunId.out"
$errFile = Join-Path $tmpDir "pig-run$RunId.err"
$pidFile = Join-Path $tmpDir "pig-run$RunId.pid"
Remove-Item -LiteralPath $outFile, $errFile, $pidFile -Force -ErrorAction SilentlyContinue

$p = Start-Process -FilePath (Join-Path $root 'build\csgv.exe') `
    -ArgumentList "-cp `"$cpText`" com.pig4cloud.pig.PigBootApplication" `
    -WorkingDirectory $root `
    -RedirectStandardOutput $outFile `
    -RedirectStandardError $errFile `
    -PassThru -WindowStyle Hidden
$p.Id | Out-File -LiteralPath $pidFile -Encoding ascii
# 子进程已继承环境；清掉本会话里的 CSG_* 开关，避免影响之后在同一终端运行的测试/程序
Get-ChildItem Env: | Where-Object { $_.Name -like 'CSG_*' } | ForEach-Object {
    Remove-Item "Env:$($_.Name)" -ErrorAction SilentlyContinue
}
Write-Output "PIG_PID=$($p.Id) RUN=$RunId OUT=$outFile ERR=$errFile"
