[CmdletBinding()]
param([Parameter(Mandatory)][string]$Binary)

$ErrorActionPreference = 'Stop'
# 核心始终输出 UTF-8；从某些终端启动 pwsh 时，默认编码可能是系统 ANSI。
[Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)
$Root = Split-Path -Parent $PSScriptRoot
$Tmp = Join-Path $Root ('build\dltest-' + [Guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Force $Tmp | Out-Null
$pythonCmd = Get-Command python, python3 -ErrorAction SilentlyContinue | Select-Object -First 1
if (-not $pythonCmd) { throw '下载器离线测试需要 Python（仅用于 mock CDN）' }
$Python = $pythonCmd.Source
$servers = @()
$script:Pass = 0

function Check([bool]$Ok, [string]$Name) {
    if (-not $Ok) { throw "FAIL $Name" }
    $script:Pass++
    Write-Host "  PASS $Name" -ForegroundColor Green
}

function Free-Port {
    $listener = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback, 0)
    $listener.Start()
    $port = ([Net.IPEndPoint]$listener.LocalEndpoint).Port
    $listener.Stop()
    return $port
}

function Start-Mock([int]$Port, [int]$DelayMs = 0) {
    $args = @("$Root\tests\mock_cdn.py", '--port', "$Port")
    if ($DelayMs) { $args += '--delay-ms', "$DelayMs" }
    $p = Start-Process -FilePath $Python -ArgumentList $args -PassThru -WindowStyle Hidden `
        -RedirectStandardOutput "$Tmp\mock-$Port.log" -RedirectStandardError "$Tmp\mock-$Port.err"
    $script:servers += $p
    for ($i = 0; $i -lt 40; $i++) {
        try {
            $client = [Net.Sockets.TcpClient]::new()
            $client.Connect('127.0.0.1', $Port)
            $client.Dispose()
            return
        } catch {
            if ($null -ne $client) { $client.Dispose() }
            Start-Sleep -Milliseconds 150
        }
    }
    throw "mock CDN $Port 未能启动"
}

function Run-Downloader([string[]]$Arguments, [string]$Log) {
    & $Binary @Arguments *> $Log
    return $LASTEXITCODE
}

function Assert-Zip([string]$Path) {
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $zip = [IO.Compression.ZipFile]::OpenRead($Path)
    $zip.Dispose()
}

try {
    Write-Host '== C++ 下载核心（Windows 离线 mock CDN） =='
    $port = Free-Port
    Start-Mock $port
    $base = "http://127.0.0.1:$port"
    $mc = "$Tmp\qtdl-中文 目录"
    $common = @('--mc-dir', $mc, '--version', '26.3', '--base-url', $base, '--jobs', '3', '--limit', '2')
    $rc = Run-Downloader (@($common) + @('--components', 'jar,libraries,assets,runtime')) "$Tmp\qtdl.log"
    if ($rc -ne 0) { Get-Content "$Tmp\qtdl.log"; throw "下载器退出码 $rc" }
    Assert-Zip "$mc\versions\26.3\26.3.jar"
    Check $true '下载完成：client.jar 是有效 zip'
    Check ((Get-Content "$mc\libraries\mock\lib\1.0\lib-1.0.jar" -Raw) -match 'MOCK-LIBRARY-JAR') 'library 内容原样落盘'
    Check (Test-Path "$mc\runtime\java-runtime-epsilon\bin\java" -PathType Leaf) 'JRE bin/java 落盘'
    Check (@(Get-ChildItem "$mc\assets\objects" -Recurse -File).Count -gt 0) '资产按 hash 存到 objects'
    $downloadLog = Get-Content "$Tmp\qtdl.log" -Raw
    Check ($downloadLog.Contains('"stage":"libraries"') -and $downloadLog.Contains('"stage":"assets"')) '进度覆盖多个阶段'

    Remove-Item "$mc\libraries\mock\lib\1.0\lib-1.0.jar" -Force
    Set-Content "$mc\versions\26.3\26.3.jar" 'broken' -NoNewline
    $rc = Run-Downloader @('--mc-dir', $mc, '--version', '26.3', '--base-url', $base, '--jobs', '3', '--limit', '2', '--components', 'jar,libraries,assets', '--verify') "$Tmp\verify.log"
    Check ($rc -eq 0) '校验模式执行成功'
    Check ((Get-Content "$mc\libraries\mock\lib\1.0\lib-1.0.jar" -Raw) -match 'MOCK-LIBRARY-JAR') '校验：缺的库文件被补回'
    Assert-Zip "$mc\versions\26.3\26.3.jar"
    Check $true '校验：坏掉的 client.jar 重新可用'
    Check ((Get-Content "$Tmp\verify.log" -Raw) -match '检查 .*项，异常 ') '校验：输出汇总行'

    $rc = Run-Downloader @('--mc-dir', $mc, '--version', '26.3', '--base-url', $base, '--jobs', '3', '--limit', '2', '--components', 'jar,libraries,assets', '--verify') "$Tmp\verify2.log"
    Check ($rc -eq 0 -and (Get-Content "$Tmp\verify2.log" -Raw).Contains('异常 0')) '校验：干净目录报告 0 异常'

    $rc = Run-Downloader @('--mc-dir', "$Tmp\meta", '--base-url', $base, '--list-versions') "$Tmp\list.log"
    Check ($rc -eq 0 -and (Get-Content "$Tmp\list.log" -Raw).Contains('26.3')) '正式版列表包含 26.3'
    $rc = Run-Downloader @('--mc-dir', "$Tmp\meta", '--base-url', $base, '--list-versions', '--snapshots') "$Tmp\list-snap.log"
    Check ($rc -eq 0 -and (Get-Content "$Tmp\list-snap.log" -Raw).Contains('26.4-snapshot-1')) '预览版列表包含 snapshot'
    $rc = Run-Downloader @('--mc-dir', "$Tmp\meta", '--base-url', $base, '--latest-snapshot') "$Tmp\latest.log"
    Check ($rc -eq 0 -and (Get-Content "$Tmp\latest.log" -Raw).Contains('26.4-snapshot-1')) '最新预览版读取正确'

    $slowPort = Free-Port
    Start-Mock $slowPort 1000
    $rc = Run-Downloader @('--mc-dir', "$Tmp\cancel", '--version', '26.3', '--base-url', "http://127.0.0.1:$slowPort", '--components', 'jar,libraries,assets', '--jobs', '2', '--limit', '1', '--cancel-after-ms', '1200') "$Tmp\cancel.log"
    Check ($rc -eq 4) '取消：返回取消退出码'
    Check ((Get-Content "$Tmp\cancel.log" -Raw).Contains('"stage":"cancelled"')) '取消：输出取消标记'
    Check (@(Get-ChildItem "$Tmp\cancel" -Recurse -Filter '*.part').Count -eq 0) '取消：不残留 .part'

    Write-Host "下载器自测通过：$script:Pass 项" -ForegroundColor Green
} finally {
    foreach ($p in $servers) {
        if ($p -and -not $p.HasExited) { Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue }
    }
    if ($env:MC264_KEEP -eq '1') { Write-Host "保留临时目录：$Tmp" }
    else { Remove-Item $Tmp -Recurse -Force -ErrorAction SilentlyContinue }
}
