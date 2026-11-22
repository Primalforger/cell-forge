# Build helper for CellForge (Windows).
# Always uses the native (Kitware) CMake so the MSVC Visual Studio generator
# is available, even though devkitPro MSYS2 cmake shadows the PATH.
#
# Usage:
#   powershell -ExecutionPolicy Bypass -File tools/build.ps1            # Release
#   powershell -ExecutionPolicy Bypass -File tools/build.ps1 -Config Debug

param(
    [ValidateSet("Release", "Debug")]
    [string]$Config = "Release",
    [switch]$CpuOnly
)

$ErrorActionPreference = "Stop"

$Root = Split-Path -Parent $PSScriptRoot
$CmakeBin = "D:\web_apps\ps3\downloads\tools\cmake\cmake-4.0.2-windows-x86_64\bin"
$CMake = Join-Path $CmakeBin "cmake.exe"
$CTest = Join-Path $CmakeBin "ctest.exe"
$Vcpkg = "D:\web_apps\ps3\vcpkg"

if (-not (Test-Path $CMake)) { throw "Native CMake not found at $CMake" }
if (-not (Test-Path $Vcpkg)) { throw "vcpkg not found at $Vcpkg" }

$env:VCPKG_ROOT = $Vcpkg
$ConfigKey = $Config.ToLower()
$Preset = if ($CpuOnly) { "windows-vs-cpu-only" } else { "windows-vs" }
$BuildPreset = "$Preset-$ConfigKey"

Push-Location $Root
try {
    if (-not (Test-Path "build\$Preset\CMakeCache.txt")) {
        & $CMake --preset $Preset
        if ($LASTEXITCODE -ne 0) { throw "cmake configure failed" }
    }

    & $CMake --build --preset $BuildPreset
    if ($LASTEXITCODE -ne 0) { throw "cmake build failed" }

    & $CMake --build --preset $BuildPreset --target cellforge
    if ($LASTEXITCODE -ne 0) { throw "cellforge build failed" }
    & $CMake --build --preset $BuildPreset --target cellforge_tests
    if ($LASTEXITCODE -ne 0) { throw "cellforge_tests build failed" }
    & $CTest --preset $BuildPreset --output-on-failure
    if ($LASTEXITCODE -ne 0) { throw "ctest failed" }
}
finally {
    Pop-Location
}