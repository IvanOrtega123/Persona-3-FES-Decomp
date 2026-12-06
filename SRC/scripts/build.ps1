# Configures, builds and tests from a plain PowerShell prompt by loading the
# Visual Studio x64 developer environment (which also provides CMake and Ninja).
#
#   ./scripts/build.ps1                      # Debug build + tests
#   ./scripts/build.ps1 -Preset windows-msvc-release
#   ./scripts/build.ps1 -NoTest
param(
    [string]$Preset = "windows-msvc-debug",
    [switch]$NoTest
)
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot

$vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
if (-not (Test-Path $vswhere)) { throw "vswhere.exe not found; install Visual Studio 2022 or later with the C++ workload." }
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw "No Visual Studio installation with the x64 C++ tools was found." }
$vcvars = Join-Path $vs "VC\Auxiliary\Build\vcvars64.bat"

$steps = "cmake --preset $Preset && cmake --build --preset $Preset"
if (-not $NoTest) { $steps += " && ctest --preset $Preset" }
cmd /c "`"$vcvars`" >nul && cd /d `"$root`" && $steps"
exit $LASTEXITCODE
