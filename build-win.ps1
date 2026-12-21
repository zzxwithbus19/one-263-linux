[CmdletBinding()]
param(
    [ValidateSet('Debug', 'Release')]
    [string]$Configuration = 'Release',
    [switch]$NativeOnly,
    [switch]$UiOnly,
    [switch]$Check,
    [switch]$Run
)

$ErrorActionPreference = 'Stop'
$Root = $PSScriptRoot
$Build = Join-Path $Root 'build'
New-Item -ItemType Directory -Force $Build | Out-Null

# 某些终端（尤其从 MSYS 启动 pwsh）不会继承全部 Windows 环境变量。
# NuGet 与 Visual Studio 探测都依赖这些值，缺失时按当前系统盘补齐。
$drive = [IO.Path]::GetPathRoot($Root).TrimEnd('\')
if ([string]::IsNullOrEmpty($drive)) { $drive = 'C:' }
$programFiles = if ($env:ProgramFiles) { $env:ProgramFiles } else { "$drive\Program Files" }
$programFilesX86 = if (${env:ProgramFiles(x86)}) { ${env:ProgramFiles(x86)} } else { "$drive\Program Files (x86)" }
$env:ProgramFiles = $programFiles
$env:ProgramW6432 = $programFiles
${env:ProgramFiles(x86)} = $programFilesX86
if (-not $env:CommonProgramFiles) { $env:CommonProgramFiles = "$programFiles\Common Files" }
if (-not ${env:CommonProgramFiles(x86)}) { ${env:CommonProgramFiles(x86)} = "$programFilesX86\Common Files" }
if (-not $env:CommonProgramW6432) { $env:CommonProgramW6432 = "$programFiles\Common Files" }
if (-not $env:ProgramData) { $env:ProgramData = "$drive\ProgramData" }
if (-not $env:ALLUSERSPROFILE) { $env:ALLUSERSPROFILE = $env:ProgramData }
if (-not $env:SystemDrive) { $env:SystemDrive = $drive }
if (-not $env:SystemRoot) { $env:SystemRoot = "$drive\Windows" }

function Invoke-Native {
    param([string]$File, [string[]]$Arguments)
    & $File @Arguments
    if ($LASTEXITCODE -ne 0) {
        throw "$File 失败，退出码 $LASTEXITCODE"
    }
}

function Initialize-Msvc {
    $vswhere = Join-Path $programFilesX86 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (-not (Test-Path $vswhere)) { throw "找不到 vswhere：$vswhere" }
    $vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if (-not $vs) { throw '没有找到带 x64 MSVC 工具的 Visual Studio / Build Tools' }
    $script:VsInstallation = $vs.Trim()
    $shell = Join-Path $script:VsInstallation 'Common7\Tools\Launch-VsDevShell.ps1'
    & $shell -Arch amd64 -HostArch amd64 -SkipAutomaticLocation
    # Ninja 需要英文的 /showIncludes 前缀来过滤头文件日志并解析依赖。
    $env:VSLANG = '1033'
    if (-not (Get-Command cl.exe -ErrorAction SilentlyContinue)) { throw 'MSVC 环境初始化失败：找不到 cl.exe' }

    $cmakeDir = Join-Path $script:VsInstallation 'Common7\IDE\CommonExtensions\Microsoft\CMake'
    $script:Cmake = Join-Path $cmakeDir 'CMake\bin\cmake.exe'
    $script:Ctest = Join-Path $cmakeDir 'CMake\bin\ctest.exe'
    $script:Ninja = Join-Path $cmakeDir 'Ninja\ninja.exe'
    foreach ($tool in @($script:Cmake, $script:Ctest, $script:Ninja)) {
        if (-not (Test-Path $tool)) { throw "Visual Studio 未安装 CMake / Ninja 组件：$tool" }
    }
}

function Build-Native {
    Initialize-Msvc
    $nativeBuild = Join-Path $Build 'win'
    $pwsh = Join-Path $PSHOME 'pwsh.exe'
    Invoke-Native $script:Cmake @(
        '-S', $Root, '-B', $nativeBuild, '-G', 'Ninja',
        "-DCMAKE_BUILD_TYPE=$Configuration",
        "-DCMAKE_MAKE_PROGRAM=$script:Ninja",
        "-DPWSH_EXECUTABLE=$pwsh"
    )
    Invoke-Native $script:Cmake @('--build', $nativeBuild, '--config', $Configuration)
}

function Find-Dotnet {
    $cmd = Get-Command dotnet -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }
    $candidate = Join-Path $programFiles 'dotnet\dotnet.exe'
    if (Test-Path $candidate) { return $candidate }
    throw '没有找到 .NET 11 SDK（dotnet）'
}

function Build-Ui {
    $dotnet = Find-Dotnet
    # 禁止复用可能由残缺环境启动的 MSBuild 节点，避免 NuGet 缓存旧的空目录。
    Invoke-Native $dotnet @('build', "$Root\ui\mc264.csproj", '-c', $Configuration, '--nologo', '-v', 'minimal', '-nr:false')
}

if (-not $UiOnly) { Build-Native }
if (-not $NativeOnly) { Build-Ui }

if ($Check) {
    if (-not $script:Ctest) { Initialize-Msvc }
    Invoke-Native $script:Ctest @('--test-dir', "$Build\win", '-C', $Configuration, '--output-on-failure')
}

if ($Run) {
    if ($NativeOnly) { throw '-Run 需要同时构建界面，请不要与 -NativeOnly 同用' }
    $dotnet = Find-Dotnet
    $env:MC264_CORE = "$Build\mc264-core.exe"
    & $dotnet "$Root\ui\bin\$Configuration\net11.0\mc264.dll"
    if ($LASTEXITCODE -ne 0) { throw "界面退出码 $LASTEXITCODE" }
}
