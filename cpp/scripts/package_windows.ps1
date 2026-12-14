# Build a self-contained Windows x64 package for EGT-CPP.
#
# Usage (from a Qt/MSVC developer shell or after setting QT_ROOT_DIR):
#   powershell -ExecutionPolicy Bypass -File cpp/scripts/package_windows.ps1
#   powershell -ExecutionPolicy Bypass -File cpp/scripts/package_windows.ps1 -SkipBuild
#
# Requirements: CMake >= 3.21, Visual Studio 2022 (Desktop C++), Qt 6.5+ with
# qtserialport, and windeployqt from the same Qt installation. The package is
# written to dist/EGT-CPP-windows-x64.zip; it is a separate artifact from the
# macOS .app/zip and must never be presented as a macOS build.
param(
    [string]$QtPrefix = $env:QT_ROOT_DIR,
    [string]$BuildDir = "",
    [string]$Dist = "",
    [switch]$SkipBuild
)

$ErrorActionPreference = "Stop"

$Root = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
if ([string]::IsNullOrWhiteSpace($BuildDir)) {
    $BuildDir = Join-Path $Root "build"
}
if ([string]::IsNullOrWhiteSpace($Dist)) {
    $Dist = Join-Path $Root "dist"
}
if ([string]::IsNullOrWhiteSpace($QtPrefix)) {
    throw "QtPrefix is empty. Pass -QtPrefix <Qt dir> or set QT_ROOT_DIR (for example C:\Qt\6.8.0\msvc2022_64)."
}
if (-not (Test-Path (Join-Path $QtPrefix "bin\windeployqt.exe"))) {
    throw "windeployqt.exe not found under $QtPrefix\bin. Point -QtPrefix at the MSVC Qt kit."
}

$Package = Join-Path $Dist "EGT-CPP-windows-x64"
$Exe = Join-Path $BuildDir "Release\egt_cpp.exe"

if (-not $SkipBuild) {
    Write-Host "Configuring $BuildDir"
    & cmake -S $Root -B $BuildDir -A x64 -DCMAKE_PREFIX_PATH="$QtPrefix"
    if ($LASTEXITCODE -ne 0) { throw "cmake configure failed" }

    Write-Host "Building Release"
    & cmake --build $BuildDir --config Release --parallel
    if ($LASTEXITCODE -ne 0) { throw "cmake build failed" }

    Write-Host "Running tests"
    & ctest --test-dir $BuildDir -C Release --output-on-failure
    if ($LASTEXITCODE -ne 0) { throw "ctest failed" }
}

if (-not (Test-Path $Exe)) {
    throw "egt_cpp.exe not found at $Exe. Build first or pass -SkipBuild only after a Release build."
}

if (Test-Path $Package) {
    Remove-Item -Recurse -Force $Package
}
New-Item -ItemType Directory -Path $Package | Out-Null
Copy-Item $Exe (Join-Path $Package "EGT-CPP.exe")

Write-Host "Deploying Qt runtime with windeployqt"
& (Join-Path $QtPrefix "bin\windeployqt.exe") --release --no-translations --compiler-runtime `
    (Join-Path $Package "EGT-CPP.exe")
if ($LASTEXITCODE -ne 0) { throw "windeployqt failed" }

$Zip = Join-Path $Dist "EGT-CPP-windows-x64.zip"
if (Test-Path $Zip) {
    Remove-Item -Force $Zip
}
Compress-Archive -Path $Package -DestinationPath $Zip
Write-Host "created $Zip"
