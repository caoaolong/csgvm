#requires -Version 5.1
<#
.SYNOPSIS
    还原 sdk/src 下的 Java 17 类库源码。

.DESCRIPTION
    从 Eclipse Temurin 下载最新的 JDK 17 (Windows x64) 压缩包，
    取出其中的 lib/src.zip 并解压到脚本所在目录的 src 子目录。
#>
[CmdletBinding()]
param(
    [string]$Destination = (Join-Path $PSScriptRoot 'src')
)

$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'

$apiUrl = 'https://api.adoptium.net/v3/assets/latest/17/hotspot?architecture=x64&image_type=jdk&os=windows&vendor=eclipse'
$tempRoot = Join-Path ([System.IO.Path]::GetTempPath()) ('csgvm-sdk-' + [System.Guid]::NewGuid().ToString('N'))
$jdkArchive = $null

try {
    Write-Host '正在查询 JDK 17 下载地址...'
    $assets = Invoke-RestMethod -Uri $apiUrl -UseBasicParsing
    $asset = $assets | Where-Object {
        $_.binary.package.name -like '*.zip' -and $_.binary.package.link
    } | Select-Object -First 1
    if (-not $asset) {
        throw '未能从 Adoptium API 获取 JDK 17 Windows x64 压缩包地址。'
    }

    New-Item -ItemType Directory -Path $tempRoot -Force | Out-Null
    $jdkZip = Join-Path $tempRoot $asset.binary.package.name

    Write-Host ("正在下载 " + $asset.binary.package.name + " ...")
    Invoke-WebRequest -Uri $asset.binary.package.link -OutFile $jdkZip -UseBasicParsing

    Add-Type -AssemblyName System.IO.Compression.FileSystem

    Write-Host '正在从 JDK 中提取 lib/src.zip ...'
    $jdkArchive = [System.IO.Compression.ZipFile]::OpenRead($jdkZip)
    $srcEntry = $jdkArchive.Entries | Where-Object {
        $_.FullName -match '(^|/)lib/src\.zip$'
    } | Select-Object -First 1
    if (-not $srcEntry) {
        throw '下载的 JDK 压缩包中未找到 lib/src.zip。'
    }

    $srcZip = Join-Path $tempRoot 'src.zip'
    [System.IO.Compression.ZipFileExtensions]::ExtractToFile($srcEntry, $srcZip, $true)
    $jdkArchive.Dispose()
    $jdkArchive = $null
    Remove-Item -LiteralPath $jdkZip -Force

    Write-Host '正在解压 Java 17 类库源码...'
    $extractDir = Join-Path $tempRoot 'src'
    [System.IO.Compression.ZipFile]::ExtractToDirectory($srcZip, $extractDir)

    $parentDir = Split-Path -Parent $Destination
    if (-not (Test-Path -LiteralPath $parentDir)) {
        New-Item -ItemType Directory -Path $parentDir -Force | Out-Null
    }
    if (Test-Path -LiteralPath $Destination) {
        Remove-Item -LiteralPath $Destination -Recurse -Force
    }
    Move-Item -LiteralPath $extractDir -Destination $Destination

    $javaCount = (Get-ChildItem -LiteralPath $Destination -Recurse -File -Filter '*.java' | Measure-Object).Count
    Write-Host ("完成：已将 Java 17 类库源码还原到 " + $Destination + "（" + $javaCount + " 个 .java 文件）。")
}
finally {
    if ($jdkArchive) {
        $jdkArchive.Dispose()
    }
    if (Test-Path -LiteralPath $tempRoot) {
        Remove-Item -LiteralPath $tempRoot -Recurse -Force -ErrorAction SilentlyContinue
    }
}
