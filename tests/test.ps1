#Requires -Version 5.1
<#
    csgvm 回归测试驱动（PowerShell）

    每个用例是 tests/cases 下的一个 .java，按同名伴生文件判定期望：
        name.out     期望 stdout（逐行比较，忽略 CRLF 差异与末尾空行）
        name.err     期望「编译失败」，文件中每个非空行都必须出现在 stderr
        name.runerr  期望「编译成功但运行失败」，匹配规则同 .err
    优先级：.err > .runerr > .out；三者都没有时，只要求编译成功、不运行
    （用于被依赖的工具类，如 cases/loader/Util.java，它没有 main）。

    子目录用例（如 cases/loader）会先整体编译两遍：同目录里可能有先编译才能
    编译的被依赖类（Util 之于 CallUtil），第一遍失败的用例在第二遍重试。
    编译与运行都把用例所在目录作为 -cp。

    -Jdk 开关（默认关闭）：对带 .out 的用例额外用 java -Xverify:all 跑一遍
    csgc 的产物，并比对 stdout。csgv 不做字节码校验，只有真实校验器能发现
    StackMapTable 之类的问题；缺 java 时该开关自动跳过。

    用法：
        powershell -NoProfile -ExecutionPolicy Bypass -File tests/test.ps1
        powershell ... -File tests/test.ps1 -Filter 'array_*'
        powershell ... -File tests/test.ps1 -Jdk
        make test
#>
[CmdletBinding()]
param(
    # 只跑名字匹配该通配符的用例，默认全部
    [string]$Filter = '*',
    # 额外用 JDK 的校验器验证 csgc 产物
    [switch]$Jdk
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

# 脚本本身是 UTF-8；统一输出编码，避免 Git Bash / 重定向时中文乱码
try { [Console]::OutputEncoding = [System.Text.UTF8Encoding]::new($false) } catch { }

# 回归用例要求「未注册 native」明确报错（见 native_iface）：测试进程启用严格 native 模式
$env:CSG_STRICT_NATIVES = '1'

$Root    = Split-Path -Parent $PSScriptRoot
$CaseDir = Join-Path $Root 'tests\cases'
$WorkDir = Join-Path $Root 'build\tests'

$script:Pass  = 0
$script:Fail  = 0
$script:Total = 0

function Resolve-Tool {
    param([Parameter(Mandatory)][string]$Name)
    foreach ($candidate in @((Join-Path $Root "build\$Name"), (Join-Path $Root "build\$Name.exe"))) {
        if (Test-Path -LiteralPath $candidate -PathType Leaf) { return $candidate }
    }
    throw "缺少可执行文件：build\$Name（请先运行 make）"
}

# 单个参数按 CRT 规则加引号：只有含空格或引号时才需要
function ConvertTo-Arg {
    param([string]$Value)
    if ($Value -match '[\s"]') { return '"' + ($Value -replace '"', '\"') + '"' }
    return $Value
}

# 调用外部程序，分开收回 stdout / stderr，避免合并后误判
function Invoke-Native {
    param(
        [Parameter(Mandatory)][string]$Exe,
        [Parameter(Mandatory)][string[]]$ArgumentList
    )
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName               = $Exe
    $psi.Arguments              = (($ArgumentList | ForEach-Object { ConvertTo-Arg $_ }) -join ' ')
    $psi.UseShellExecute        = $false
    $psi.CreateNoWindow         = $true
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError  = $true
    $utf8 = New-Object System.Text.UTF8Encoding $false
    $psi.StandardOutputEncoding = $utf8
    $psi.StandardErrorEncoding  = $utf8

    $proc = [System.Diagnostics.Process]::Start($psi)
    # 异步读取，避免任一管道写满导致互等
    $outTask = $proc.StandardOutput.ReadToEndAsync()
    $errTask = $proc.StandardError.ReadToEndAsync()
    $proc.WaitForExit()

    [pscustomobject]@{
        ExitCode = $proc.ExitCode
        StdOut   = $outTask.Result
        StdErr   = $errTask.Result
    }
}

# 统一行尾，并保证恰好一个结尾换行，让「有/无末尾换行」不成为假失败
function Get-Normalized {
    param([AllowEmptyString()][string]$Text)
    $t = $Text -replace "`r`n", "`n"
    $t = $t -replace "`n+$", ""
    return $t + "`n"
}

# 返回期望文件里没在 $Actual 中出现的行；空串表示全部命中
function Get-MissingLine {
    param(
        [AllowEmptyString()][string]$Actual,
        [Parameter(Mandatory)][string]$ExpectFile
    )
    $missing = New-Object System.Collections.Generic.List[string]
    foreach ($line in (Get-Content -LiteralPath $ExpectFile -Encoding UTF8)) {
        if ([string]::IsNullOrWhiteSpace($line)) { continue }
        if (-not $Actual.Contains($line)) { $missing.Add($line.Trim()) }
    }
    return ($missing -join ' | ')
}

function Write-Lines {
    param([AllowEmptyString()][string]$Text, [int]$Max = 5)
    $shown = 0
    foreach ($line in ($Text -split "`r?`n")) {
        if ($shown -ge $Max) { break }
        if ($line -eq '') { continue }
        Write-Output ('         ' + $line)
        $shown++
    }
}

function Write-Diff {
    param([string]$Want, [string]$Got)
    $w = @($Want.TrimEnd("`n") -split "`n")
    $g = @($Got.TrimEnd("`n") -split "`n")
    $count = [Math]::Max($w.Count, $g.Count)
    $shown = 0
    for ($i = 0; $i -lt $count -and $shown -lt 6; $i++) {
        $a = if ($i -lt $w.Count) { $w[$i] } else { '<无此行>' }
        $b = if ($i -lt $g.Count) { $g[$i] } else { '<无此行>' }
        if ($a -ne $b) {
            Write-Output ("         行 {0}: 期望 «{1}» 实际 «{2}»" -f ($i + 1), $a, $b)
            $shown++
        }
    }
}

function Write-Ok {
    param([string]$Name, [string]$Text)
    $script:Pass++
    Write-Output ('  ok   {0,-26} {1}' -f $Name, $Text)
}

function Write-Fail {
    param([string]$Name, [string]$Reason)
    $script:Fail++
    Write-Output ('  FAIL {0,-26} {1}' -f $Name, $Reason)
}

try {
    $csgc = Resolve-Tool 'csgc'
    $csgv = Resolve-Tool 'csgv'
    $csgp = Resolve-Tool 'csgp'
}
catch {
    Write-Output $_.Exception.Message
    exit 1
}

# JDK 校验是可选的：找不到 java 就关掉开关，不阻塞常规回归
$java = $null
if ($Jdk) {
    $found = Get-Command java -ErrorAction SilentlyContinue
    if ($found) {
        $java = $found.Source
    }
    else {
        Write-Output '未找到 java，-Jdk 校验跳过'
        $Jdk = $false
    }
}

if (-not (Test-Path -LiteralPath $CaseDir -PathType Container)) {
    throw "找不到用例目录：$CaseDir"
}

# Bootstrap 类库：rt/java/**（异常层次 + java.io.PrintStream + java.lang.System）
# 由 csgc 编译到 build/rt/bootstrap/<包路径>/，运行时只允许 Bootstrap 定义 java/* 名。
# rt/bootstrap/ 下的文件是文档性质（java/lang/Object 由 VM 合成），不参与编译。
$RtRoot = Join-Path $Root 'rt'
$RtDir = Join-Path $Root 'build\rt'
$BootDir = Join-Path $RtDir 'bootstrap'
if (Test-Path -LiteralPath $RtRoot -PathType Container) {
    if (Test-Path -LiteralPath $RtDir) { Remove-Item -LiteralPath $RtDir -Recurse -Force }
    New-Item -ItemType Directory -Path $BootDir -Force | Out-Null
    $env:CSG_BOOTSTRAP = $BootDir
    # 依赖顺序：异常层次先（Exception 依赖 Throwable），String 是常用描述符类型，
    # 然后 PrintStream 先于 System。
    $rtFirst = @(
        'java\io\Serializable.java',
        'java\util\Iterator.java',
        'java\lang\Iterable.java',
        'java\lang\Number.java',
        'java\lang\Throwable.java', 'java\lang\Exception.java',
        'java\lang\RuntimeException.java', 'java\lang\IllegalArgumentException.java',
        'java\lang\ArithmeticException.java',
        'java\lang\NullPointerException.java',
        'java\lang\ArrayIndexOutOfBoundsException.java',
        'java\lang\IndexOutOfBoundsException.java',
        'java\lang\StringIndexOutOfBoundsException.java',
        'java\lang\ClassCastException.java', 'java\lang\ArrayStoreException.java',
        'java\lang\AssertionError.java',
        'java\lang\Enum.java',
        'java\lang\String.java',
        'java\io\PrintStream.java', 'java\lang\System.java')
    $rtList = New-Object System.Collections.Generic.List[string]
    foreach ($rel in $rtFirst) {
        if (Test-Path -LiteralPath (Join-Path $RtRoot $rel)) { $rtList.Add($rel) }
    }
    foreach ($f in (Get-ChildItem -LiteralPath $RtRoot -Recurse -File -Filter *.java |
                    Sort-Object FullName)) {
        $rel = $f.FullName.Substring($RtRoot.Length).TrimStart('\')
        if ($rel -like 'bootstrap*') { continue }
        if (-not $rtList.Contains($rel)) { $rtList.Add($rel) }
    }
    foreach ($rel in $rtList) {
        $src = Join-Path $RtRoot $rel
        $dst = Join-Path $BootDir ($rel -replace '\.java$', '.class')
        New-Item -ItemType Directory -Path (Split-Path -Parent $dst) -Force | Out-Null
        $rtCompile = Invoke-Native -Exe $csgc -ArgumentList @(
            '-cp', $BootDir, $src, '-o', $dst)
        if ($rtCompile.ExitCode -ne 0) {
            throw "编译 rt/$rel 失败"
        }
    }
}

# 按所在目录分组：同目录用例共享输出目录，才能互相解析对方编译出的 class
$groups = @(Get-ChildItem -LiteralPath $CaseDir -Recurse -File -Filter *.java |
            Group-Object -Property DirectoryName |
            Sort-Object -Property Name)

if ($groups.Count -eq 0) { throw "用例目录里没有 .java：$CaseDir" }

$mode = if ($Jdk) { '（含 JDK 校验）' } else { '' }
Write-Output "csgvm 回归测试$mode`n"

foreach ($group in $groups) {
    $dir = $group.Name
    $cases = @($group.Group | Where-Object { $_.BaseName -like $Filter } | Sort-Object -Property Name)
    if ($cases.Count -eq 0) { continue }

    $rel = $dir.Substring($CaseDir.Length).TrimStart('\')
    if (-not $rel) { $rel = 'cases' }
    $outDir = Join-Path $WorkDir ($rel -replace '[\\/]', '-')

    if (Test-Path -LiteralPath $outDir) { Remove-Item -LiteralPath $outDir -Recurse -Force }
    New-Item -ItemType Directory -Path $outDir -Force | Out-Null

    # 少量夹具（例如 csgc 尚不能声明的泛型类）直接提交 javac 产物；
    # 测试按目录共享 classpath，编译当前用例前先复制这些二进制依赖。
    Get-ChildItem -LiteralPath $dir -File -Filter *.class | ForEach-Object {
        Copy-Item -LiteralPath $_.FullName -Destination $outDir -Force
    }

    $sep = [System.IO.Path]::PathSeparator
    $caseCp = $outDir
    if (Test-Path -LiteralPath $BootDir -PathType Container) {
        # 编译期也要能看到 java/lang/*.class，才能按 JLS 隐式 java.lang 解析名字
        $caseCp = "$BootDir$sep$outDir"
    }

    # 第一遍：全部编译；失败的（非 .err 用例）留到第二遍重试
    $results = @{}
    $retry   = New-Object System.Collections.Generic.List[object]

    foreach ($file in $cases) {
        $name = $file.BaseName
        $results[$name] = Invoke-Native -Exe $csgc -ArgumentList @(
            '-cp', $caseCp, $file.FullName, '-o', (Join-Path $outDir "$name.class"))
        if ($results[$name].ExitCode -ne 0 -and
            -not (Test-Path -LiteralPath (Join-Path $dir "$name.err"))) {
            $retry.Add($file)
        }
    }

    foreach ($file in $retry) {
        $name = $file.BaseName
        $results[$name] = Invoke-Native -Exe $csgc -ArgumentList @(
            '-cp', $caseCp, $file.FullName, '-o', (Join-Path $outDir "$name.class"))
    }

    # 判定
    foreach ($file in $cases) {
        $script:Total++
        $name      = $file.BaseName
        $result    = $results[$name]
        $classPath = Join-Path $outDir "$name.class"
        $errFile   = Join-Path $dir "$name.err"
        $runErrFile= Join-Path $dir "$name.runerr"
        $outFile   = Join-Path $dir "$name.out"

        # 1) 期望编译失败
        if (Test-Path -LiteralPath $errFile) {
            if ($result.ExitCode -eq 0) {
                Write-Fail $name '应当编译失败，但成功了'
                continue
            }
            $missing = Get-MissingLine -Actual $result.StdErr -ExpectFile $errFile
            if ($missing) {
                Write-Fail $name "错误信息不符合预期，缺少：$missing"
                Write-Lines $result.StdErr
                continue
            }
            Write-Ok $name '编译期报错，符合预期'
            continue
        }

        # 2) 期望编译成功
        if ($result.ExitCode -ne 0) {
            Write-Fail $name '编译失败'
            Write-Lines $result.StdErr
            continue
        }

        # 3) 反汇编门禁：csgp 读不了自己的产物，说明 class 文件写坏了
        $dumpArgs = @($classPath, '-c')
        if ($Jdk) { $dumpArgs = @($classPath, '-c', '-v') }
        $dump = Invoke-Native -Exe $csgp -ArgumentList $dumpArgs
        if ($dump.ExitCode -ne 0) {
            Write-Fail $name 'csgp 反汇编失败'
            Write-Lines $dump.StdErr
            continue
        }

        # 3b) JDK 校验：csgv 不校验字节码，只有真实校验器能发现 StackMapTable 问题
        if ($Jdk -and (Test-Path -LiteralPath $outFile)) {
            $binary = $null
            foreach ($line in ($dump.StdOut -split "`r?`n")) {
                if ($line -match '^\s*this class:\s*(\S+)\s*$') { $binary = $Matches[1]; break }
            }
            if (-not $binary) {
                Write-Fail $name 'Jdk: 无法从 csgp 输出取到类名'
                continue
            }
            # csgc 的产物按文件名命名（main.class），而 java 按类名加载（Main）。
            # Windows 大小写不敏感会掩盖这个差异，所以统一复制成 <类名>.class
            # 到独立目录，避免与源文件同名时互相覆盖。
            $jdkDir = Join-Path $outDir '_jdk'
            # 带包的类必须按 java/lang/X.class 的目录结构落盘，java 才能按类名加载
            $destFile = Join-Path $jdkDir (($binary -replace '/', '\') + '.class')
            New-Item -ItemType Directory -Path (Split-Path -Parent $destFile) -Force | Out-Null
            Copy-Item -LiteralPath $classPath -Destination $destFile -Force
            $sep = [System.IO.Path]::PathSeparator
            $jc = Invoke-Native -Exe $java -ArgumentList @(
                '-Xverify:all', '-Duser.language=en', '-Duser.country=US',
                '-cp', $jdkDir, $binary)
            if ($jc.ExitCode -ne 0) {
                Write-Fail $name 'Jdk: 产物未通过 java -Xverify:all'
                Write-Lines $jc.StdErr
                continue
            }
            $want = Get-Normalized (Get-Content -LiteralPath $outFile -Raw -Encoding UTF8)
            $got = Get-Normalized $jc.StdOut
            if ($want -ne $got) {
                Write-Fail $name 'Jdk: 输出与期望不一致'
                Write-Diff -Want $want -Got $got
                continue
            }
        }

        # 4) 无运行期期望：只验证编译（工具类没有 main，跑不了）
        if (-not (Test-Path -LiteralPath $runErrFile) -and
            -not (Test-Path -LiteralPath $outFile)) {
            Write-Ok $name '编译通过（无用例期望，不运行）'
            continue
        }

        # 5) 期望运行失败
        if (Test-Path -LiteralPath $runErrFile) {
            $run = Invoke-Native -Exe $csgv -ArgumentList @('-cp', $caseCp, $classPath)
            if ($run.ExitCode -eq 0) {
                Write-Fail $name '应当运行失败，但成功了'
                continue
            }
            $missing = Get-MissingLine -Actual $run.StdErr -ExpectFile $runErrFile
            if ($missing) {
                Write-Fail $name "运行时错误信息不符合预期，缺少：$missing"
                Write-Lines $run.StdErr
                continue
            }
            Write-Ok $name '运行时异常，符合预期'
            continue
        }

        # 6) 期望运行成功，且 stdout 与 .out 逐行一致
        $run = Invoke-Native -Exe $csgv -ArgumentList @('-cp', $caseCp, $classPath)
        if ($run.ExitCode -ne 0) {
            Write-Fail $name '运行失败'
            Write-Lines $run.StdErr
            continue
        }

        $want = Get-Normalized (Get-Content -LiteralPath $outFile -Raw -Encoding UTF8)
        $got  = Get-Normalized $run.StdOut
        if ($want -ne $got) {
            Write-Fail $name '输出与期望不一致'
            Write-Diff -Want $want -Got $got
            continue
        }
        $lines = 0
        if ($got.Trim().Length -gt 0) { $lines = @($got.TrimEnd("`n") -split "`n").Count }
        Write-Ok $name "$lines 行输出匹配"
    }
}

if ($script:Total -eq 0) {
    Write-Output ("没有匹配的用例：{0}" -f $Filter)
    exit 1
}

Write-Output ("`n通过 {0} 个，失败 {1} 个" -f $script:Pass, $script:Fail)

if ($script:Fail -gt 0) { exit 1 }
exit 0
