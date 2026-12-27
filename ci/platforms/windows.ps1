# WebKit WinCairo build script for native Windows build hosts (PowerShell 5+ / pwsh).
# Usually invoked by ci/platforms/windows.sh inside a `screen` session, but it can also
# be run directly on a Windows machine that cannot run GNU screen.
#
#   pwsh ci/platforms/windows.ps1 -Src C:\srv\webkit-browser\src `
#        -WorkDir C:\srv\webkit-browser -WebKitBuildDir C:\WebKit\WebKitBuild\Release
#
# Environment: SRC, WORKDIR, ARTIFACTS, RUN_ID, BUILD_TYPE, WEBKIT_SRC, WEBKIT_BUILD_DIR,
#              WEBKIT_LIBRARIES, SKIP_WEBKIT_BUILD, WEBKIT_ARGS.

param(
    [string]$Src = $env:SRC,
    [string]$WorkDir = $env:WORKDIR,
    [string]$Artifacts = $env:ARTIFACTS,
    [string]$RunId = $env:RUN_ID,
    [string]$BuildType = $(if ($env:BUILD_TYPE) { $env:BUILD_TYPE } else { 'Release' }),
    [string]$WebKitSrc = $env:WEBKIT_SRC,
    [string]$WebKitBuildDir = $env:WEBKIT_BUILD_DIR,
    [string]$WebKitLibraries = $env:WEBKIT_LIBRARIES,
    [string]$WebKitArgs = $(if ($env:WEBKIT_ARGS) { $env:WEBKIT_ARGS } else { '--release --cmakeargs=-DENABLE_API_TESTS=OFF --cmakeargs=-DENABLE_LAYOUT_TESTS=OFF --cmakeargs=-DENABLE_CONTENT_EXTENSIONS=ON --cmakeargs=-DENABLE_JIT=ON --cmakeargs=-DENABLE_DFG_JIT=ON --cmakeargs=-DENABLE_FTL_JIT=ON --cmakeargs=-DENABLE_WEBASSEMBLY=ON --cmakeargs=-DENABLE_WEBASSEMBLY_BBQJIT=ON --cmakeargs=-DENABLE_WEBASSEMBLY_OMGJIT=ON --cmakeargs=-DUSE_SKIA=ON --cmakeargs=-DDEVELOPER_MODE=OFF --cmakeargs=-DLTO_MODE=thin --cmakeargs=-DCMAKE_EXE_LINKER_FLAGS=/opt:lldltojobs=2 --cmakeargs=-DCMAKE_SHARED_LINKER_FLAGS=/opt:lldltojobs=2 --cmakeargs=-DCMAKE_MODULE_LINKER_FLAGS=/opt:lldltojobs=2' }),
    [string]$WebKitRef = $(if ($env:WEBKIT_REF) { $env:WEBKIT_REF } else { 'main' }),
    [string]$WebKitSha = $env:WEBKIT_SHA,
    [switch]$SkipWebKitBuild,
    [int]$Jobs = 0
)

$ErrorActionPreference = 'Stop'

if (-not $Src) { throw 'SRC (or -Src) is required' }
if (-not $WorkDir) { $WorkDir = Split-Path -Parent $Src }
if (-not $Artifacts) { $Artifacts = Join-Path $WorkDir 'artifacts\windows' }
if (-not $RunId) { $RunId = 'local' }
if (-not $WebKitSrc) { $WebKitSrc = Join-Path $WorkDir 'webkit' }
if (-not $WebKitBuildDir) { $WebKitBuildDir = Join-Path $WebKitSrc "WebKitBuild\$BuildType" }
if (-not $WebKitLibraries) { $WebKitLibraries = Join-Path $WebKitSrc 'WebKitLibraries\win' }
if ($Jobs -le 0) { $Jobs = [Environment]::ProcessorCount }
if ($env:SKIP_WEBKIT_BUILD -eq '1') { $SkipWebKitBuild = $true }

$BrowserBuildDir = Join-Path $WorkDir "build\windows-$BuildType"
Write-Host "[windows] src=$Src build=$BrowserBuildDir jobs=$Jobs"
Set-Location $Src

function Find-WinCairoDll {
    foreach ($sub in @('bin', 'bin64', 'bin32')) {
        $candidate = Join-Path $WebKitBuildDir "$sub\WebKit2.dll"
        if (Test-Path $candidate) { return (Split-Path -Parent $candidate) }
    }
    return $null
}

# ---------------------------------------------------------------------------
# Step 1: WebKit WinCairo from the WebKit source repository (no Chromium fallback).
# The checkout and WebKitBuild are reusable between runs: fetch upstream updates with git,
# apply compatibility patches and let build-webkit rebuild incrementally. build-webkit is
# skipped when the marker matches (same revision, flags and patches) and WebKit2.dll exists.
# ---------------------------------------------------------------------------
$winCairoBinDir = $null
if ($SkipWebKitBuild) {
    $winCairoBinDir = Find-WinCairoDll
    Write-Host "[windows] SKIP_WEBKIT_BUILD=1: using existing WinCairo build in $winCairoBinDir"
} else {
    if (-not (Test-Path (Join-Path $WebKitSrc '.git'))) {
        Write-Host "[windows] cloning upstream WebKit into $WebKitSrc"
        git clone --depth 1 --branch $WebKitRef https://github.com/WebKit/WebKit.git $WebKitSrc
        if ($LASTEXITCODE -ne 0) { throw 'git clone WebKit failed' }
    }
    $currentSha = (& git -C $WebKitSrc rev-parse HEAD 2>$null | Select-Object -First 1)
    if ($WebKitSha -and $currentSha -eq $WebKitSha) {
        Write-Host "[windows] upstream WebKit checkout is current ($currentSha)"
    } else {
        $wanted = if ($WebKitSha) { $WebKitSha } else { $WebKitRef }
        Write-Host "[windows] pulling upstream WebKit updates ($currentSha -> $wanted)"
        if ($WebKitSha) {
            git -C $WebKitSrc fetch --depth 1 origin $WebKitSha
            if ($LASTEXITCODE -ne 0) { git -C $WebKitSrc fetch --depth 1 origin $WebKitRef }
        } else {
            git -C $WebKitSrc fetch --depth 1 origin $WebKitRef
        }
        if ($LASTEXITCODE -ne 0) { throw 'git fetch WebKit failed' }
        git -C $WebKitSrc reset --hard FETCH_HEAD
        if ($LASTEXITCODE -ne 0) { throw 'git reset WebKit failed' }
        Write-Host "[windows] upstream WebKit is now $(& git -C $WebKitSrc rev-parse --short HEAD)"
    }

    # Upstream WebKit main (Dec 2026) does not compile with ENABLE_CONTENT_EXTENSIONS on
    # WinCairo: Data(std::span<const Latin1Character>) is ambiguous with the USE(CURL)
    # Data constructors under clang-cl. Pass the span through asBytes() until upstream fixes it.
    $contentRuleList = Join-Path $WebKitSrc 'Source\WebKit\UIProcess\API\APIContentRuleListStore.cpp'
    if (Test-Path $contentRuleList) {
        $sourceText = [System.IO.File]::ReadAllText($contentRuleList)
        $broken = 'WebKit::NetworkCache::Data(sourceJSON.span8())'
        if ($sourceText.Contains($broken)) {
            Write-Host '[windows] applying upstream compile fix: APIContentRuleListStore.cpp (asBytes for span8)'
            [System.IO.File]::WriteAllText($contentRuleList, $sourceText.Replace($broken, 'WebKit::NetworkCache::Data(asBytes(sourceJSON.span8()))'))
        }
    }

    # Upstream WebKit main (Dec 2026) does not link with ENABLE_CONTENT_EXTENSIONS on WinCairo:
    # API::ContentRuleListStore's default constructor calls defaultStorePath(), but that member
    # is defined only in Cocoa/APIContentRuleListStoreCocoa.mm. Add a Windows definition that
    # uses the local user storage directory (as WKWebsiteDataStore does). This only runs while
    # the .cpp has no definition yet, so it is idempotent and skips itself once upstream adds one.
    if (Test-Path $contentRuleList) {
        $sourceText = [System.IO.File]::ReadAllText($contentRuleList)
        $anchor = "namespace API {`nusing namespace WebKit::NetworkCache;`nusing namespace FileSystem;`n"
        if (-not $sourceText.Contains('ContentRuleListStore::defaultStorePath()') -and $sourceText.Contains($anchor)) {
            Write-Host '[windows] applying upstream link fix: APIContentRuleListStore.cpp (WinCairo defaultStorePath)'
            $definition = "#if OS(WINDOWS)`nWTF::String ContentRuleListStore::defaultStorePath()`n{`n    return pathByAppendingComponent(localUserSpecificStorageDirectory(), `"ContentRuleListStore`"_s);`n}`n#endif`n"
            [System.IO.File]::WriteAllText($contentRuleList, $sourceText.Replace($anchor, $anchor + "`n" + $definition))
        }
    }

    $patchId = 'none'
    if (Test-Path $contentRuleList) { $patchId = (Get-FileHash -Algorithm SHA256 $contentRuleList).Hash }
    $headSha = (& git -C $WebKitSrc rev-parse HEAD 2>$null | Select-Object -First 1)
    $buildId = "$headSha|$WebKitArgs|$patchId"
    $marker = Join-Path $WebKitBuildDir '.gwb-webkit-build-id'
    $rawMarker = if (Test-Path $marker) { Get-Content -Raw $marker } else { '' }
    $markerValue = if ($rawMarker) { $rawMarker.Trim() } else { '' }
    if ((Find-WinCairoDll) -and (Test-Path $marker) -and $markerValue -eq $buildId) {
        Write-Host "[windows] WinCairo build is up to date ($headSha); skipping build-webkit"
    } else {
        # Upstream WebKit (Source/cmake/WebKitCommon.cmake) writes the build identity variables
        # (CMAKE_BUILD_TYPE, PORT, DEVELOPER_MODE, ...) to .webkit-config-stamp and refuses to
        # reconfigure an existing build tree when one changed. build-webkit always passes
        # -DDEVELOPER_MODE=ON, so switching to production ThinLTO with a later
        # -DDEVELOPER_MODE=OFF on a cached tree needs a clean build directory. Delete its
        # contents (cache, CMakeFiles, ninja files, generated files, old outputs, stamp and
        # marker) except vcpkg_installed; the checkout and vcpkg packages stay.
        $wantDevMode = if ($WebKitArgs -match '-DDEVELOPER_MODE=OFF') { 'OFF' } else { 'ON' }
        $hadDevMode = $null
        $identityStamp = Join-Path $WebKitBuildDir '.webkit-config-stamp'
        $cmakeCache = Join-Path $WebKitBuildDir 'CMakeCache.txt'
        foreach ($identityFile in @($identityStamp, $cmakeCache)) {
            if (-not (Test-Path $identityFile)) { continue }
            # -D values not declared as a cache option are stored as :UNINITIALIZED, so match any type.
            $identityPattern = if ($identityFile -eq $identityStamp) { '^DEVELOPER_MODE=' } else { '^DEVELOPER_MODE:' }
            $identityMatch = Select-String -Path $identityFile -Pattern $identityPattern | Select-Object -First 1
            if ($identityMatch) {
                $hadDevMode = $identityMatch.Line.Substring($identityMatch.Line.IndexOf('=') + 1).Trim()
                if ($hadDevMode) { break }
            }
        }
        if ($hadDevMode -and $hadDevMode -ne $wantDevMode) {
            Write-Host "[windows] build tree was configured with DEVELOPER_MODE=$hadDevMode; deleting its contents except vcpkg_installed to switch to DEVELOPER_MODE=$wantDevMode (full WebKit rebuild)"
            Get-ChildItem -LiteralPath $WebKitBuildDir -Force -ErrorAction SilentlyContinue |
                Where-Object { $_.Name -ne 'vcpkg_installed' } |
                Remove-Item -Recurse -Force -ErrorAction SilentlyContinue
        }

        # Upstream WebKit requires vcpkg on Windows.
        $vcpkg = $null
        foreach ($candidate in @($env:VCPKG_ROOT, $env:VCPKG_INSTALLATION_ROOT, 'C:\vcpkg')) {
            if ($candidate -and (Test-Path (Join-Path $candidate 'scripts\buildsystems\vcpkg.cmake')) -and (Test-Path (Join-Path $candidate 'vcpkg.exe'))) { $vcpkg = $candidate; break }
        }
        if (-not $vcpkg) {
            Write-Host '[windows] vcpkg not found; bootstrapping C:\vcpkg'
            if (-not (Test-Path 'C:\vcpkg\.git')) { git clone --depth 1 https://github.com/microsoft/vcpkg.git C:\vcpkg }
            & 'C:\vcpkg\bootstrap-vcpkg.bat' -disableMetrics
            $vcpkg = 'C:\vcpkg'
        }
        $env:VCPKG_ROOT = $vcpkg
        Write-Host "[windows] VCPKG_ROOT=$vcpkg"

        # XAMPP Perl first (as in upstream Windows docs) and clang-cl for the WebKit build.
        foreach ($dir in @('C:\xampp\perl\bin', 'C:\xampp\apache\bin', 'C:\Program Files\LLVM\bin', 'C:\Program Files (x86)\LLVM\bin')) {
            if (Test-Path $dir) { $env:PATH = "$dir;$env:PATH" }
        }
        $env:WEBKIT_LIBRARIES = $WebKitLibraries
        $env:CC = 'clang-cl'
        $env:CXX = 'clang-cl'

        Write-Host "[windows] building upstream WebKit Windows port (perl Tools/Scripts/build-webkit $WebKitArgs) -- incremental when a previous build tree exists"
        Push-Location $WebKitSrc
        try {
            $buildScript = Join-Path $WebKitSrc 'Tools\Scripts\build-webkit'
            $argsList = $WebKitArgs -split '\s+' | Where-Object { $_ }
            & perl $buildScript @argsList
            if ($LASTEXITCODE -ne 0) { throw "build-webkit failed with exit code $LASTEXITCODE" }
        } finally {
            Pop-Location
            Remove-Item Env:CC -ErrorAction SilentlyContinue
            Remove-Item Env:CXX -ErrorAction SilentlyContinue
        }
        New-Item -ItemType Directory -Force -Path $WebKitBuildDir | Out-Null
        Set-Content -Path $marker -Value $buildId -NoNewline
    }
    $winCairoBinDir = Find-WinCairoDll
}

if (-not $winCairoBinDir) {
    throw "WinCairo build output not found under $WebKitBuildDir (expected bin\WebKit2.dll; older trees used bin64\WebKit2.dll)"
}

# ---------------------------------------------------------------------------
# Step 2: build the browser against WinCairo.
# ---------------------------------------------------------------------------
$env:WEBKIT_LIBRARIES = $WebKitLibraries
$env:WEBKIT_WINCAIRO_ROOT = $WebKitBuildDir

$projectScript = Join-Path $Src 'scripts\build-windows.ps1'
if (Test-Path $projectScript) {
    Write-Host "[windows] using scripts\build-windows.ps1"
    & $projectScript -BuildDir $BrowserBuildDir -BuildType $BuildType -WebKitBuildDir $WebKitBuildDir -Jobs $Jobs
    if ($LASTEXITCODE -ne 0) { throw "scripts\build-windows.ps1 failed with exit code $LASTEXITCODE" }
} else {
    Write-Host '[windows] configuring with CMake'
    cmake -S $Src -B $BrowserBuildDir -DCMAKE_BUILD_TYPE=$BuildType `
        "-DWEBKIT_WINCAIRO_ROOT=$WebKitBuildDir" "-DWEBKIT_LIBRARIES=$WebKitLibraries"
    if ($LASTEXITCODE -ne 0) { throw 'cmake configure failed' }
    cmake --build $BrowserBuildDir --config $BuildType --parallel $Jobs
    if ($LASTEXITCODE -ne 0) { throw 'cmake build failed' }
}

$bin = Get-ChildItem -Path $BrowserBuildDir -Recurse -Filter 'webkit-browser.exe' -File -ErrorAction SilentlyContinue |
    Select-Object -First 1
if (-not $bin) { throw "webkit-browser.exe not found in $BrowserBuildDir" }
Write-Host "[windows] binary: $($bin.FullName)"

# ---------------------------------------------------------------------------
# Step 3: package binary + WinCairo runtime DLLs + resources.
# ---------------------------------------------------------------------------
New-Item -ItemType Directory -Force -Path $Artifacts | Out-Null
$stage = Join-Path ([System.IO.Path]::GetTempPath()) ("wb-stage-" + [guid]::NewGuid().ToString('N'))
$pkg = Join-Path $stage "webkit-browser-windows-$RunId"
New-Item -ItemType Directory -Force -Path (Join-Path $pkg 'bin') | Out-Null
Copy-Item $bin.FullName (Join-Path $pkg 'bin\webkit-browser.exe') -Force

foreach ($dir in @((Split-Path $bin.FullName), $winCairoBinDir)) {
    if ($dir -and (Test-Path $dir)) {
        Get-ChildItem -Path $dir -File -ErrorAction SilentlyContinue |
            Where-Object { $_.Extension -in @('.dll', '.exe', '.dat', '.pak') -and $_.Name -notmatch '^(MiniBrowser|TestWebKitAPI|WebKitTestRunner|DumpRenderTree|WebKitWebDriver|jsc)' } |
            ForEach-Object { Copy-Item $_.FullName (Join-Path $pkg 'bin') -Force -ErrorAction SilentlyContinue }
    }
}
$resources = Join-Path $Src 'resources'
if (Test-Path (Join-Path $resources 'content-blocker.json')) {
    New-Item -ItemType Directory -Force -Path (Join-Path $pkg 'resources') | Out-Null
    Copy-Item (Join-Path $resources 'content-blocker.json') (Join-Path $pkg 'resources') -Force
    if (Test-Path (Join-Path $resources 'filters')) {
        New-Item -ItemType Directory -Force -Path (Join-Path $pkg 'resources\filters') | Out-Null
        Get-ChildItem (Join-Path $resources 'filters') -File |
            Where-Object { $_.Extension -ne '.md' } |
            ForEach-Object { Copy-Item $_.FullName (Join-Path $pkg 'resources\filters') -Force }
    }
}
# Ship the Microsoft VC++ runtime DLLs next to the exe (app-local deployment): the WinCairo
# DLLs import MSVCP140/MSVCP140_2/VCRUNTIME140/VCRUNTIME140_1, so the package runs on Windows
# without the VC++ redistributable installed.
$vcCrtDir = $null
try {
    $vswhere = @("${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe", "$env:ProgramFiles\Microsoft Visual Studio\Installer\vswhere.exe") |
        Where-Object { $_ -and (Test-Path $_) } | Select-Object -First 1
    if ($vswhere) {
        $vsPath = & $vswhere -latest -property installationPath 2>$null | Select-Object -First 1
        $redistRoot = if ($vsPath) { Join-Path $vsPath 'VC\Redist\MSVC' } else { $null }
        if ($redistRoot -and (Test-Path $redistRoot)) {
            $vcCrtDir = Get-ChildItem -Path $redistRoot -Directory -ErrorAction SilentlyContinue |
                Sort-Object { [version]$_.Name } -Descending |
                ForEach-Object { Get-ChildItem -Path (Join-Path $_.FullName 'x64') -Directory -Filter 'Microsoft.VC*.CRT' -ErrorAction SilentlyContinue } |
                Select-Object -First 1 -ExpandProperty FullName
        }
    }
} catch { $vcCrtDir = $null }
if ($vcCrtDir) {
    Get-ChildItem -Path $vcCrtDir -Filter '*.dll' -File | ForEach-Object { Copy-Item $_.FullName (Join-Path $pkg 'bin') -Force }
    Write-Host "[windows] bundled VC++ runtime DLLs from $vcCrtDir"
}
# Fail instead of shipping a package that cannot start on a clean Windows install.
foreach ($dll in @('msvcp140.dll', 'msvcp140_2.dll', 'vcruntime140.dll', 'vcruntime140_1.dll')) {
    if (-not (Test-Path (Join-Path $pkg "bin\$dll"))) {
        throw "[windows] Microsoft VC++ runtime DLL $dll is missing from the package (looked in $(if ($vcCrtDir) { $vcCrtDir } else { 'the Visual Studio redistributable folder' }))"
    }
}
Set-Content -Path (Join-Path $pkg 'RUN_ID') -Value $RunId

$zip = Join-Path $Artifacts "webkit-browser-windows-$RunId.zip"
if (Test-Path $zip) { Remove-Item $zip -Force }
Compress-Archive -Path (Join-Path $pkg '*') -DestinationPath $zip
Remove-Item $stage -Recurse -Force -ErrorAction SilentlyContinue

$hash = (Get-FileHash -Algorithm SHA256 $zip).Hash.ToLower()
Set-Content -Path "$zip.sha256" -Value "$hash  $(Split-Path -Leaf $zip)"
Write-Host "[windows] artifacts:"
Get-ChildItem $Artifacts | Format-Table Name, Length -AutoSize | Out-String | Write-Host
Write-Host '[windows] done'
