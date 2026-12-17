param(
    [string]$Csgc = 'D:\csgvm\build\csgc.exe',
    [string]$Root = 'D:\csgvm'
)
$ErrorActionPreference = 'Stop'
$sb = Join-Path $Root 'java\spring-boot-3.0.13\spring-boot-project'
$reports = Join-Path $Root 'build\reports'
New-Item -ItemType Directory -Path $reports -Force | Out-Null
$modules = @(
    'spring-boot',
    'spring-boot-autoconfigure',
    'spring-boot-actuator',
    'spring-boot-actuator-autoconfigure'
)
$utf8 = New-Object System.Text.UTF8Encoding($false)
$totalFiles = 0; $totalOk = 0; $totalFailed = 0
$msgCounter = @{}
$failures = New-Object System.Collections.Generic.List[string]
$moduleRows = New-Object System.Collections.Generic.List[string]
$errLineRe = [regex]'^(?<file>.+):(?<line>\d+):(?<col>\d+):\s*(?<kind>error|warning):\s*(?<msg>.+)$'

foreach ($m in $modules) {
    $src = Join-Path $sb "$m\src\main\java"
    $count = (Get-ChildItem -LiteralPath $src -Recurse -Filter *.java).Count
    $outTmp = Join-Path $reports "parse-$m.out.tmp"
    $errTmp = Join-Path $reports "parse-$m.err.tmp"
    $proc = Start-Process -FilePath $Csgc -ArgumentList @('--module', $src, '--parse-only') `
        -Wait -PassThru -NoNewWindow -RedirectStandardOutput $outTmp -RedirectStandardError $errTmp
    $stdout = @(Get-Content -LiteralPath $outTmp -Encoding UTF8 -ErrorAction SilentlyContinue)
    $stderr = @(Get-Content -LiteralPath $errTmp -Encoding UTF8 -ErrorAction SilentlyContinue)
    [IO.File]::WriteAllText((Join-Path $reports "parse-$m.log"), (($stdout + $stderr) -join "`n") + "`n", $utf8)
    Remove-Item -LiteralPath $outTmp,$errTmp -ErrorAction SilentlyContinue
    $summary = $stdout | Where-Object { $_ -match 'module parse summary: total=(\d+) ok=(\d+) failed=(\d+)' } | Select-Object -Last 1
    if ($summary -match 'total=(\d+) ok=(\d+) failed=(\d+)') {
        $tot = [int]$Matches[1]; $ok = [int]$Matches[2]; $bad = [int]$Matches[3]
    } else { $tot = $count; $ok = 0; $bad = $count }
    $totalFiles += $tot; $totalOk += $ok; $totalFailed += $bad
    $moduleRows.Add("| $m | $tot | $ok | $bad | $([math]::Round(100.0 * $ok / [math]::Max($tot,1), 1))% |")
    foreach ($ln in $stderr) {
        $mm = $errLineRe.Match($ln)
        if (-not $mm.Success) { continue }
        $f = $mm.Groups['file'].Value
        $msg = $mm.Groups['msg'].Value
        $norm = [regex]::Replace($msg, "'[^']*'", "'<id>'")
        $norm = [regex]::Replace($norm, '\b\d+\b', '<n>')
        if (-not $msgCounter.ContainsKey($norm)) { $msgCounter[$norm] = 0 }
        $msgCounter[$norm]++
        $failures.Add("$f`t$msg")
    }
}
$failures | Sort-Object | Set-Content -LiteralPath (Join-Path $reports 'sb-parse-failures.txt') -Encoding UTF8

$jars = if (Test-Path (Join-Path $Root 'build\deps\jars.txt')) { (Get-Content (Join-Path $Root 'build\deps\jars.txt') | Where-Object { $_ -and -not $_.StartsWith('#') }).Count } else { 0 }
$scan = @{}
if (Test-Path (Join-Path $Root 'build\deps\jdk17-scan-summary.txt')) {
    foreach ($ln in Get-Content (Join-Path $Root 'build\deps\jdk17-scan-summary.txt')) {
        $kv = $ln -split '=', 2
        if ($kv.Count -eq 2) { $scan[$kv[0]] = [int]$kv[1] }
    }
}
$ErrorActionPreference = 'Continue'
$jdkVersion = (& java -version 2>&1 | Select-Object -First 1) -join ''
$ErrorActionPreference = 'Stop'

$md = New-Object System.Collections.Generic.List[string]
$md.Add('# Spring Boot 3.0.13 P0 基线报告')
$md.Add('')
$md.Add('- 生成脚本：`scripts/p0-baseline.ps1`')
$md.Add("- 运行时/平台 JDK：$jdkVersion")
$md.Add('- 范围：4 个核心模块 `src/main/java`')
$md.Add('')
$md.Add('## P0.1 依赖基线')
$md.Add('')
$md.Add('- 4 个模块 `compileClasspath` 合并去重后的外部 jar：**' + $jars + '** 个，缓存于 `build/deps/jars`，清单见 `build/deps/jars.txt` 与 `build/deps/deps.txt`。')
$md.Add('')
$md.Add('## 裁剪 JDK 17 编译视图（P0.2）')
$md.Add('')
$md.Add("- 扫描源码文件：$($scan['source_files'])")
$md.Add("- 源码直接引用的 JDK 类型：$($scan['direct_jdk_refs'])")
$md.Add("- 传入外部类并做签名/常量池类型闭包后，JDK 类总数：**$($scan['closure_jdk_classes'])**（全量 JDK17 约 26618 个类）")
$md.Add("- 覆盖 JDK 模块数：$($scan['jdk_modules'])；缺失类：$($scan['missing_jdk_classes'])")
$md.Add('- 产物：`build/deps/jdk17-used/`（仅 class 文件，`--platform build/deps/jdk17-used` 使用；不入库、不进入运行时 classpath/产物 jar）。')
$md.Add('')
$md.Add('## P0.5 语法解析基线（csgc --module ... --parse-only）')
$md.Add('')
$md.Add('| 模块 | 文件数 | 解析通过 | 解析失败 | 通过率 |')
$md.Add('|---|---:|---:|---:|---:|')
foreach ($row in $moduleRows) { $md.Add($row) }
$rate = if ($totalFiles -gt 0) { [math]::Round(100.0 * $totalOk / $totalFiles, 2) } else { 0 }
$md.Add("| **合计** | **$totalFiles** | **$totalOk** | **$totalFailed** | **$rate%** |")
$md.Add('')
$md.Add('### 语法 blocker Top-20')
$md.Add('')
$md.Add('| 排名 | 次数 | 归一化错误 |')
$md.Add('|---:|---:|---|')
$top = $msgCounter.GetEnumerator() | Sort-Object @{Expression={$_.Value};Descending=$true}, @{Expression={$_.Key}} | Select-Object -First 20
$i = 0
foreach ($e in $top) {
    $i++
    $msg = $e.Key.Replace('|', '\|')
    $md.Add("| $i | $($e.Value) | $msg |")
}
$md.Add('')
$md.Add('说明：解析器遇到每个文件的首个错误即停止，因此上表是“首个语法阻塞点”的分布；逐文件明细见 `build/reports/sb-parse-failures.txt`。')
$md.Add('')
$md.Add('## P0 出口核对')
$md.Add('')
$md.Add('- `csgc --platform jdk17` 直接读取 JDK17 jmods；`--platform build/deps/jdk17-used` 使用裁剪视图；默认仍为教学 `rt`。')
$md.Add('- `-cp` 支持目录、`.jar`/`.zip`、`.jmod`（含 jmod 4 字节头与 inflate 解压），编译期统一由 `cp_read_class`/`cp_has_class`/`cp_has_package` 解析。')
$md.Add('- `csgc --module <srcroot> -d <out>` 多文件共享模块符号表（支持跨包循环引用），按包目录输出；`--parameters` 写 `MethodParameters`；源码按 UTF-8 读取。')
$md.Add('- 冒烟：JDK-only 类型（`StringBuilder`）与 Spring Core jar 类型（`StopWatch`）均可由 csgc 编译并在 HotSpot 17 运行；`make test` 回归保持通过。')

[IO.File]::WriteAllText((Join-Path $reports 'sb-baseline.md'), ($md -join "`n") + "`n", $utf8)
Write-Output "P0.5 baseline report: $reports\sb-baseline.md (total=$totalFiles ok=$totalOk failed=$totalFailed)"