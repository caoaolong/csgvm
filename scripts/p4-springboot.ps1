<#
    P4 Spring Boot 3.0.13 核心模块批编译复现与度量脚本。

    前置产物（均由 P0 脚本生成，不入库）：
        build/csgc.exe                  make 构建产物
        build/deps/cp/<module>.cp       外部编译依赖（scripts/p0-deps.ps1）
        build/deps/gradle/<module>.txt  模块间 project 依赖清单（可选）
        build/deps/jdk17-used/          裁剪 JDK17 平台视图（或显式传 -Platform jdk17/目录）

    用法：
        powershell -NoProfile -ExecutionPolicy Bypass -File scripts/p4-springboot.ps1
        powershell ... -File scripts/p4-springboot.ps1 -Module spring-boot
        powershell ... -File scripts/p4-springboot.ps1 -Platform 'C:\jdk17\jmods'
        make springboot

    产物：
        build/springboot/modules/<module>/classes   每模块编译输出（含资源）
        build/springboot/jars/<module>-3.0.13.jar   通过模块的 jar（可用 -NoPackage 关闭）
        build/springboot/classes                    所有已有模块输出合并目录
        build/reports/sb-p4.md                      P4 度量报告
        build/reports/sb-p4-failures.txt            逐条错误明细
        build/reports/p4-<module>.log               完整命令与编译输出日志
#>
[CmdletBinding()]
param(
    [string]$Root = '',
    [string]$Csgc = '',
    [Alias('Module')]
    [string[]]$Modules = @(),
    [string]$SpringBootDir = '',
    [string]$Platform = '',
    [string]$Version = '3.0.13',
    [string]$ExtraClasspath = '',
    [switch]$NoPackage,
    [switch]$Clean
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

if (-not $Root) { $Root = Split-Path -Parent $PSScriptRoot }
$Root = [IO.Path]::GetFullPath($Root)
if (-not $Csgc) { $Csgc = Join-Path $Root 'build\csgc.exe' }
if (-not (Test-Path -LiteralPath $Csgc -PathType Leaf)) {
    throw "missing csgc: $Csgc (run make first)"
}
if (-not $SpringBootDir) { $SpringBootDir = Join-Path $Root 'java\spring-boot-3.0.13' }
$SpringBootDir = [IO.Path]::GetFullPath($SpringBootDir)
if (-not (Test-Path -LiteralPath $SpringBootDir -PathType Container)) {
    throw "missing Spring Boot source dir: $SpringBootDir"
}
$sbRoot = Join-Path $SpringBootDir 'spring-boot-project'
if (-not (Test-Path -LiteralPath $sbRoot -PathType Container)) {
    throw "missing spring-boot-project under $SpringBootDir"
}

$moduleOrder = @(
    'spring-boot',
    'spring-boot-autoconfigure',
    'spring-boot-actuator',
    'spring-boot-actuator-autoconfigure'
)
if (-not $Modules -or $Modules.Count -eq 0) { $Modules = $moduleOrder }
$selected = New-Object System.Collections.Generic.List[string]
foreach ($m in $Modules) {
    $hit = $moduleOrder | Where-Object { $_ -ieq $m } | Select-Object -First 1
    if (-not $hit) {
        throw "unknown module '$m'; expected one of: $($moduleOrder -join ', ')"
    }
    if (-not $selected.Contains($hit)) { $selected.Add($hit) }
}
$selectedOrdered = @($moduleOrder | Where-Object { $selected.Contains($_) })

$depsDir = Join-Path $Root 'build\deps'
$cpDir = Join-Path $depsDir 'cp'
$gradleDir = Join-Path $depsDir 'gradle'
$reportsDir = Join-Path $Root 'build\reports'
$p4Out = Join-Path $Root 'build\springboot'
$modulesOut = Join-Path $p4Out 'modules'
$jarsOut = Join-Path $p4Out 'jars'
$mergedOut = Join-Path $p4Out 'classes'

function Remove-LongPath([string]$path) {
    if (-not (Test-Path -LiteralPath $path)) { return }
    try {
        Remove-Item -LiteralPath $path -Recurse -Force -ErrorAction Stop
    } catch {
        $full = [IO.Path]::GetFullPath($path)
        if ($full -notlike '\\?\*') { $full = '\\?\' + $full }
        [IO.Directory]::Delete($full, $true)
    }
}

if ($Clean -and (Test-Path -LiteralPath $p4Out)) {
    Remove-LongPath $p4Out
}
New-Item -ItemType Directory -Path $reportsDir,$modulesOut,$jarsOut -Force | Out-Null

if (-not $Platform) {
    $pruned = Join-Path $depsDir 'jdk17-used'
    if (Test-Path -LiteralPath $pruned -PathType Container) {
        $Platform = $pruned
    } elseif ($env:CSG_JDK17 -or $env:JAVA_HOME) {
        $Platform = 'jdk17'
    } else {
        throw "missing JDK17 platform view: $pruned; run scripts/p0-jdk-scan.py or pass -Platform"
    }
} elseif ($Platform -ne 'jdk17' -and $Platform -ne 'rt') {
    $cand = if ([IO.Path]::IsPathRooted($Platform)) { $Platform } else { Join-Path $Root $Platform }
    if (Test-Path -LiteralPath $cand -PathType Container) { $Platform = [IO.Path]::GetFullPath($cand) }
}
if ($Platform -notin @('jdk17', 'rt') -and -not (Test-Path -LiteralPath $Platform -PathType Container)) {
    throw "platform path does not exist: $Platform"
}

$utf8 = New-Object System.Text.UTF8Encoding($false)
$errLineRe = [regex]'^(?<file>.+):(?<line>\d+):(?<col>\d+):\s*(?<kind>error|warning):\s*(?<msg>.+)$'

function ConvertTo-QuotedArg([string]$value) {
    if ($value -match '[\s"]') { return '"' + ($value -replace '"', '\"') + '"' }
    return $value
}

function Invoke-Csgc {
    param(
        [Parameter(Mandatory)][string]$Exe,
        [Parameter(Mandatory)][string[]]$Arguments,
        [Parameter(Mandatory)][string]$WorkDir
    )
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $Exe
    $psi.Arguments = (($Arguments | ForEach-Object { ConvertTo-QuotedArg $_ }) -join ' ')
    $psi.WorkingDirectory = $WorkDir
    $psi.UseShellExecute = $false
    $psi.CreateNoWindow = $true
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $psi.StandardOutputEncoding = $utf8
    $psi.StandardErrorEncoding = $utf8
    $proc = [System.Diagnostics.Process]::Start($psi)
    $outTask = $proc.StandardOutput.ReadToEndAsync()
    $errTask = $proc.StandardError.ReadToEndAsync()
    $proc.WaitForExit()
    [pscustomobject]@{
        ExitCode = $proc.ExitCode
        StdOut   = $outTask.Result
        StdErr   = $errTask.Result
    }
}

function Get-ProjectDeps([string]$module) {
    $result = New-Object System.Collections.Generic.List[string]
    $gfile = Join-Path $gradleDir "$module.txt"
    if (Test-Path -LiteralPath $gfile -PathType Leaf) {
        foreach ($line in Get-Content -LiteralPath $gfile -Encoding UTF8) {
            if (-not $line.Trim()) { continue }
            $parts = $line -split "`t"
            if ($parts.Count -lt 3) { continue }
            $kind = $parts[0].TrimStart([char]0xFEFF)
            if ($kind -ne 'project') { continue }
            $path = $parts[2]
            foreach ($known in $moduleOrder) {
                if ($path -match "[\\/]$([regex]::Escape($known))[\\/]") {
                    if (-not $result.Contains($known)) { $result.Add($known) }
                    break
                }
            }
        }
        return @($result)
    }
    # 没有 Gradle 依赖清单时使用核心模块固定依赖图兜底。
    switch ($module) {
        'spring-boot' { return @() }
        'spring-boot-autoconfigure' { return @('spring-boot') }
        'spring-boot-actuator' { return @('spring-boot') }
        'spring-boot-actuator-autoconfigure' { return @('spring-boot-actuator', 'spring-boot-autoconfigure') }
    }
    return @()
}

function Read-ModuleClasspath([string]$module) {
    $cpFile = Join-Path $cpDir "$module.cp"
    if (-not (Test-Path -LiteralPath $cpFile -PathType Leaf)) {
        throw "missing $cpFile; run scripts/p0-deps.ps1 first"
    }
    $raw = [IO.File]::ReadAllText($cpFile, $utf8).Trim()
    $items = New-Object System.Collections.Generic.List[string]
    if ($raw) {
        foreach ($ln in ($raw -split "`r?`n")) {
            $t = $ln.Trim()
            if ($t) { $items.Add($t) }
        }
    }
    return @($items)
}

function Copy-ResourcesInto([string]$module, [string]$destDir) {
    $res = Join-Path $sbRoot "$module\src\main\resources"
    if (-not (Test-Path -LiteralPath $res -PathType Container)) { return 0 }
    New-Item -ItemType Directory -Path $destDir -Force | Out-Null
    $count = 0
    foreach ($item in Get-ChildItem -LiteralPath $res -Force) {
        Copy-Item -LiteralPath $item.FullName -Destination $destDir -Recurse -Force
        $count++
    }
    return $count
}

function Normalize-Message([string]$msg) {
    $n = [regex]::Replace($msg, "'[^']*'", "'<id>'")
    $n = [regex]::Replace($n, '\b\d+\b', '<n>')
    return $n
}

# Gradle 构建会把 src/main/javaTemplates 里的模板展开生成源码（如 SpringBootVersion.java）。
# csgc 的 --module 只接受单一源码根，因此有模板的模块先在 build 下合并出暂存源码树。
function Prepare-ModuleSources([string]$module, [string]$srcRoot) {
    $tplRoot = Join-Path $sbRoot "$module\src\main\javaTemplates"
    if (-not (Test-Path -LiteralPath $tplRoot -PathType Container)) { return $srcRoot }
    $stageRoot = Join-Path $p4Out "sources\$module"
    if (Test-Path -LiteralPath $stageRoot) { Remove-LongPath $stageRoot }
    New-Item -ItemType Directory -Path $stageRoot -Force | Out-Null
    Copy-Item -Path (Join-Path $srcRoot '*') -Destination $stageRoot -Recurse -Force
    foreach ($tpl in Get-ChildItem -LiteralPath $tplRoot -Recurse -File) {
        $rel = $tpl.FullName.Substring($tplRoot.Length).TrimStart('\', '/')
        $dest = Join-Path $stageRoot $rel
        $destDir = Split-Path -Parent $dest
        if (-not (Test-Path -LiteralPath $destDir -PathType Container)) {
            New-Item -ItemType Directory -Path $destDir -Force | Out-Null
        }
        $text = [IO.File]::ReadAllText($tpl.FullName, $utf8)
        $text = $text.Replace('${springBootVersion}', $Version)
        [IO.File]::WriteAllText($dest, $text, $utf8)
    }
    return $stageRoot
}

$results = New-Object System.Collections.Generic.List[object]
$allFailures = New-Object System.Collections.Generic.List[string]
$msgCounter = @{}

foreach ($module in $selectedOrdered) {
    $srcRoot = Join-Path $sbRoot "$module\src\main\java"
    if (-not (Test-Path -LiteralPath $srcRoot -PathType Container)) {
        throw "missing source dir for ${module}: $srcRoot"
    }
    $srcRoot = Prepare-ModuleSources $module $srcRoot
    $fileCount = @(Get-ChildItem -LiteralPath $srcRoot -Recurse -Filter *.java).Count
    $moduleDir = Join-Path $modulesOut $module
    $outClasses = Join-Path $moduleDir 'classes'
    $jarPath = Join-Path $jarsOut "$module-$Version.jar"
    $logPath = Join-Path $reportsDir "p4-$module.log"
    if (Test-Path -LiteralPath $outClasses) { Remove-LongPath $outClasses }
    if (Test-Path -LiteralPath $jarPath) { Remove-Item -LiteralPath $jarPath -Force }
    if (Test-Path -LiteralPath $logPath) { Remove-Item -LiteralPath $logPath -Force }

    $projectDeps = @(Get-ProjectDeps $module)
    $missingDeps = New-Object System.Collections.Generic.List[string]
    foreach ($dep in $projectDeps) {
        $depClasses = Join-Path $modulesOut "$dep\classes"
        if (-not (Test-Path -LiteralPath $depClasses -PathType Container)) {
            $missingDeps.Add($dep)
        }
    }

    $status = 'FAIL'
    $classes = 0
    $resources = 0
    $elapsed = 0.0
    $moduleFailures = New-Object System.Collections.Generic.List[string]
    $moduleErrors = New-Object System.Collections.Generic.List[object]
    $jarRel = ''
    $logLines = New-Object System.Collections.Generic.List[string]
    $logLines.Add("# module=$module")
    $logLines.Add("# src=$srcRoot")
    $logLines.Add("# out=$outClasses")
    $logLines.Add("# platform=$Platform")
    $logLines.Add("# projectDeps=$($projectDeps -join ',')")

    if ($missingDeps.Count -gt 0) {
        $status = 'BLOCKED'
        $reason = "missing dependency output: $($missingDeps -join ', ')"
        $allFailures.Add("$module`t<blocked>`t0`t0`t$reason")
        $logLines.Add("# skipped: $reason")
        [IO.File]::WriteAllText($logPath, ($logLines -join "`n") + "`n", $utf8)
        $results.Add([pscustomobject]@{
            Module = $module; Files = $fileCount; Status = $status; Classes = 0;
            Errors = 0; ErrorFiles = 0; Seconds = 0; Jar = '-'; Log = $logPath;
            FirstError = $reason
        })
        Write-Output ("P4 {0}: BLOCKED ({1})" -f $module, $reason)
        continue
    }

    $cpParts = New-Object System.Collections.Generic.List[string]
    foreach ($dep in $projectDeps) {
        $depClasses = Join-Path $modulesOut "$dep\classes"
        if (Test-Path -LiteralPath $depClasses -PathType Container) {
            $cpParts.Add($depClasses)
        }
    }
    foreach ($item in @(Read-ModuleClasspath $module)) {
        if ($item) { $cpParts.Add($item) }
    }
    if ($ExtraClasspath) {
        foreach ($item in ($ExtraClasspath -split ';')) {
            if ($item.Trim()) { $cpParts.Add($item.Trim()) }
        }
    }
    $cpString = ($cpParts | Select-Object -Unique) -join ';'

    $argList = New-Object System.Collections.Generic.List[string]
    $argList.Add('--platform'); $argList.Add($Platform)
    if ($cpString) {
        $argList.Add('-cp'); $argList.Add($cpString)
    }
    $argList.Add('--module'); $argList.Add($srcRoot)
    $argList.Add('-d'); $argList.Add($outClasses)
    $argList.Add('--parameters')

    $logLines.Add("# cp=$cpString")
    $quotedCmd = @($argList | ForEach-Object { ConvertTo-QuotedArg $_ })
    $logLines.Add("# cmd=`"$Csgc`" $($quotedCmd -join ' ')")

    $sw = [System.Diagnostics.Stopwatch]::StartNew()
    $run = Invoke-Csgc -Exe $Csgc -Arguments @($argList) -WorkDir $Root
    $sw.Stop()
    $elapsed = [math]::Round($sw.Elapsed.TotalSeconds, 1)

    $logLines.Add("# exit=$($run.ExitCode) seconds=$elapsed")
    foreach ($ln in ($run.StdOut -split "`r?`n")) { if ($ln -ne '') { $logLines.Add($ln) } }
    foreach ($ln in ($run.StdErr -split "`r?`n")) { if ($ln -ne '') { $logLines.Add($ln) } }
    [IO.File]::WriteAllText($logPath, ($logLines -join "`n") + "`n", $utf8)

    $diags = New-Object System.Collections.Generic.List[object]
    foreach ($ln in ($run.StdErr -split "`r?`n")) {
        $mm = $errLineRe.Match($ln)
        if (-not $mm.Success) { continue }
        $diags.Add([pscustomobject]@{
            File = $mm.Groups['file'].Value
            Line = [int]$mm.Groups['line'].Value
            Col  = [int]$mm.Groups['col'].Value
            Kind = $mm.Groups['kind'].Value
            Msg  = $mm.Groups['msg'].Value
        })
    }

    if ($run.ExitCode -ne 0) {
        $errDiags = @($diags | Where-Object { $_.Kind -eq 'error' })
        if ($errDiags.Count -eq 0) {
            $fallback = ($run.StdErr -split "`r?`n" | Where-Object { $_.Trim() } | Select-Object -First 1)
            if (-not $fallback) {
                $fallback = ($run.StdOut -split "`r?`n" | Where-Object { $_.Trim() } | Select-Object -First 1)
            }
            if (-not $fallback) { $fallback = "csgc exited with code $($run.ExitCode)" }
            $diags.Add([pscustomobject]@{
                File = "<module>"; Line = 0; Col = 0; Kind = 'error'; Msg = $fallback.Trim()
            })
        }
    }

    $errorDiags = @($diags | Where-Object { $_.Kind -eq 'error' })
    $errorFiles = @($errorDiags | ForEach-Object { $_.File } | Select-Object -Unique).Count
    foreach ($d in $errorDiags) {
        $norm = Normalize-Message $d.Msg
        if (-not $msgCounter.ContainsKey($norm)) { $msgCounter[$norm] = 0 }
        $msgCounter[$norm]++
        $allFailures.Add("$module`t$($d.File)`t$($d.Line)`t$($d.Col)`t$($d.Msg)")
    }

    if (Test-Path -LiteralPath $outClasses -PathType Container) {
        $classes = @(Get-ChildItem -LiteralPath $outClasses -Recurse -Filter *.class -ErrorAction SilentlyContinue).Count
    }

    $firstError = ''
    if ($errorDiags.Count -gt 0) {
        $fe = $errorDiags[0]
        $firstError = "{0}:{1}:{2}: {3}" -f $fe.File, $fe.Line, $fe.Col, $fe.Msg
    }

    if ($run.ExitCode -eq 0) {
        $status = 'PASS'
        $resources = Copy-ResourcesInto $module $outClasses
        if (-not $NoPackage) {
            if (-not (Test-Path -LiteralPath $outClasses -PathType Container)) {
                New-Item -ItemType Directory -Path $outClasses -Force | Out-Null
            }
            Add-Type -AssemblyName System.IO.Compression.FileSystem
            # 优先用 JDK 的 jar：支持超过 MAX_PATH 的深层包路径；无 jar 时退回 .NET ZipFile
            $jarExe = (Get-Command jar.exe -ErrorAction SilentlyContinue | Select-Object -First 1).Source
            if ($jarExe) {
                & $jarExe --create --file $jarPath -C $outClasses . | Out-Null
                if ($LASTEXITCODE -ne 0) { throw "jar packaging failed for $module (exit $LASTEXITCODE)" }
            } else {
                [IO.Compression.ZipFile]::CreateFromDirectory(
                    $outClasses, $jarPath,
                    [IO.Compression.CompressionLevel]::Optimal, $false)
            }
            $jarRel = $jarPath.Substring($Root.Length).TrimStart('\', '/')
        }
    }

    $logRel = $logPath.Substring($Root.Length).TrimStart('\', '/')
    $results.Add([pscustomobject]@{
        Module = $module; Files = $fileCount; Status = $status; Classes = $classes;
        Errors = $errorDiags.Count; ErrorFiles = $errorFiles; Seconds = $elapsed;
        Jar = if ($jarRel) { $jarRel } else { '-' }; Log = $logRel;
        FirstError = $firstError
    })
    if ($status -eq 'PASS') {
        Write-Output ("P4 {0}: PASS files={1} classes={2} resources={3} time={4}s jar={5}" -f `
            $module, $fileCount, $classes, $resources, $elapsed, $jarRel)
    } else {
        Write-Output ("P4 {0}: FAIL files={1} errors={2} errorFiles={3} classes={4} time={5}s first={6}" -f `
            $module, $fileCount, $errorDiags.Count, $errorFiles, $classes, $elapsed, $firstError)
    }
}

# 重新生成所有已有模块的合并输出目录。
if (Test-Path -LiteralPath $mergedOut) { Remove-LongPath $mergedOut }
New-Item -ItemType Directory -Path $mergedOut -Force | Out-Null
foreach ($known in $moduleOrder) {
    $cls = Join-Path $modulesOut "$known\classes"
    if (-not (Test-Path -LiteralPath $cls -PathType Container)) { continue }
    # robocopy 支持超过 MAX_PATH 的深层包路径（Spring Boot 自动配置类路径较长）
    & robocopy $cls $mergedOut /E /NFL /NDL /NJH /NJS /NP /R:1 /W:1 | Out-Null
    if ($LASTEXITCODE -ge 8) {
        throw "robocopy failed merging $known (exit $LASTEXITCODE)"
    }
}

$allFailures | Sort-Object | Set-Content -LiteralPath (Join-Path $reportsDir 'sb-p4-failures.txt') -Encoding UTF8

$totalFiles = 0; $totalClasses = 0; $totalErrors = 0; $passCount = 0; $totalSeconds = 0.0
$totalJars = 0
$md = New-Object System.Collections.Generic.List[string]
$md.Add('# Spring Boot 3.0.13 P4 模块批编译报告')
$md.Add('')
$md.Add('- 生成脚本：`scripts/p4-springboot.ps1`')
$md.Add("- 生成时间：$((Get-Date).ToString('yyyy-MM-dd HH:mm:ss'))")
$md.Add("- csgc：``$Csgc``")
$md.Add("- 平台：``$Platform``")
$md.Add("- 编译模块：$($selectedOrdered -join ' / ')")
$md.Add('- 模块输出：`build/springboot/modules/<module>/classes`')
$md.Add('- 合并输出：`build/springboot/classes`')
$md.Add('- 模块 jar：`build/springboot/jars/<module>-' + $Version + '.jar`')
$md.Add('')
$md.Add('## 模块编译结果')
$md.Add('')
$md.Add('| 模块 | 源文件数 | 状态 | 生成类数 | 错误条数 | 错误文件数 | 耗时(s) | 产物 jar |')
$md.Add('|---|---:|---|---:|---:|---:|---:|---|')
foreach ($r in $results) {
    $totalFiles += [int]$r.Files
    $totalClasses += [int]$r.Classes
    $totalErrors += [int]$r.Errors
    $totalSeconds += [double]$r.Seconds
    if ($r.Status -eq 'PASS') { $passCount++ }
    if ($r.Jar -ne '-') { $totalJars++ }
    $jarCell = if ($r.Jar -eq '-') { '-' } else { "``$($r.Jar)``" }
    $md.Add("| $($r.Module) | $($r.Files) | $($r.Status) | $($r.Classes) | $($r.Errors) | $($r.ErrorFiles) | $($r.Seconds) | $jarCell |")
}
$md.Add("| **总计** | **$totalFiles** | **通过 $passCount/$($results.Count)** | **$totalClasses** | **$totalErrors** | - | **$([math]::Round($totalSeconds, 1))** | **$totalJars 个** |")
$md.Add('')
$md.Add('## Blocker Top-20（按归一化错误消息聚合）')
$md.Add('')
$md.Add('| 排名 | 次数 | 归一化错误 |')
$md.Add('|---:|---:|---|')
$top = @($msgCounter.GetEnumerator() | Sort-Object @{Expression = { $_.Value }; Descending = $true }, @{Expression = { $_.Key } } | Select-Object -First 20)
if ($top.Count -eq 0) {
    $md.Add('| - | 0 | （无阻塞） |')
} else {
    $rank = 0
    foreach ($e in $top) {
        $rank++
        $msg = $e.Key.Replace('|', '\|')
        $md.Add("| $rank | $($e.Value) | $msg |")
    }
}
$md.Add('')
$md.Add('## 模块首个错误')
$md.Add('')
$anyFirst = $false
foreach ($r in $results) {
    if ($r.FirstError) {
        $anyFirst = $true
        $md.Add("- **$($r.Module)**（$($r.Status)）：``$($r.FirstError)``")
    }
}
if (-not $anyFirst) { $md.Add('- 无') }
$md.Add('')
$md.Add('## 产物与复现')
$md.Add('')
$md.Add('- 逐条错误明细：`build/reports/sb-p4-failures.txt`')
$md.Add('- 每模块完整命令与 stdout/stderr 日志：`build/reports/p4-<module>.log`')
$md.Add('- 单独复现某模块：`powershell -NoProfile -ExecutionPolicy Bypass -File scripts/p4-springboot.ps1 -Module <module>`')
$md.Add('- 一键复现全部核心模块：`make springboot`')

[IO.File]::WriteAllText((Join-Path $reportsDir 'sb-p4.md'), ($md -join "`n") + "`n", $utf8)
Write-Output ("P4 report: {0} (modules={1} passed={2} errors={3} classes={4})" -f `
    (Join-Path $reportsDir 'sb-p4.md'), $results.Count, $passCount, $totalErrors, $totalClasses)

$failedModules = @($results | Where-Object { $_.Status -ne 'PASS' })
if ($failedModules.Count -gt 0) { exit 1 }
exit 0
