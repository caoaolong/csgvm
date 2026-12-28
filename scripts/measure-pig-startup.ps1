param(
    [Parameter(Mandatory=$true)][ValidateSet('java','csgv')][string]$Kind,
    [int]$RunId = 1,
    [int]$TimeoutSec = 180,
    [switch]$CsitOff,
    [switch]$LegacyNio,
    [switch]$CsitStats,
    [switch]$CallStats,
    [int]$CsitStatsMs = 5000,
    [switch]$ProfPc,
    [int]$PcSnapMs = 10000,
    [switch]$Prof,
    [switch]$NoKillAfter,
    [switch]$SkipDbCheck,
    [string]$ResultFile
)

# Stage-0 startup measurement for pig4cloud (Java vs csgv / CSIT).
# Emits one compact JSON object and optionally appends it to -ResultFile.
# wallMs excludes the ~100ms Start-Process call so it stays comparable with earlier runs;
# totalMs = spawnCallMs + wallMs is the end-to-end figure.
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
Set-Location $root

function Stop-PigProcesses {
    Get-Process csgv, java -ErrorAction SilentlyContinue | ForEach-Object {
        try {
            $cmd = (Get-CimInstance Win32_Process -Filter "ProcessId=$($_.Id)" -ErrorAction SilentlyContinue).CommandLine
            if ($cmd -and ($cmd -match 'PigBootApplication|pig-boot\.jar')) {
                & taskkill /PID $_.Id /T /F *> $null
            }
        } catch {}
    }
}

function Wait-PortFree([int]$Port, [int]$Tries) {
    for ($i = 0; $i -lt $Tries; $i++) {
        $listener = $null
        try { $listener = Get-NetTCPConnection -State Listen -LocalPort $Port -ErrorAction SilentlyContinue } catch {}
        if (-not $listener) { return $true }
        Start-Sleep -Milliseconds 100
    }
    return $false
}

function Test-PortListening([int]$Port) {
    try {
        return [bool](Get-NetTCPConnection -State Listen -LocalPort $Port -ErrorAction SilentlyContinue)
    } catch { return $false }
}

function Read-Tail([string]$Path, [ref]$Offset) {
    if (-not (Test-Path -LiteralPath $Path)) { return '' }
    try {
        $fs = [System.IO.File]::Open($Path, 'Open', 'Read', 'ReadWrite')
        try {
            $len = $fs.Length
            if ($len -lt $Offset.Value) { $Offset.Value = 0 }
            if ($len -eq $Offset.Value) { return '' }
            [void]$fs.Seek($Offset.Value, 'Begin')
            $count = [int]($len - $Offset.Value)
            $buf = New-Object byte[] $count
            $read = $fs.Read($buf, 0, $count)
            $Offset.Value = $Offset.Value + $read
            if ($read -le 0) { return '' }
            return [System.Text.Encoding]::UTF8.GetString($buf, 0, $read)
        } finally { $fs.Dispose() }
    } catch { return '' }
}

function Get-LastCsitLine([string]$Path) {
    if (-not (Test-Path -LiteralPath $Path)) { return $null }
    try {
        $lines = @(Get-Content -LiteralPath $Path -ErrorAction SilentlyContinue | Where-Object { $_ -and $_.StartsWith('[csit]') })
        if ($lines.Count -gt 0) { return $lines[-1] }
    } catch {}
    return $null
}

if (-not $SkipDbCheck) {
    $dbWait = [System.Diagnostics.Stopwatch]::StartNew()
    $dbOk = $false
    while ($dbWait.ElapsedMilliseconds -lt 2000) {
        try {
            $tcp = New-Object System.Net.Sockets.TcpClient
            try {
                $ar = $tcp.BeginConnect('192.168.10.92', 3306, $null, $null)
                if ($ar.AsyncWaitHandle.WaitOne(500) -and $tcp.Connected) { $dbOk = $true }
            } finally { $tcp.Close() }
        } catch {}
        if ($dbOk) { break }
    }
    if (-not $dbOk) {
        throw 'MySQL 192.168.10.92:3306 is not reachable. Start DB first (or pass -SkipDbCheck).'
    }
}

Stop-PigProcesses
if (-not (Wait-PortFree 9999 150)) {
    throw 'Port 9999 is still occupied before start.'
}

Get-ChildItem Env: | Where-Object { $_.Name -like 'CSG_*' } | ForEach-Object {
    Remove-Item "Env:$($_.Name)" -ErrorAction SilentlyContinue
}

$tmpDir = Join-Path $root 'build\tmp'
New-Item -ItemType Directory -Force $tmpDir | Out-Null
$outFile = Join-Path $tmpDir "bench-$Kind-$RunId.out"
$errFile = Join-Path $tmpDir "bench-$Kind-$RunId.err"
$csitFile = Join-Path $tmpDir "csit-$Kind-$RunId.log"
$pcProfOut = Join-Path $tmpDir "pcprof-$Kind-$RunId.txt"
Remove-Item -LiteralPath $outFile, $errFile, $csitFile, $pcProfOut -Force -ErrorAction SilentlyContinue
Remove-Item -LiteralPath "$pcProfOut.tmp" -Force -ErrorAction SilentlyContinue
$logFile = Join-Path $root 'logs\pig-boot\debug.log'
$startLogLen = if (Test-Path $logFile) { (Get-Item $logFile).Length } else { 0 }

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
if ($CsitOff) { $env:CSG_CSIT = '0' } else { $env:CSG_CSIT = $null }

if ($Kind -eq 'java') {
    $file = Join-Path $jdk17 'bin\java.exe'
    $resDirFs = (Join-Path $root 'build\pig-csgc\runtime-resources') -replace '\\', '/'
    $argList = @(
        '-jar', (Join-Path $root 'java\pig\pig-boot\target\pig-boot.jar'),
        "--spring.config.additional-location=file:$resDirFs/"
    )
} else {
    if ($CsitStats) {
        $env:CSG_CSIT_STATS = '1'
        $env:CSG_CSIT_STATS_MS = "$CsitStatsMs"
        $env:CSG_CSIT_STATS_OUT = $csitFile
    }
    if ($CallStats) {
        $env:CSG_CSIT_CALLSTATS = '1'
    }
    if ($ProfPc) {
        $env:CSG_PROF_PC = '1'
        $env:CSG_PROF_PC_OUT = $pcProfOut
        $env:CSG_PROF_PC_SNAP_MS = "$PcSnapMs"
    }
    if ($Prof) {
        $env:CSG_PROF = '1'
        $env:CSG_WATCHDOG = '1'
    }
    $W = Join-Path $root 'build\pig-csgc'
    $J = Join-Path $root 'java\pig'
    $cp = @("$W\patch-classes\jcl", "$W\runtime-resources")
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
    $file = Join-Path $root 'build\csgv.exe'
    $argList = "-cp `"$cpText`" com.pig4cloud.pig.PigBootApplication"
}

$swSpawn = [System.Diagnostics.Stopwatch]::StartNew()
$p = Start-Process -FilePath $file -ArgumentList $argList -WorkingDirectory $root `
    -RedirectStandardOutput $outFile -RedirectStandardError $errFile `
    -PassThru -WindowStyle Hidden
$swSpawn.Stop()
$spawnMs = $swSpawn.Elapsed.TotalMilliseconds
$total = [System.Diagnostics.Stopwatch]::StartNew()

$started = $false
$wallMs = $null
$startedName = $null
$springIn = $null
$springProcess = $null
$failure = $null
$milestones = [ordered]@{}
$profMarks = New-Object System.Collections.ArrayList
$seenProfMarks = @{}
$offLog = $startLogLen
$offOut = 0
$offErr = 0
$carry = ''

while ($total.Elapsed.TotalSeconds -lt $TimeoutSec) {
    if ($p.HasExited) {
        $failure = "process exited early with code $($p.ExitCode)"
        break
    }
    $chunk = ''
    $chunk += Read-Tail $logFile ([ref]$offLog)
    $chunk += Read-Tail $outFile ([ref]$offOut)
    $chunk += Read-Tail $errFile ([ref]$offErr)
    if ($chunk.Length -eq 0) {
        Start-Sleep -Milliseconds 50
        continue
    }
    $elapsedMs = $total.Elapsed.TotalMilliseconds
    $probe = $carry + $chunk

    if (-not $milestones.Contains('springStartingMs') -and $probe -match 'Starting (PigBootApplication|Application) using Java') {
        $milestones['springStartingMs'] = [math]::Round($elapsedMs, 0)
    }
    if (-not $milestones.Contains('tomcatInitializedMs') -and $probe -match 'Tomcat initialized with port') {
        $milestones['tomcatInitializedMs'] = [math]::Round($elapsedMs, 0)
    }
    if (-not $milestones.Contains('tomcatStartedMs') -and $probe -match 'Tomcat started on port') {
        $milestones['tomcatStartedMs'] = [math]::Round($elapsedMs, 0)
    }
    foreach ($pm in [regex]::Matches($probe, '\[prof\] mark t=([0-9.]+)s\s+(\S+)')) {
        $key = "$($pm.Groups[1].Value)s:$($pm.Groups[2].Value)"
        if (-not $seenProfMarks.ContainsKey($key)) {
            $seenProfMarks[$key] = $true
            [void]$profMarks.Add([ordered]@{ tSec = [double]$pm.Groups[1].Value; label = $pm.Groups[2].Value })
        }
    }

    $m = [regex]::Match($probe, 'Started (PigBootApplication|Application) in ([0-9.]+) seconds(?: \(process running for ([0-9.]+)\))?')
    if ($m.Success) {
        $wallMs = $elapsedMs
        $milestones['startedMs'] = [math]::Round($elapsedMs, 0)
        $startedName = $m.Groups[1].Value
        $springIn = [double]$m.Groups[2].Value
        $springProcess = if ($m.Groups[3].Success) { [double]$m.Groups[3].Value } else { $null }
        $started = $true
        break
    }

    $carry = if ($probe.Length -gt 1024) { $probe.Substring($probe.Length - 1024) } else { $probe }
    Start-Sleep -Milliseconds 50
}

if (-not $started -and -not $failure) {
    $failure = "timeout after $TimeoutSec seconds"
}

$portListening = if ($started) { Test-PortListening 9999 } else { $null }
$csitLineBeforeKill = if ($Kind -eq 'csgv' -and $CsitStats) { Get-LastCsitLine $csitFile } else { $null }

if (-not $NoKillAfter) {
    try { & taskkill /PID $p.Id /T /F *> $null } catch {}
    [void](Wait-PortFree 9999 150)
}

$csitLine = if ($Kind -eq 'csgv' -and $CsitStats) {
    $after = Get-LastCsitLine $csitFile
    if ($after) { $after } else { $csitLineBeforeKill }
} else { $null }

$pcProfHeader = $null
if ($Kind -eq 'csgv' -and $ProfPc -and (Test-Path -LiteralPath $pcProfOut)) {
    try {
        $first = Get-Content -LiteralPath $pcProfOut -TotalCount 1 -ErrorAction SilentlyContinue
        if ($first) { $pcProfHeader = $first }
    } catch {}
}

$errTail = $null
if ($failure -and (Test-Path -LiteralPath $errFile)) {
    try {
        $raw = [System.IO.File]::ReadAllText($errFile)
        if ($raw.Length -gt 2000) { $raw = $raw.Substring($raw.Length - 2000) }
        $errTail = $raw
    } catch {}
}

$result = [ordered]@{
    kind = $Kind
    run = $RunId
    csit = if ($Kind -eq 'java') { 'java' } elseif ($CsitOff) { 'off' } else { 'default' }
    switches = [ordered]@{
        csitOff = [bool]$CsitOff
        legacyNio = [bool]$LegacyNio
        csitStats = [bool]$CsitStats
        profPc = [bool]$ProfPc
        prof = [bool]$Prof
    }
    started = $started
    startedName = $startedName
    wallMs = if ($wallMs) { [math]::Round($wallMs, 0) } else { $null }
    totalMs = if ($wallMs) { [math]::Round($wallMs + $spawnMs, 0) } else { $null }
    springInSec = $springIn
    springProcessSec = $springProcess
    spawnCallMs = [math]::Round($spawnMs, 1)
    milestones = $milestones
    portListeningWhenStarted = $portListening
    leftRunning = [bool]$NoKillAfter
    profMarks = if ($profMarks.Count -gt 0) { $profMarks } else { $null }
    csitStatsLast = $csitLine
    pcProfHeader = $pcProfHeader
    pid = $p.Id
    failure = $failure
    errTail = $errTail
    files = [ordered]@{
        out = $outFile
        err = $errFile
        csitStats = if ($Kind -eq 'csgv' -and $CsitStats) { $csitFile } else { $null }
        pcProf = if ($Kind -eq 'csgv' -and $ProfPc) { $pcProfOut } else { $null }
    }
}

Get-ChildItem Env: | Where-Object { $_.Name -like 'CSG_*' } | ForEach-Object {
    Remove-Item "Env:$($_.Name)" -ErrorAction SilentlyContinue
}

$json = $result | ConvertTo-Json -Depth 6 -Compress
if ($ResultFile) {
    $rfDir = Split-Path -Parent $ResultFile
    if ($rfDir -and -not (Test-Path -LiteralPath $rfDir)) { New-Item -ItemType Directory -Force $rfDir | Out-Null }
    Add-Content -LiteralPath $ResultFile -Value $json -Encoding UTF8
}
Write-Output $json