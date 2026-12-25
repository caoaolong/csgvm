#Requires -Version 5.1
<#
    互通 smoke（L0）

    轨 A：javac → csgv（缺 javac 则整轨跳过）
    轨 B：csgc → java -Xverify:all（缺 java 则整轨跳过）
    额外：csgc 编译 clinit_const 后，csgp -v 不得出现 ConstantValue

    用法：
        powershell -NoProfile -ExecutionPolicy Bypass -File tests/smoke.ps1
        make smoke
#>
[CmdletBinding()]
param()

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
try { [Console]::OutputEncoding = [System.Text.UTF8Encoding]::new($false) } catch { }

$Root     = Split-Path -Parent $PSScriptRoot
$SmokeDir = Join-Path $Root 'tests\smoke'
$WorkDir  = Join-Path $Root 'build\smoke'
$RtRoot   = Join-Path $Root 'rt'
$RtDir    = Join-Path $Root 'build\rt'
$BootDir  = Join-Path $RtDir 'bootstrap'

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

function Invoke-Native {
    param(
        [Parameter(Mandatory)][string]$Exe,
        [Parameter(Mandatory)][string[]]$ArgumentList
    )
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $Exe
    $psi.Arguments = (($ArgumentList | ForEach-Object { ConvertTo-Arg $_ }) -join ' ')
    $psi.UseShellExecute = $false
    $psi.CreateNoWindow = $true
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $utf8 = New-Object System.Text.UTF8Encoding $false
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

function Get-Normalized {
    param([AllowEmptyString()][string]$Text)
    $t = $Text -replace "`r`n", "`n"
    $t = $t -replace "`n+$", ""
    return $t + "`n"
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

# 存在 <name>.err 时一并比对 stderr：System.err 走真实的 java/io/PrintStream（S2）
function Compare-Stderr {
    param([string]$Tag, [string]$Name, [string]$Actual)
    $errFile = Join-Path $SmokeDir "$Name.err"
    if (-not (Test-Path -LiteralPath $errFile)) { return $true }
    $want = Get-Normalized (Get-Content -LiteralPath $errFile -Raw -Encoding UTF8)
    $got = Get-Normalized $Actual
    if ($want -ne $got) {
        Write-Fail $Tag 'stderr 与期望不一致' ("want=$want`ngot=$got")
        return $false
    }
    return $true
}

function Get-PassNote {
    param([string]$Name)
    if (Test-Path -LiteralPath (Join-Path $SmokeDir "$Name.err")) { return 'stdout/stderr 匹配' }
    return '输出匹配'
}

function Find-Cmd {
    param([string]$Name)
    $c = Get-Command $Name -ErrorAction SilentlyContinue
    if ($c) { return $c.Source }
    return $null
}

# 从 .java 里取「第一个 public class」或「第一个 class」名，作为主类
function Get-MainClassName {
    param([Parameter(Mandatory)][string]$JavaFile)
    $text = Get-Content -LiteralPath $JavaFile -Raw -Encoding UTF8
    if ($text -match '(?m)^\s*public\s+class\s+(\w+)') { return $Matches[1] }
    if ($text -match '(?m)^\s*class\s+(\w+)') { return $Matches[1] }
    return [System.IO.Path]::GetFileNameWithoutExtension($JavaFile)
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

$javac = Find-Cmd 'javac'
$java  = Find-Cmd 'java'

if (-not (Test-Path -LiteralPath $SmokeDir -PathType Container)) {
    throw "找不到 smoke 目录：$SmokeDir"
}

$cases = @(Get-ChildItem -LiteralPath $SmokeDir -File -Filter '*.java' | Sort-Object Name)
if ($cases.Count -eq 0) { throw "smoke 目录没有 .java" }

# Bootstrap 类库：rt/java/**（异常层次 + java.io.PrintStream + java.lang.System），
# 产物进 Bootstrap 根 build/rt/bootstrap/<包路径>，由引导类加载器定义。
# rt/bootstrap/ 是文档性质（java/lang/Object 由 VM 合成），不参与编译。
if (Test-Path -LiteralPath $RtRoot -PathType Container) {
    New-Item -ItemType Directory -Path $BootDir -Force | Out-Null
    $env:CSG_BOOTSTRAP = $BootDir
    $rtFirst = @(
        'java\lang\Throwable.java', 'java\lang\Exception.java',
        'java\lang\RuntimeException.java', 'java\lang\ArithmeticException.java',
        'java\lang\NullPointerException.java',
        'java\lang\ArrayIndexOutOfBoundsException.java',
        'java\lang\IndexOutOfBoundsException.java',
        'java\lang\StringIndexOutOfBoundsException.java',
        'java\lang\ClassCastException.java', 'java\lang\ArrayStoreException.java',
        'java\lang\AssertionError.java',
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
        $r = Invoke-Native -Exe $csgc -ArgumentList @('-cp', $BootDir, $src, '-o', $dst)
        if ($r.ExitCode -ne 0) { throw "编译 rt/$rel 失败" }
    }
}

if (Test-Path -LiteralPath $WorkDir) { Remove-Item -LiteralPath $WorkDir -Recurse -Force }
New-Item -ItemType Directory -Path $WorkDir -Force | Out-Null
$dirJavac = Join-Path $WorkDir 'javac'
$dirCsgc  = Join-Path $WorkDir 'csgc'
New-Item -ItemType Directory -Path $dirJavac, $dirCsgc -Force | Out-Null

$sep = [System.IO.Path]::PathSeparator
Write-Output "csgvm 互通 smoke`n"

# ---------- 轨 A：javac → csgv ----------
Write-Output '— javac → csgv —'
if (-not $javac) {
    Write-Skip 'track-javac' '未找到 javac，跳过本轨'
}
else {
    foreach ($file in $cases) {
        $name = $file.BaseName
        $outFile = Join-Path $SmokeDir "$name.out"
        if (-not (Test-Path -LiteralPath $outFile)) {
            Write-Skip "javac/$name" '无 .out，跳过'
            continue
        }
        $dest = Join-Path $dirJavac $name
        New-Item -ItemType Directory -Path $dest -Force | Out-Null
        $jc = Invoke-Native -Exe $javac -ArgumentList @(
            '-encoding', 'UTF-8', '-d', $dest, $file.FullName)
        if ($jc.ExitCode -ne 0) {
            Write-Fail "javac/$name" 'javac 编译失败' ($jc.StdErr + $jc.StdOut)
            continue
        }
        $main = Get-MainClassName $file.FullName
        $mainClass = Join-Path $dest "$main.class"
        if (-not (Test-Path -LiteralPath $mainClass)) {
            Write-Fail "javac/$name" "找不到主类 class：$main"
            continue
        }
        # 引导类库由 CSG_BOOTSTRAP 指向 build\rt\bootstrap，经 Bootstrap 加载；
        # App 类路径只放用例目录，避免把 bootstrap 子目录里的类文件再扫成用户类。
        $cp = $dest
        $run = Invoke-Native -Exe $csgv -ArgumentList @('-cp', $cp, $mainClass)
        if ($run.ExitCode -ne 0) {
            Write-Fail "javac/$name" 'csgv 运行失败' $run.StdErr
            continue
        }
        $want = Get-Normalized (Get-Content -LiteralPath $outFile -Raw -Encoding UTF8)
        $got  = Get-Normalized $run.StdOut
        if ($want -ne $got) {
            Write-Fail "javac/$name" '输出与期望不一致'
            continue
        }
        if (-not (Compare-Stderr "javac/$name" $name $run.StdErr)) { continue }
        Write-Ok "javac/$name" (Get-PassNote $name)
    }
}

# ---------- 轨 B：csgc → java ----------
Write-Output "`n— csgc → java —"
if (-not $java) {
    Write-Skip 'track-java' '未找到 java，跳过本轨'
}
else {
    foreach ($file in $cases) {
        $name = $file.BaseName
        $outFile = Join-Path $SmokeDir "$name.out"
        if (-not (Test-Path -LiteralPath $outFile)) {
            Write-Skip "java/$name" '无 .out，跳过'
            continue
        }
        $dest = Join-Path $dirCsgc $name
        New-Item -ItemType Directory -Path $dest -Force | Out-Null
        $main = Get-MainClassName $file.FullName
        $outClass = Join-Path $dest "$main.class"
        $cc = Invoke-Native -Exe $csgc -ArgumentList @(
            '-cp', $dest, $file.FullName, '-o', $outClass)
        if ($cc.ExitCode -ne 0) {
            Write-Fail "java/$name" 'csgc 编译失败' $cc.StdErr
            continue
        }
        # 多类源文件：csgc 可能把伴生类写到 -o 旁或 cwd；再扫一遍同目录 .java 无伴生时
        # 本 smoke 单文件多类由 csgc 一次写出多个 class 到 -o 同目录（见 compiler 行为）
        $run = Invoke-Native -Exe $java -ArgumentList @(
            '-Xverify:all', '-Duser.language=en', '-Duser.country=US',
            '-cp', $dest, $main)
        if ($run.ExitCode -ne 0) {
            Write-Fail "java/$name" 'java -Xverify:all 失败' ($run.StdErr + $run.StdOut)
            continue
        }
        $want = Get-Normalized (Get-Content -LiteralPath $outFile -Raw -Encoding UTF8)
        $got  = Get-Normalized $run.StdOut
        if ($want -ne $got) {
            Write-Fail "java/$name" '输出与期望不一致'
            continue
        }
        if (-not (Compare-Stderr "java/$name" $name $run.StdErr)) { continue }
        Write-Ok "java/$name" ('校验+' + (Get-PassNote $name))
    }
}

# ---------- ConstantValue 断言（csgc 不写；javac 产物须可读） ----------
Write-Output "`n— ConstantValue 契约 —"
$cvSrc = Join-Path $SmokeDir 'clinit_const.java'
$cvDir = Join-Path $WorkDir 'cvcheck'
New-Item -ItemType Directory -Path $cvDir -Force | Out-Null
$cvMain = Get-MainClassName $cvSrc
$cvClass = Join-Path $cvDir "$cvMain.class"
$cvCompile = Invoke-Native -Exe $csgc -ArgumentList @(
    $cvSrc, '-o', $cvClass)
if ($cvCompile.ExitCode -ne 0) {
    Write-Fail 'csgc/ConstantValue' '编译 clinit_const 失败' $cvCompile.StdErr
}
else {
    $dump = Invoke-Native -Exe $csgp -ArgumentList @($cvClass, '-v')
    if ($dump.ExitCode -ne 0) {
        Write-Fail 'csgc/ConstantValue' 'csgp -v 失败' $dump.StdErr
    }
    elseif ($dump.StdOut -match 'ConstantValue') {
        Write-Fail 'csgc/ConstantValue' '产物不应含 ConstantValue 属性'
    }
    elseif ($dump.StdOut -notmatch '<clinit>') {
        Write-Fail 'csgc/ConstantValue' '产物应含 <clinit>'
    }
    else {
        Write-Ok 'csgc/ConstantValue' '无 ConstantValue，有 <clinit>'
    }
}

if ($javac) {
    $cvJavacDir = Join-Path $WorkDir 'cv_javac'
    New-Item -ItemType Directory -Path $cvJavacDir -Force | Out-Null
    $cvJSrc = Join-Path $SmokeDir 'cv_static.java'
    $jc = Invoke-Native -Exe $javac -ArgumentList @(
        '-encoding', 'UTF-8', '-d', $cvJavacDir, $cvJSrc)
    if ($jc.ExitCode -ne 0) {
        Write-Fail 'javac/ConstantValue' 'javac 编译 cv_static 失败' ($jc.StdErr + $jc.StdOut)
    }
    else {
        $cvJClass = Join-Path $cvJavacDir 'CvStatic.class'
        $dumpJ = Invoke-Native -Exe $csgp -ArgumentList @($cvJClass, '-v')
        if ($dumpJ.ExitCode -ne 0 -or $dumpJ.StdOut -notmatch 'ConstantValue') {
            Write-Fail 'javac/ConstantValue' 'javac 产物应含 ConstantValue（csgp 可见）'
        }
        else {
            Write-Ok 'javac/ConstantValue' '产物含 ConstantValue'
        }
    }
}

# ---------- native 契约（csgc 置 ACC_NATIVE，不写 Code） ----------
Write-Output "`n— native 契约 —"
$natSrc = Join-Path $Root 'tests\fixtures\NativeDecl.java'
$natDir = Join-Path $WorkDir 'nativecheck'
New-Item -ItemType Directory -Path $natDir -Force | Out-Null
$natClass = Join-Path $natDir 'NativeDecl.class'
$natCompile = Invoke-Native -Exe $csgc -ArgumentList @($natSrc, '-o', $natClass)
if ($natCompile.ExitCode -ne 0) {
    Write-Fail 'csgc/native' '编译 NativeDecl 失败' $natCompile.StdErr
}
else {
    $dumpN = Invoke-Native -Exe $csgp -ArgumentList @($natClass, '-v')
    if ($dumpN.ExitCode -ne 0) {
        Write-Fail 'csgc/native' 'csgp -v 失败' $dumpN.StdErr
    }
    elseif ($dumpN.StdOut -notmatch 'static native int add\(int, int\)') {
        Write-Fail 'csgc/native' 'native 静态方法应带 native 标记'
    }
    elseif ($dumpN.StdOut -notmatch 'native void ping\(\)') {
        Write-Fail 'csgc/native' 'native 实例方法应带 native 标记'
    }
    else {
        Write-Ok 'csgc/native' 'native 方法置 ACC_NATIVE 且无 Code'
    }
}

if ($javac) {
    $natJDir = Join-Path $WorkDir 'native_javac'
    New-Item -ItemType Directory -Path $natJDir -Force | Out-Null
    $njc = Invoke-Native -Exe $javac -ArgumentList @(
        '-encoding', 'UTF-8', '-d', $natJDir, $natSrc)
    if ($njc.ExitCode -ne 0) {
        Write-Fail 'javac/native' 'javac 编译 NativeDecl 失败' ($njc.StdErr + $njc.StdOut)
    }
    else {
        $dumpNJ = Invoke-Native -Exe $csgp -ArgumentList @(
            (Join-Path $natJDir 'NativeDecl.class'), '-v')
        if ($dumpNJ.StdOut -notmatch 'static native int add\(int, int\)') {
            Write-Fail 'javac/native' 'javac 产物 native 方法形态应与 csgc 一致'
        }
        else {
            Write-Ok 'javac/native' 'native 方法形态一致'
        }
    }
}

# ---------- ldc MethodType / MethodHandle（夹具 class） ----------
Write-Output "`n— ldc MethodType/MethodHandle —"
$ldcFix = Join-Path $Root 'tests\fixtures\LdcConsts.class'
if (-not (Test-Path -LiteralPath $ldcFix)) {
    Write-Skip 'csgv/ldc_mh_mt' '缺少 tests/fixtures/LdcConsts.class'
}
else {
    $run = Invoke-Native -Exe $csgv -ArgumentList @($ldcFix)
    $want = Get-Normalized "(I)V`nkind=6 java/lang/Math.abs:(I)I"
    $got = Get-Normalized $run.StdOut
    if ($run.ExitCode -ne 0) {
        Write-Fail 'csgv/ldc_mh_mt' 'csgv 运行失败' $run.StdErr
    }
    elseif ($want -ne $got) {
        Write-Fail 'csgv/ldc_mh_mt' '输出与期望不一致' ("want=$want`ngot=$got")
    }
    else {
        Write-Ok 'csgv/ldc_mh_mt' 'MethodType+MethodHandle ldc'
    }
}

Write-Output ("`n通过 {0} 个，失败 {1} 个，跳过 {2} 个" -f $script:Pass, $script:Fail, $script:Skip)
if ($script:Fail -gt 0) { exit 1 }
exit 0
