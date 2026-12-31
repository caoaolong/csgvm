#requires -Version 5.1
<#
.SYNOPSIS
    从 RustFS 拉取 pig-boot.jar 到 tests 目录。
#>
[CmdletBinding()]
param(
    [string]$Destination = (Join-Path $PSScriptRoot 'pig-boot.jar')
)

$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'

$url = 'http://117.72.211.142:9000/x86-64/csgv/tests/pig-boot.jar'
$tempFile = "$Destination.download"

try {
    Write-Host '正在从 RustFS 下载 pig-boot.jar ...'
    Invoke-WebRequest -Uri $url -OutFile $tempFile -UseBasicParsing
    Move-Item -LiteralPath $tempFile -Destination $Destination -Force
    $size = (Get-Item -LiteralPath $Destination).Length
    Write-Host ("完成：" + $Destination + "（" + $size + " 字节）。")
}
finally {
    if (Test-Path -LiteralPath $tempFile) {
        Remove-Item -LiteralPath $tempFile -Force -ErrorAction SilentlyContinue
    }
}
