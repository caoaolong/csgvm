param(
    [ValidateSet('Plain', 'R1', 'R2', 'R3', 'all')]
    [string]$Level = 'all',
    [switch]$Trace
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$root = [IO.Path]::GetFullPath($root)
Set-Location $root

$configs = @{
    Plain = @{
        Jar = 'build\p5\plain-hello.jar'
        Log = 'build\reports\csgv-jar-plain.log'
        Checks = @('PLAIN_OK hello-jar')
    }
    R1 = @{
        Jar = 'build\p5\r1-minimal\r1-minimal.jar'
        Log = 'build\reports\csgv-jar-r1.log'
        Checks = @('R1_OK hello-r1 Marker')
    }
    R2 = @{
        Jar = 'build\p5\r2-boot\r2-boot.jar'
        Log = 'build\reports\csgv-jar-r2.log'
        Checks = @(
            'Started R2Application',
            'R2_EVENT ready r2-demo:7',
            'R2_OK name=r2-demo count=7 mode=FAST bean=feature-on event=r2-demo:7'
        )
    }
    R3 = @{
        Jar = 'build\p5\r3-web\r3-web.jar'
        Log = 'build\reports\csgv-jar-r3.log'
        Checks = @('Tomcat started on port', '[r3-stage] startup pipeline=native-connector', '[nio-stage] server-bind port=', 'R3_OK hello-r3')
    }
}

$levels = if ($Level -eq 'all') { @('Plain', 'R1', 'R2', 'R3') } else { @($Level) }

# 夹具不存在时自动生成，保证探针可单独复现。
$missingFixture = $false
foreach ($lvl in $levels) {
    if (-not (Test-Path -LiteralPath (Join-Path $root $configs[$lvl].Jar))) { $missingFixture = $true }
}
if ($missingFixture) {
    & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $root 'scripts\package-boot-jar.ps1') -Level 'all' | Out-Null
    if ($LASTEXITCODE -ne 0) { throw 'package-boot-jar.ps1 failed' }
}

$csgv = Join-Path $root 'build\csgv.exe'
if (-not (Test-Path -LiteralPath $csgv)) { throw "missing csgv: $csgv (run make first)" }

New-Item -ItemType Directory -Force (Join-Path $root 'build\tmp'), (Join-Path $root 'build\reports') | Out-Null

$failedLevels = @()

foreach ($lvl in $levels) {
    $cfg = $configs[$lvl]
    $jarPath = Join-Path $root $cfg.Jar
    $logPath = Join-Path $root $cfg.Log
    $outFile = Join-Path $root ("build\tmp\csgv-jar-$($lvl.ToLower()).out")
    $errFile = Join-Path $root ("build\tmp\csgv-jar-$($lvl.ToLower()).err")
    Remove-Item -LiteralPath $outFile, $errFile -ErrorAction SilentlyContinue

    $argsList = @()
    if ($Trace) { $argsList += '--trace' }
    $argsList += @('-jar', $jarPath)

    $ErrorActionPreference = 'Continue'
    if ($lvl -eq 'R3') {
        # R3 验收强制走真实 Tomcat NIO 链路（legacy 过渡路径不再作为默认验收目标）
        $oldLegacy = $env:CSG_R3_LEGACY
        $env:CSG_R3_LEGACY = '0'
        $proc = Start-Process -FilePath $csgv -ArgumentList $argsList `
            -RedirectStandardOutput $outFile -RedirectStandardError $errFile `
            -PassThru -WindowStyle Hidden
        $webOk = $false
        $tomcatOk = $false
        $deadline = (Get-Date).AddSeconds(240)
        while ((Get-Date) -lt $deadline -and -not $proc.HasExited -and -not $webOk) {
            Start-Sleep -Milliseconds 500
            $t = if (Test-Path -LiteralPath $outFile) { Get-Content -Raw -LiteralPath $outFile -ErrorAction SilentlyContinue } else { '' }
            $e = if (Test-Path -LiteralPath $errFile) { Get-Content -Raw -LiteralPath $errFile -ErrorAction SilentlyContinue } else { '' }
            if ($t -match 'Tomcat started on port') { $tomcatOk = $true }
            if ($tomcatOk -and $e -match '\[nio-stage\] server-bind port=') {
                $client = $null
                try {
                    $client = [System.Net.Sockets.TcpClient]::new()
                    $client.Connect('127.0.0.1', 8080)
                    $stream = $client.GetStream()
                    $stream.ReadTimeout = 15000
                    $req = [Text.Encoding]::ASCII.GetBytes("GET /hello HTTP/1.1`r`nHost: 127.0.0.1`r`nConnection: close`r`n`r`n")
                    $stream.Write($req, 0, $req.Length)
                    $buf = New-Object byte[] 4096
                    $ms = [IO.MemoryStream]::new()
                    try {
                        while (($n = $stream.Read($buf, 0, $buf.Length)) -gt 0) { $ms.Write($buf, 0, $n) }
                    } catch {}
                    $respText = [Text.Encoding]::UTF8.GetString($ms.ToArray())
                    if ($respText -match 'R3_OK hello-r3') { $webOk = $true }
                } catch {} finally {
                    if ($client) { $client.Close() }
                }
            }
        }
        if (-not $proc.HasExited) {
            $proc.Kill()
            try { $proc.WaitForExit(3000) | Out-Null } catch {}
        }
        Start-Sleep -Milliseconds 300
        if ($null -eq $oldLegacy) { Remove-Item Env:\CSG_R3_LEGACY -ErrorAction SilentlyContinue }
        else { $env:CSG_R3_LEGACY = $oldLegacy }
        $proc.Refresh()
        $exit = if ($webOk) { 0 } elseif ($proc.HasExited -and $null -ne $proc.ExitCode) { [int]$proc.ExitCode } else { 1 }
        $r3Ok = $webOk
    } else {
        $proc = Start-Process -FilePath $csgv -ArgumentList $argsList `
            -RedirectStandardOutput $outFile -RedirectStandardError $errFile `
            -PassThru -WindowStyle Hidden -Wait
        $exit = $proc.ExitCode
        if ($null -eq $exit) { $exit = 1 }
        $r3Ok = $true
    }
    $ErrorActionPreference = 'Stop'

    $o = Get-Content -Raw -LiteralPath $outFile -ErrorAction SilentlyContinue
    $e = Get-Content -Raw -LiteralPath $errFile -ErrorAction SilentlyContinue
    $text = (($o + "`n" + $e) -replace "`r`n", "`n")
    if ($lvl -eq 'R3' -and $webOk) {
        $text += "`nR3_OK hello-r3"
    }
    Set-Content -LiteralPath $logPath -Value $text -Encoding UTF8

    $missing = @($cfg.Checks | Where-Object { $text -notmatch [regex]::Escape($_) })
    $passed = ($exit -eq 0 -and $missing.Count -eq 0 -and ($lvl -ne 'R3' -or $r3Ok))
    $status = if ($passed) { 'PASS' } else { 'FAIL' }
    "csgv jar $lvl $status exit=$exit log=$($cfg.Log)"
    if ($missing.Count -gt 0) {
        'missing checks: ' + ($missing -join ' | ')
    }
    if (-not $passed) {
        $failedLevels += $lvl
        $firstErr = @($text -split "`n" | Where-Object { $_.Trim() } | Select-Object -First 2)
        if ($firstErr.Count -gt 0) { 'output: ' + ($firstErr -join ' / ') }
    }
}

if ($failedLevels.Count -gt 0) {
    'failed levels: ' + ($failedLevels -join ', ')
    exit 1
}
exit 0