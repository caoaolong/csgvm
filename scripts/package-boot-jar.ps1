param(
    [ValidateSet('Plain', 'R1', 'R2', 'R3', 'all')]
    [string]$Level = 'all',
    [string]$Root = '',
    [switch]$Force,
    [switch]$RecompileLoader
)

# Windows PowerShell 5.1 (.NET Framework) 的 CompressionLevel.NoCompression 仍会写出
# method=8 的 deflate 块；Spring Boot 标准可执行 jar 的嵌套 lib 必须是 STORED(method=0)。
# 因此若在旧版 PowerShell 下运行且系统有 pwsh 7，则自动切换到 pwsh 7 执行。
if ($PSVersionTable.PSVersion.Major -lt 6) {
    $pwsh = Get-Command pwsh -ErrorAction SilentlyContinue
    if ($pwsh) {
        $a = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $PSCommandPath, '-Level', $Level)
        if ($Root) { $a += @('-Root', $Root) }
        if ($Force) { $a += '-Force' }
        if ($RecompileLoader) { $a += '-RecompileLoader' }
        & $pwsh.Source @a
        exit $LASTEXITCODE
    }
}

$ErrorActionPreference = 'Stop'
if (-not $Root) { $Root = Split-Path -Parent $PSScriptRoot }
$Root = [IO.Path]::GetFullPath($Root)
Set-Location $Root

Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem

$configs = @{
    R1 = @{ Sample = 'r1-minimal'; Main = 'demo.R1Application' }
    R2 = @{ Sample = 'r2-boot'; Main = 'demo.R2Application' }
    R3 = @{ Sample = 'r3-web'; Main = 'demo.R3Application' }
}

$jdk = 'C:\Program Files\Amazon Corretto\jdk17.0.20_10'
$javac = Join-Path $jdk 'bin\javac.exe'
if (-not (Test-Path -LiteralPath $javac)) {
    $javac = (Get-Command javac.exe).Source
}

function Get-RelativePath([string]$base, [string]$full) {
    $b = (Resolve-Path -LiteralPath $base).Path.TrimEnd('\', '/') + [IO.Path]::DirectorySeparatorChar
    $f = [IO.Path]::GetFullPath($full)
    if (-not $f.StartsWith($b, [StringComparison]::OrdinalIgnoreCase)) {
        throw "path outside base: $full"
    }
    return $f.Substring($b.Length).Replace('\', '/')
}

function Add-ZipFile([System.IO.Compression.ZipArchive]$zip, [string]$entryName,
                     [string]$sourcePath,
                     [System.IO.Compression.CompressionLevel]$level) {
    $entry = $zip.CreateEntry($entryName.Replace('\', '/'), $level)
    $entry.LastWriteTime = (Get-Item -LiteralPath $sourcePath).LastWriteTime
    $in = [IO.File]::OpenRead($sourcePath)
    try {
        $out = $entry.Open()
        try { $in.CopyTo($out) } finally { $out.Dispose() }
    } finally { $in.Dispose() }
}

function Add-ZipText([System.IO.Compression.ZipArchive]$zip, [string]$entryName,
                     [string]$text,
                     [System.IO.Compression.CompressionLevel]$level) {
    $entry = $zip.CreateEntry($entryName.Replace('\', '/'), $level)
    $entry.LastWriteTime = [DateTime]::Now
    $bytes = (New-Object System.Text.UTF8Encoding($false)).GetBytes($text)
    $out = $entry.Open()
    try { $out.Write($bytes, 0, $bytes.Length) } finally { $out.Dispose() }
}

function Add-ZipDirEntry([System.IO.Compression.ZipArchive]$zip, [string]$entryName,
                         [System.IO.Compression.CompressionLevel]$level) {
    $name = $entryName.Replace('\', '/').TrimEnd('/') + '/'
    $entry = $zip.CreateEntry($name, $level)
    $entry.LastWriteTime = [DateTime]::Now
}

function Add-ZipDirectory([System.IO.Compression.ZipArchive]$zip, [string]$sourceDir,
                          [string]$entryPrefix,
                          [System.IO.Compression.CompressionLevel]$level) {
    if (-not (Test-Path -LiteralPath $sourceDir)) { return }
    # Spring Boot 的类路径扫描依赖目录项（如 BOOT-INF/classes/demo/），只写 .class 文件时
    # Java 17 下 LaunchedURLClassLoader 找不到包资源，组件扫描会漏掉 @RestController。
    foreach ($d in Get-ChildItem -LiteralPath $sourceDir -Directory -Recurse | Sort-Object FullName) {
        $drel = Get-RelativePath $sourceDir $d.FullName
        $dname = if ([string]::IsNullOrEmpty($entryPrefix)) { $drel } else { $entryPrefix.TrimEnd('/') + '/' + $drel }
        Add-ZipDirEntry $zip ($dname.TrimEnd('/') + '/') $level
    }
    foreach ($f in Get-ChildItem -LiteralPath $sourceDir -Recurse -File | Sort-Object FullName) {
        $rel = Get-RelativePath $sourceDir $f.FullName
        $name = if ([string]::IsNullOrEmpty($entryPrefix)) { $rel } else { $entryPrefix.TrimEnd('/') + '/' + $rel }
        Add-ZipFile $zip $name $f.FullName $level
    }
}

function Ensure-SampleClasses([string]$sample) {
    $classesDir = Join-Path $Root "build\p5\$sample\classes"
    $srcDir = Join-Path $Root "examples\$sample\src\main\java"
    $resDir = Join-Path $Root "examples\$sample\src\main\resources"
    $mainClass = Join-Path $classesDir 'demo\Application.class'
    $marker = Join-Path $classesDir '.packaged'
    if ((Test-Path -LiteralPath $classesDir) -and -not $Force) {
        $hasClass = @(Get-ChildItem -LiteralPath $classesDir -Recurse -Filter *.class -File -ErrorAction SilentlyContinue).Count -gt 0
        if ($hasClass) { return $classesDir }
    }
    $bootJars = @(Get-ChildItem (Join-Path $Root 'build\springboot\jars') -Filter '*.jar' -File | Sort-Object Name | ForEach-Object { $_.FullName })
    $depJars = @(Get-ChildItem (Join-Path $Root 'build\deps\jars') -Filter '*.jar' -File | Sort-Object Name | ForEach-Object { $_.FullName })
    $cp = (@($classesDir) + $bootJars + $depJars) -join ';'
    $sources = @(Get-ChildItem -LiteralPath $srcDir -Recurse -Filter '*.java' -File | Sort-Object FullName | ForEach-Object { $_.FullName })
    if ($sources.Count -eq 0) { throw "no sources under $srcDir" }
    New-Item -ItemType Directory -Force $classesDir | Out-Null
    $javacArgs = @('-parameters', '-encoding', 'UTF-8', '-d', $classesDir, '-cp', $cp) + $sources
    & $javac @javacArgs
    if ($LASTEXITCODE -ne 0) { throw "javac failed for $sample" }
    if (Test-Path -LiteralPath $resDir) {
        foreach ($f in Get-ChildItem -LiteralPath $resDir -Recurse -File) {
            $rel = Get-RelativePath $resDir $f.FullName
            $dst = Join-Path $classesDir $rel
            New-Item -ItemType Directory -Force (Split-Path -Parent $dst) | Out-Null
            Copy-Item -LiteralPath $f.FullName -Destination $dst -Force
        }
    }
    return $classesDir
}

function Ensure-LoaderClasses {
    $loaderOut = Join-Path $Root 'build\tmp\loader-classes'
    $loaderSrc = Join-Path $Root 'java\spring-boot-3.0.13\spring-boot-project\spring-boot-tools\spring-boot-loader\src\main\java'
    $launcher = Join-Path $loaderOut 'org\springframework\boot\loader\JarLauncher.class'
    if ((Test-Path -LiteralPath $launcher) -and -not $RecompileLoader) { return $loaderOut }
    if (-not (Test-Path -LiteralPath $loaderSrc)) {
        throw "missing spring-boot-loader sources: $loaderSrc"
    }
    $coreJar = @(Get-ChildItem (Join-Path $Root 'build\deps\jars') -Filter 'spring-core-*.jar' -File | Sort-Object Name | ForEach-Object { $_.FullName })
    if ($coreJar.Count -eq 0) { throw 'missing spring-core jar under build\deps\jars' }
    New-Item -ItemType Directory -Force $loaderOut | Out-Null
    $sources = @(Get-ChildItem -LiteralPath $loaderSrc -Recurse -Filter '*.java' -File | Sort-Object FullName | ForEach-Object { $_.FullName })
    & $javac @('-encoding', 'UTF-8', '-cp', $coreJar[0], '-d', $loaderOut) + $sources
    if ($LASTEXITCODE -ne 0) { throw 'javac failed for spring-boot-loader' }
    return $loaderOut
}

function Write-ZipTextCompat([System.IO.Compression.ZipArchive]$zip, [string]$name, [string]$text) {
    Add-ZipText $zip $name $text ([System.IO.Compression.CompressionLevel]::Optimal)
}

function New-PlainJar([string]$classesDir, [string]$outJar, [string]$mainClass) {
    if (Test-Path -LiteralPath $outJar) { Remove-Item -LiteralPath $outJar -Force }
    New-Item -ItemType Directory -Force (Split-Path -Parent $outJar) | Out-Null
    $manifest = @(
        'Manifest-Version: 1.0',
        "Main-Class: $mainClass",
        ''
    ) -join "`r`n"
    $fs = [IO.File]::Open($outJar, [IO.FileMode]::Create, [IO.FileAccess]::ReadWrite)
    try {
        $zip = New-Object System.IO.Compression.ZipArchive($fs, [System.IO.Compression.ZipArchiveMode]::Create)
        try {
            Write-ZipTextCompat $zip 'META-INF/MANIFEST.MF' $manifest
            Add-ZipDirectory $zip $classesDir '' ([System.IO.Compression.CompressionLevel]::Optimal)
        } finally { $zip.Dispose() }
    } finally { $fs.Dispose() }
}

function New-BootFatJar([string]$sample, [string]$mainClass, [string]$classesDir, [string]$outJar) {
    if (Test-Path -LiteralPath $outJar) { Remove-Item -LiteralPath $outJar -Force }
    New-Item -ItemType Directory -Force (Split-Path -Parent $outJar) | Out-Null
    $loaderClasses = Ensure-LoaderClasses

    $bootJars = @(Get-ChildItem (Join-Path $Root 'build\springboot\jars') -Filter '*.jar' -File |
        Where-Object { $_.Name -notmatch '^spring-boot-actuator' } |
        Sort-Object Name | ForEach-Object { $_.FullName })
    $depJars = @(Get-ChildItem (Join-Path $Root 'build\deps\jars') -Filter '*.jar' -File |
        Where-Object { $_.Name -notmatch '^(log4j-|groovy|jetty-|websocket-|spring-security-)' } | Sort-Object Name | ForEach-Object { $_.FullName })
    # csgc 产物未运行 Spring Boot 注解处理器，缺少 spring-autoconfigure-metadata.properties，
    # 导致 Log4J2MetricsAutoConfiguration 等条件类在缺 log4j-api 时被提前求值并失败。
    # 单独放一个只含元数据的嵌套 jar，AutoConfigurationMetadataLoader 会合并所有同名资源。
    $metaJar = Join-Path $Root 'build\tmp\spring-boot-autoconfigure-metadata.jar'
    $metaFs = [IO.File]::Open($metaJar, [IO.FileMode]::Create, [IO.FileAccess]::ReadWrite)
    try {
        $metaZip = New-Object System.IO.Compression.ZipArchive($metaFs, [System.IO.Compression.ZipArchiveMode]::Create)
        try {
            Write-ZipTextCompat $metaZip 'META-INF/spring-autoconfigure-metadata.properties' (
                "org.springframework.boot.actuate.autoconfigure.metrics.Log4J2MetricsAutoConfiguration.ConditionalOnClass=org.apache.logging.log4j.LogManager`n")
        } finally { $metaZip.Dispose() }
    } finally { $metaFs.Dispose() }
    $libJars = @($bootJars + @($metaJar) + $depJars)

    $manifest = @(
        'Manifest-Version: 1.0',
        'Main-Class: org.springframework.boot.loader.JarLauncher',
        "Start-Class: $mainClass",
        'Spring-Boot-Version: 3.0.13',
        'Spring-Boot-Classes: BOOT-INF/classes/',
        'Spring-Boot-Lib: BOOT-INF/lib/',
        ''
    ) -join "`r`n"

    $fs = [IO.File]::Open($outJar, [IO.FileMode]::Create, [IO.FileAccess]::ReadWrite)
    try {
        $zip = New-Object System.IO.Compression.ZipArchive($fs, [System.IO.Compression.ZipArchiveMode]::Create)
        try {
            Write-ZipTextCompat $zip 'META-INF/MANIFEST.MF' $manifest
            # Spring Boot 可执行 jar 的 launcher 类位于 jar 根目录。
            Add-ZipDirectory $zip $loaderClasses '' ([System.IO.Compression.CompressionLevel]::Optimal)
            # Spring Boot JarLauncher 通过 BOOT-INF/classes/ 目录项发现应用类归档根，必须显式写入。
            Add-ZipDirEntry $zip 'BOOT-INF/classes/' ([System.IO.Compression.CompressionLevel]::Optimal)
            # 应用类与资源。
            Add-ZipDirectory $zip $classesDir 'BOOT-INF/classes' ([System.IO.Compression.CompressionLevel]::Optimal)
            # 嵌套依赖 jar：Spring Boot loader 要求 STORED（NoCompression 在 pwsh 7/.NET 上生成 method=0）。
            $idx = @()
            foreach ($jar in $libJars) {
                $name = Split-Path -Leaf $jar
                Add-ZipFile $zip ("BOOT-INF/lib/" + $name) $jar ([System.IO.Compression.CompressionLevel]::NoCompression)
                $idx += "- `"BOOT-INF/lib/$name`""
            }
            Write-ZipTextCompat $zip 'BOOT-INF/classpath.idx' (($idx -join "`n") + "`n")
        } finally { $zip.Dispose() }
    } finally { $fs.Dispose() }
}

$levels = if ($Level -eq 'all') { @('Plain', 'R1', 'R2', 'R3') } else { @($Level) }
$built = @()

foreach ($lvl in $levels) {
    if ($lvl -eq 'Plain') {
        $plainSrcDir = Join-Path $Root 'build\tmp\plain-src\demo'
        $plainClasses = Join-Path $Root 'build\tmp\plain-classes'
        New-Item -ItemType Directory -Force $plainSrcDir, $plainClasses | Out-Null
        $plainSrc = Join-Path $plainSrcDir 'PlainHello.java'
        $plainCode = @'
package demo;
public class PlainHello {
    public static void main(String[] args) {
        System.out.println("PLAIN_OK hello-jar");
    }
}
'@
        [IO.File]::WriteAllText($plainSrc, $plainCode, (New-Object System.Text.UTF8Encoding($false)))
        $csgc = Join-Path $Root 'build\csgc.exe'
        $compiled = $false
        if (Test-Path -LiteralPath $csgc) {
            & $csgc $plainSrc -d $plainClasses | Out-Null
            if ($LASTEXITCODE -eq 0 -and (Test-Path -LiteralPath (Join-Path $plainClasses 'demo\PlainHello.class'))) {
                $compiled = $true
            }
        }
        if (-not $compiled) {
            New-Item -ItemType Directory -Force $plainClasses | Out-Null
            & $javac -encoding UTF-8 -d $plainClasses $plainSrc
            if ($LASTEXITCODE -ne 0) { throw 'failed to compile PlainHello.java' }
        }
        $outJar = Join-Path $Root 'build\p5\plain-hello.jar'
        New-PlainJar $plainClasses $outJar 'demo.PlainHello'
        $built += $outJar
        "built $outJar"
        continue
    }
    $cfg = $configs[$lvl]
    $classesDir = Ensure-SampleClasses $cfg.Sample
    $outJar = Join-Path $Root ("build\p5\$($cfg.Sample)\$($cfg.Sample).jar")
    New-BootFatJar $cfg.Sample $cfg.Main $classesDir $outJar
    $built += $outJar
    $mb = [math]::Round((Get-Item -LiteralPath $outJar).Length / 1MB, 1)
    "built $outJar (${mb} MB)"
}

$built | Set-Content -LiteralPath (Join-Path $Root 'build\p5\jar-fixtures.txt') -Encoding UTF8



