param(
    [ValidateSet('R1', 'R2', 'R3')]
    [string]$Level = 'R1'
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
Set-Location $root

$javaHome = 'C:\Program Files\Amazon Corretto\jdk17.0.20_10'
$javac = Join-Path $javaHome 'bin\javac.exe'
$java = Join-Path $javaHome 'bin\java.exe'
if (!(Test-Path $javac)) {
    $javac = (Get-Command javac).Source
    $java = (Get-Command java).Source
}

$configs = @{
    R1 = @{
        Sample = 'r1-minimal'
        Main = 'demo.R1Application'
        Log = 'p5-r1.log'
        Checks = @(
            'Spring Boot',
            'Started R1Application',
            'R1_OK hello-r1 Marker'
        )
    }
    R3 = @{
        Sample = 'r3-web'
        Main = 'demo.R3Application'
        Log = 'p5-r3.log'
        Checks = @(
            'Started R3Application',
            'R3_OK hello-r3'
        )
    }
    R2 = @{
        Sample = 'r2-boot'
        Main = 'demo.R2Application'
        Log = 'p5-r2.log'
        Checks = @(
            'Spring Boot',
            'Started R2Application',
            'R2_EVENT ready r2-demo:7',
            'R2_OK name=r2-demo count=7 mode=FAST bean=feature-on event=r2-demo:7'
        )
    }
}
$cfg = $configs[$Level]
$sample = $cfg.Sample
$mainClass = $cfg.Main

$srcDir = Join-Path $root "examples\$sample\src\main\java"
$resDir = Join-Path $root "examples\$sample\src\main\resources"
$classesDir = Join-Path $root "build\p5\$sample\classes"
$reportsDir = Join-Path $root 'build\reports'
$logPath = Join-Path $reportsDir $cfg.Log
New-Item -ItemType Directory -Force $classesDir, $reportsDir | Out-Null
Get-ChildItem $classesDir -ErrorAction SilentlyContinue | Remove-Item -Recurse -Force

$sources = @(Get-ChildItem -Recurse -File $srcDir -Filter '*.java' | Sort-Object FullName | ForEach-Object { $_.FullName })
if ($sources.Count -eq 0) { throw "no $Level sources under $srcDir" }

$bootJars = @(Get-ChildItem (Join-Path $root 'build\springboot\jars') -Filter '*.jar' | Sort-Object Name | ForEach-Object { $_.FullName })
$depJars = @(Get-ChildItem (Join-Path $root 'build\deps\jars') -Filter '*.jar' | Sort-Object Name | ForEach-Object { $_.FullName })
$cp = (@($classesDir) + $bootJars + $depJars) -join ';'

$javacArgs = @('-parameters', '-encoding', 'UTF-8', '-d', $classesDir, '-cp', $cp) + $sources
& $javac @javacArgs
if ($LASTEXITCODE -ne 0) { throw "$Level javac failed" }

if (Test-Path $resDir) {
    Copy-Item -Path (Join-Path $resDir '*') -Destination $classesDir -Recurse -Force
}

$ErrorActionPreference = 'Continue'
if ($Level -eq 'R3') {
    $proc = Start-Process -FilePath $java -ArgumentList @('-Dfile.encoding=UTF-8','-cp',$cp,$mainClass) -RedirectStandardOutput ($logPath + '.out') -RedirectStandardError ($logPath + '.err') -PassThru -WindowStyle Hidden
    $ok = $false
    try { for ($i=0; $i -lt 60; $i++) { Start-Sleep -Milliseconds 500; try { $resp = Invoke-WebRequest -UseBasicParsing -Uri 'http://127.0.0.1:8080/hello' -TimeoutSec 2; if ($resp.Content -match 'R3_OK hello-r3') { $ok = $true; break } } catch {} } } catch {}
    if (-not $proc.HasExited) { $proc.Kill() }
    $text = ((Get-Content -Raw -ErrorAction SilentlyContinue ($logPath + '.out')) + "`n" + (Get-Content -Raw -ErrorAction SilentlyContinue ($logPath + '.err'))) -replace "`r`n", "`n"
    Set-Content -Path $logPath -Value $text -Encoding UTF8
    $exit = if ($ok) { 0 } else { 1 }
} else {
& $java '-Dfile.encoding=UTF-8' '-Dorg.apache.logging.log4j.level=INFO' -cp $cp $mainClass 2>&1 | Tee-Object -FilePath $logPath
$exit = $LASTEXITCODE
}
$ErrorActionPreference = 'Stop'
$text = Get-Content -Raw -Encoding UTF8 $logPath
$banner = $text -match 'Spring Boot'
$started = $text -match ("Started " + ($mainClass.Split('.')[-1]))
$checksOk = $true
$missing = @()
foreach ($c in $cfg.Checks) {
    if ($text -notmatch [regex]::Escape($c)) {
        $checksOk = $false
        $missing += $c
    }
}
$pass = ($exit -eq 0 -and $banner -and $started -and $checksOk)
"P5 $Level $(if ($pass) {'PASS'} else {'FAIL'}) exit=$exit banner=$banner started=$started checks=$checksOk log=$logPath"
if (-not $pass) {
    if ($missing.Count -gt 0) { "missing checks: " + ($missing -join ' | ') }
    exit 1
}