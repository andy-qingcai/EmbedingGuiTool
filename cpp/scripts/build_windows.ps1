# Configure, build and test EGT-CPP on Windows x64.
#
# Usage (from a "x64 Native Tools Command Prompt for VS 2022" or after
# installing Visual Studio's C++ workload):
#   powershell -ExecutionPolicy Bypass -File cpp/scripts/build_windows.ps1
#   powershell -ExecutionPolicy Bypass -File cpp/scripts/build_windows.ps1 -RunDemo
#
# Set QT_ROOT_DIR (or pass -QtPrefix) to the MSVC Qt kit, for example
# C:\Qt\6.8.0\msvc2022_64. Qt Serial Port must be installed for that kit.
param(
    [string]$QtPrefix = $env:QT_ROOT_DIR,
    [string]$BuildDir = "",
    [switch]$RunDemo,
    [switch]$SkipTests
)

$ErrorActionPreference = "Stop"

$Root = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
if ([string]::IsNullOrWhiteSpace($BuildDir)) {
    $BuildDir = Join-Path $Root "build"
}
if ([string]::IsNullOrWhiteSpace($QtPrefix)) {
    throw "QtPrefix is empty. Pass -QtPrefix <Qt dir> or set QT_ROOT_DIR (for example C:\Qt\6.8.0\msvc2022_64)."
}
if (-not (Test-Path $QtPrefix)) {
    throw "QtPrefix does not exist: $QtPrefix"
}

Write-Host "Configuring $BuildDir against $QtPrefix"
& cmake -S $Root -B $BuildDir -A x64 -DCMAKE_PREFIX_PATH="$QtPrefix"
if ($LASTEXITCODE -ne 0) { throw "cmake configure failed" }

Write-Host "Building Release"
& cmake --build $BuildDir --config Release --parallel
if ($LASTEXITCODE -ne 0) { throw "cmake build failed" }

if (-not $SkipTests) {
    Write-Host "Running tests (POSIX-shell-only tests skip on Windows)"
    & ctest --test-dir $BuildDir -C Release --output-on-failure
    if ($LASTEXITCODE -ne 0) { throw "ctest failed" }
}

$Exe = Join-Path $BuildDir "Release\egt_cpp.exe"
if (-not (Test-Path $Exe)) {
    throw "egt_cpp.exe not found at $Exe"
}
Write-Host "Built $Exe"
Write-Host "Run without hardware: $Exe --demo"
if ($RunDemo) {
    & $Exe --demo
}
