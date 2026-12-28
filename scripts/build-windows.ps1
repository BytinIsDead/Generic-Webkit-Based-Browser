#requires -Version 5.1
<#
.SYNOPSIS
    Build WebKit Browser on Windows (SDL3 UI + the WebKit Windows port, WinCairo). SDL 3.4.22 is
    downloaded and built statically by CMake on the first configure.

.DESCRIPTION
    This script does NOT download or build WebKit. Build the WebKit Windows port (WinCairo) from
    source first; there is no Chromium/Blink fallback:

        git clone https://github.com/WebKit/WebKit.git C:\WebKit
        cd C:\WebKit
        # Follow https://docs.webkit.org/Ports/WindowsPort.html (XAMPP Perl, LLVM clang-cl,
        # vcpkg, Python + pywin32). In an "x64 Native Tools Command Prompt for VS 2022":
        perl Tools\Scripts\build-webkit --release  (long build; see ci/platforms/windows.sh)

    Use --release only (never Debug). CI also passes -DUSE_SKIA=ON, the JavaScriptCore JIT
    flags (-DENABLE_JIT=ON, -DENABLE_DFG_JIT=ON, -DENABLE_FTL_JIT=ON and the WebAssembly
    BBQ/OMG JIT flags) and the production ThinLTO flags (-DDEVELOPER_MODE=OFF
    -DLTO_MODE=thin, /opt:lldltojobs=2) through --cmakeargs. Current upstream defaults for x86_64 Windows already
    enable Skia and the JIT tiers; build-webkit forces DEVELOPER_MODE=ON, so
    DEVELOPER_MODE=OFF is needed to enable WebKit's clang-cl LTO branch. Upstream WebKit
    refuses to change DEVELOPER_MODE in an existing build tree; delete everything in
    C:\WebKit\WebKitBuild\Release except vcpkg_installed before reconfiguring with it.

    The build output lives under C:\WebKit\WebKitBuild\Release (set WEBKIT_WINCAIRO_ROOT to that
    folder). Current upstream WebKit copies the public C API headers to WebKit\Headers\WebKit\*.h,
    the import library to lib\WebKit2.lib and the runtime DLLs/helper processes to bin\; older
    trees used include\WebKit\*.h with lib64 and bin64.

.PARAMETER WebKitBuildDir
    The WinCairo build output directory (contains WebKit\Headers\WebKit and lib\WebKit2.lib, or the older include\WebKit with lib64\WebKit2.lib).
    Defaults to $env:WEBKIT_WINCAIRO_ROOT or C:\WebKit\WebKitBuild\Release.

.PARAMETER BuildDir
    CMake build directory (default: build-cmake in the repository root).

.PARAMETER BuildType
    Release or RelWithDebInfo or Debug (default: Release).

.PARAMETER Run
    Start webkit-browser.exe after a successful build.

.EXAMPLE
    .\scripts\build-windows.ps1 -WebKitBuildDir C:\WebKit\WebKitBuild\Release
#>
param(
    [string]$WebKitBuildDir = $(if ($env:WEBKIT_WINCAIRO_ROOT) { $env:WEBKIT_WINCAIRO_ROOT } else { "C:\WebKit\WebKitBuild\Release" }),
    [string]$BuildDir = "",
    [string]$BuildType = "Release",
    [int]$Jobs = 0,
    [switch]$Run
)

$ErrorActionPreference = "Stop"

$Root = Split-Path -Parent $PSScriptRoot
if (-not $BuildDir) { $BuildDir = Join-Path $Root "build-cmake" }
if ($Jobs -le 0) { $Jobs = [Environment]::ProcessorCount }

function Fail([string]$Message) {
    Write-Error "build-windows: $Message"
    exit 1
}

if (-not (Get-Command cmake -ErrorAction SilentlyContinue)) {
    Fail "cmake was not found in PATH. Install CMake >= 3.21 (https://cmake.org/download/) or run from a VS Developer PowerShell with CMake installed."
}
if (-not (Get-Command python -ErrorAction SilentlyContinue) -and -not (Get-Command python3 -ErrorAction SilentlyContinue)) {
    Fail "Python 3 was not found in PATH (used to embed resources\js\*.js). Install it from https://www.python.org/."
}

$WebKitBuildDir = $WebKitBuildDir.TrimEnd('\')
if (-not (Test-Path $WebKitBuildDir)) {
    Fail @"
WinCairo build directory '$WebKitBuildDir' does not exist.
Build the WebKit Windows port from source first (see docs/build-windows.md):
    git clone https://github.com/WebKit/WebKit.git C:\WebKit
    cd C:\WebKit
    perl Tools\Scripts\build-webkit --release
Then pass -WebKitBuildDir C:\WebKit\WebKitBuild\Release (or set WEBKIT_WINCAIRO_ROOT).
"@
}

# Locate the header folder (contains WebKit\WKBase.h) and the import library inside the build output.
$IncludeDir = ""
foreach ($Candidate in @((Join-Path $WebKitBuildDir "WebKit\Headers"), (Join-Path $WebKitBuildDir "include"), (Join-Path $WebKitBuildDir "Include"), $WebKitBuildDir)) {
    if (Test-Path (Join-Path $Candidate "WebKit\WKBase.h")) { $IncludeDir = $Candidate; break }
}
if (-not $IncludeDir) {
    Fail "Could not find WebKit\WKBase.h under '$WebKitBuildDir'. Make sure the upstream WinCairo build finished; upstream WebKit puts the headers in WebKit\Headers\WebKit."
}

$LibraryDir = ""
$WebKit2Lib = ""
foreach ($Candidate in @((Join-Path $WebKitBuildDir "lib"), (Join-Path $WebKitBuildDir "lib64"), $WebKitBuildDir)) {
    foreach ($Name in @("WebKit2.lib", "WebKit2CFLite.lib")) {
        $Path = Join-Path $Candidate $Name
        if (Test-Path $Path) { $WebKit2Lib = $Path; $LibraryDir = $Candidate; break }
    }
    if ($WebKit2Lib) { break }
}
if (-not $WebKit2Lib) {
    Fail "Could not find WebKit2.lib (or WebKit2CFLite.lib) under '$WebKitBuildDir'. Build WebKit WinCairo in Release mode first."
}

Write-Host "WinCairo headers : $IncludeDir"
Write-Host "WinCairo library : $WebKit2Lib"

$ConfigureArgs = @(
    "-S", $Root,
    "-B", $BuildDir,
    "-DCMAKE_BUILD_TYPE=$BuildType",
    "-DWEBKIT_WINCAIRO_INCLUDE_DIR=$IncludeDir",
    "-DWEBKIT_WINCAIRO_LIBRARY_DIR=$LibraryDir",
    "-DWB_BUILD_TESTS=ON"
)
& cmake @ConfigureArgs
if ($LASTEXITCODE -ne 0) { Fail "CMake configure failed (exit code $LASTEXITCODE). Check the WinCairo paths above." }

& cmake --build $BuildDir --config $BuildType --parallel $Jobs
if ($LASTEXITCODE -ne 0) { Fail "Build failed (exit code $LASTEXITCODE)." }

$Binary = Join-Path $BuildDir "$BuildType\webkit-browser.exe"
if (-not (Test-Path $Binary)) {
    $Alt = Join-Path $BuildDir "webkit-browser.exe"
    if (Test-Path $Alt) { $Binary = $Alt } else { Fail "Build finished but webkit-browser.exe was not found in $BuildDir." }
}

Write-Host ""
Write-Host "Built: $Binary"
Write-Host "Run it from the repository root (resources are read from resources\): `"$Binary`""

# The WebKit DLLs and helper processes must be found at runtime. Copy the WinCairo runtime next to
# the exe (without debug symbols) when it is not already on PATH.
$DllDir = $null
foreach ($BinName in @("bin", "bin64", "bin32")) {
    $CandidateDir = Join-Path (Split-Path -Parent $LibraryDir) $BinName
    if (Test-Path (Join-Path $CandidateDir "WebKit2.dll")) { $DllDir = $CandidateDir; break }
}
if ($DllDir -and (Test-Path $DllDir)) {
    Get-ChildItem -Path $DllDir -File -ErrorAction SilentlyContinue |
        Where-Object { $_.Extension -in @('.dll', '.exe', '.dat', '.pak') } | ForEach-Object {
        Copy-Item -Path $_.FullName -Destination (Split-Path -Parent $Binary) -Force
    }
    Write-Host "Copied WinCairo runtime files from $DllDir next to the executable."
}

if ($Run) {
    & $Binary
}
