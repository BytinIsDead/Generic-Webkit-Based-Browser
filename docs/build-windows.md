# Building and running WebKit Browser on Windows

On Windows the browser uses the **WebKit Windows port (WinCairo)** — the same WebKit engine as
the other platforms, built from source from the official WebKit repository. There is **no
Chromium/Blink fallback**: the Qt 6 Widgets chrome embeds a WinCairo `WKView` into its window
through `engine/windows/engine_wincairo.cpp` (WebKit C API).

The work happens in two stages:

1. **Build WebKit WinCairo from source** (long: from tens of minutes to a few hours depending on
   the machine — run it inside a `screen` session on an SSH build host; see `ci/README.md` and
   `ci/runner-setup.md`).
2. **Build WebKit Browser** against that WinCairo build output.

## 1. Build WebKit for Windows (WinCairo)

Prerequisites (Windows 10/11 x64), matching the upstream Windows port documentation
(https://docs.webkit.org/Ports/WindowsPort.html):

* Visual Studio 2022 with the **Desktop development with C++** workload (MSVC headers/libraries,
  Windows SDK). Upstream WebKit compiles with **clang-cl** (`CC=clang-cl`, `CXX=clang-cl`).
* Git for Windows, Python 3.11 with `pywin32`, CMake, Ninja, Ruby, gperf, LLVM (clang-cl) and
  XAMPP 8.1 (its Perl and Apache `bin` folders go first in `PATH`):

  ```powershell
  choco install -y python311 pywin32 gperf xampp-81 llvm ruby cmake ninja git
  python -m pip install pywin32
  git config --global core.autocrlf input
  ```
* **vcpkg** with `vcpkg.exe`; upstream `build-webkit` requires `VCPKG_ROOT`:

  ```powershell
  git clone https://github.com/microsoft/vcpkg.git C:\vcpkg
  C:\vcpkg\bootstrap-vcpkg.bat -disableMetrics
  $env:VCPKG_ROOT = 'C:\vcpkg'
  ```

  WebKit downloads and builds its C++ dependencies (ICU, Cairo/Skia, curl, OpenSSL, ...) through
  vcpkg using its manifest; the first configure takes a long time.
* Several GB of free disk space and a stable network connection.

In an **x64 Native Tools Command Prompt for VS 2022** (or after loading `vcvars64.bat`):

```bat
git clone https://github.com/WebKit/WebKit.git C:\WebKit
cd C:\WebKit

set VCPKG_ROOT=C:\vcpkg
set PATH=C:\xampp\perl\bin;C:\xampp\apache\bin;C:\Program Files\LLVM\bin;%PATH%
set CC=clang-cl
set CXX=clang-cl

REM Configure and build the current upstream Windows port (WinCairo) in Release mode.
perl Tools\Scripts\build-webkit --release ^
  --cmakeargs=-DENABLE_API_TESTS=OFF ^
  --cmakeargs=-DENABLE_LAYOUT_TESTS=OFF ^
  --cmakeargs=-DENABLE_CONTENT_EXTENSIONS=ON
```

CI passes the same three CMake arguments:

* `--cmakeargs=-DENABLE_API_TESTS=OFF --cmakeargs=-DENABLE_LAYOUT_TESTS=OFF` skip WebKit's own
test tools (TestWebKitAPI and WebKitTestRunner). This browser does not need them, and
`Tools/TestWebKitAPI/Tests/WTF/BitVector.cpp` does not compile with the current Windows SDK
(10.0.26100), where `rpcndr.h` defines `small` as a macro.
* `--cmakeargs=-DENABLE_CONTENT_EXTENSIONS=ON` compiles the WebKit content-extension engine so
  `WKUserContentExtensionStoreCompile` and `WKUserContentControllerAddUserContentFilter` work
  and the browser's uBlock Origin / EasyList rules block requests natively. Without it the
  WebKit build has no content filters and only the CSS fallback applies.

**Upstream fixes (automatic in CI):** current upstream `main` (December 2026) does not build
`Source/WebKit/UIProcess/API/APIContentRuleListStore.cpp` with `ENABLE_CONTENT_EXTENSIONS=ON` on
WinCairo in two places. `ci/platforms/windows.sh` and `ci/platforms/windows.ps1` apply both
fixes after every git update while the old text is present, and skip each of them by itself
once upstream has the fix.

* **Compile:** `error: ambiguous conversion for functional-style cast from
  'std::span<const Latin1Character>' to 'WebKit::NetworkCache::Data'`. The 8-bit branch passes
  the span directly to `NetworkCache::Data`; wrapping it in `asBytes()` (as the 16-bit branch
  next to it does) fixes the compile. For a manual build, change
  `WebKit::NetworkCache::Data(sourceJSON.span8())` to
  `WebKit::NetworkCache::Data(asBytes(sourceJSON.span8()))` if that error appears.
* **Link:** `lld-link: error: undefined symbol: private: class WTF::String __cdecl
  API::ContentRuleListStore::defaultStorePath(void)`. The default constructor calls
  `defaultStorePath()`, but upstream defines that member only in
  `Cocoa/APIContentRuleListStoreCocoa.mm`, which WinCairo does not compile. The fix adds this
  definition inside `namespace API` for `OS(WINDOWS)`:

  ```cpp
  #if OS(WINDOWS)
  WTF::String ContentRuleListStore::defaultStorePath()
  {
      return pathByAppendingComponent(localUserSpecificStorageDirectory(), "ContentRuleListStore"_s);
  }
  #endif
  ```

  The browser itself opens its store with an explicit path
  (`WKUserContentExtensionStoreCreate`), so this definition is only needed to link.

Notes:

* **Clang and STL versions must match.** Visual Studio 2026 (MSVC STL 14.5x) requires Clang 22 or
  newer; with Clang 20 the build stops with `error STL1000: Unexpected compiler version, expected
  Clang 22 or newer`. CI uses the `windows-2022` runner (Visual Studio 2022 + LLVM 20);
  `windows-latest` moved to Visual Studio 2026 with LLVM 20.
* `Tools/Scripts/build-webkit --release` builds the upstream Windows port (WebKit2, WebCore,
  JavaScriptCore, PAL, WTF, bmalloc, ANGLE, ...) and installs the result under
  `C:\WebKit\WebKitBuild\Release`. Older WebKit revisions used `--wincairo --release`;
  current upstream selects the Windows port automatically and also accepts `--win`.
* `Tools/Scripts/build-webkit` must run with Perl (`perl Tools/Scripts/build-webkit ...` on
  Windows without a `.bat` association).
* Use `--clean` only when needed (it roughly doubles the build time). Incremental rebuilds are
  much faster: keep the WebKit checkout and `WebKitBuild\Release` between runs. To update,
  fetch the new upstream revision with git (`git fetch --depth 1 origin main` then
  `git reset --hard FETCH_HEAD`) and run `build-webkit` again; ninja/Visual Studio rebuild
  only the files that changed. `ci/platforms/windows.sh` does this automatically with
  `WEBKIT_SHA`/`WEBKIT_REF`, records the built revision, flags and patches in
  `WebKitBuild\Release\.gwb-webkit-build-id`, and skips `build-webkit` when nothing changed.
  `ci/platforms/windows.ps1` defaults to the same build arguments as CI (`--release`, API and
  layout test tools off, `ENABLE_CONTENT_EXTENSIONS=ON`); set `WEBKIT_ARGS` to override them.
  The GitHub Actions Build workflow keeps this checkout and build tree in a rolling cache
  (`wincairo-v3-…`): a successful build saves `…-<upstream commit>-done`, a failed build
  saves `…-<upstream commit>-wip-<run id>`, and restore picks the newest entry by prefix.
  When upstream moved, the cached checkout is updated with git and `build-webkit` rebuilds
  incrementally; a retry that completes a partial cache saves the finished `-done` entry.
* Long builds must not run in a session that can drop. On a build host, start it inside a detached
  `screen` session and poll for a completion marker:

  ```sh
  ssh builder@windows-build-host "screen -dmS webkit-build-webkit 'cmd /c C:\WebKit\build-wincairo.bat > C:\build\logs\wincairo.log 2>&1 & echo EXIT=%ERRORLEVEL% > C:\build\logs\wincairo.done'"
  ```

  `ci/scripts/remote-build.sh`, `poll-build.sh` and `ci/platforms/windows.sh` automate this
  pattern for the browser build; use the same pattern (screen + marker file) for the WebKit
  WinCairo step. On Windows hosts with WSL/MSYS2/Cygwin, GNU `screen` is available as in
  `ci/runner-setup.md`.

The WinCairo output directory (`C:\WebKit\WebKitBuild\Release`) contains:

* `include\WebKit\*.h` (or `WebKit\*.h` directly in the output folder) — the C API headers
  (`WKView.h`, `WKPage.h`, `WKPageNavigationClient.h`, ...);
* `lib\WebKit2.lib` (older trees: `lib64\WebKit2.lib`) — the import library of the WinCairo DLL;
* `bin\*.dll` (older trees: `bin64\*.dll`) — WebKit, WebCore, JavaScriptCore, ICU, Cairo, ... runtime DLLs and helper processes.

Current upstream WebKit (`main`) copies the public C API headers to
`WebKit\Headers\WebKit\*.h` (the folder to pass as `WEBKIT_WINCAIRO_INCLUDE_DIR` is then
`WebKitBuild\Release\WebKit\Headers`), puts the import library in `lib\WebKit2.lib` and
emits helper processes `WebKitWebProcess.exe`, `WebKitNetworkProcess.exe` and
`WebKitGPUProcess.exe` into `bin`; copy the whole `bin` folder next to the browser
executable when packaging. Older trees used `lib64`/`bin64`; both layout variants are detected by CMake and
`scripts/build-windows.ps1`.

## 2. Build WebKit Browser

Prerequisites for this stage:

* CMake ≥ 3.21 (in `PATH`), Python 3 (in `PATH`, for `tools/embed_scripts.py`).
* Qt 6 for MSVC 64-bit, e.g. installed with the Qt Online Installer to
  `C:\Qt\6.7.2\msvc2019_64` (Qt 6.2+; the open-source `qtbase` with Widgets is enough).

From the repository root in PowerShell:

```powershell
.\scripts\build-windows.ps1 `
    -WebKitBuildDir C:\WebKit\WebKitBuild\Release `
    -Qt6Dir C:\Qt\6.7.2\msvc2019_64
```

The script:

1. checks that `WebKit\Headers\WebKit\WKBase.h` (or `include\WebKit\WKBase.h`) and
   `WebKit2.lib` exist under `-WebKitBuildDir`;
2. runs `cmake -S . -B build-cmake -DCMAKE_BUILD_TYPE=Release -DWEBKIT_WINCAIRO_INCLUDE_DIR=... -DWEBKIT_WINCAIRO_LIBRARY_DIR=... -DCMAKE_PREFIX_PATH=<Qt6Dir>`;
3. runs `cmake --build build-cmake --config Release`;
4. copies the WinCairo runtime files from `bin` (or `bin64` on older trees) next to `webkit-browser.exe`.

The result is `build-cmake\Release\webkit-browser.exe`. Run `windeployqt --release
build-cmake\Release\webkit-browser.exe` once to copy the Qt DLLs and `platforms\qwindows.dll`
next to the executable, or keep Qt's `bin` folder on `PATH`. The WinCairo `bin` files must be
next to the exe or on `PATH`. The CI package (`ci/platforms/windows.sh`) does all of this
automatically.

Equivalent manual commands:

```bat
cmake -S . -B build-cmake -A x64 ^
  -DCMAKE_BUILD_TYPE=Release ^
  -DWEBKIT_WINCAIRO_ROOT=C:\WebKit\WebKitBuild\Release ^
  -DCMAKE_PREFIX_PATH=C:\Qt\6.7.2\msvc2019_64
cmake --build build-cmake --config Release
```

CMake variables:

| Variable | Meaning |
|---|---|
| `WEBKIT_WINCAIRO_ROOT` | WinCairo build output directory (`WebKit\Headers\WebKit` or `include\WebKit`, and `lib\WebKit2.lib`; older trees use `lib64` and `bin64`). |
| `WEBKIT_WINCAIRO_INCLUDE_DIR` | Directory that contains the `WebKit` header folder (overrides detection). |
| `WEBKIT_WINCAIRO_LIBRARY_DIR` | Directory that contains `WebKit2.lib` (overrides detection). |
| `CMAKE_PREFIX_PATH` / `Qt6_DIR` | Qt 6 installation prefix. |
| `WB_ENABLE_ASAN` | Builds with AddressSanitizer (MSVC: not supported by this flag; use GCC/Clang on other platforms). |

If CMake reports `WebKit WinCairo was not found`, the paths above are wrong: point
`-DWEBKIT_WINCAIRO_INCLUDE_DIR` at the folder that directly contains the `WebKit` header folder
(for example `C:\WebKit\WebKitBuild\Release\WebKit\Headers`, which contains
`WebKit\WKBase.h`) and `-DWEBKIT_WINCAIRO_LIBRARY_DIR` at the folder with `WebKit2.lib`.

## Run

From the repository root (so `resources\` is found next to the working directory, or next to the
executable):

```powershell
.\build-cmake\Release\webkit-browser.exe
```

Command line flags are the same as on Linux: `--data-dir <dir>`, `--theme light|dark`,
`--private`, `--install-extension <folder>`, `--screenshot <file>`, `--exit-after <ms>`, and URLs
or search text as positional arguments (see `docs/build-linux.md`).

## Windows engine notes

* **Embedding.** `WKViewCreate` creates the WebKit view in a hidden owner window; it is then
  reparented into the HWND of the Qt `WebViewHost` widget. Resize and visibility follow the Qt
  widget through `WKViewSetFrame` / `ShowWindow`.
* **Policies, dialogs, downloads.** Navigation policy goes through the navigation client to the
  shared `onNavigationPolicy` callback (pop-ups are blocked unless there is a user gesture; new
  windows become tabs). JavaScript dialogs use `onScriptDialog` (native task dialogs / message
  boxes). Downloads are created from the navigation response and saved through
  `onDownloadRequested` with progress from the download client.
* **Custom schemes.** The WinCairo C API has no `WKURLSchemeHandler`. `safari-start://` and
  `safari-ext://` URLs are resolved through the engine's `onSchemeRequest` callback and loaded
  with `WKPageLoadHTMLString` (generated pages) or as files for real extension resources. A page
  cannot fetch additional `safari-ext://` sub-resources on this port (noted in the engine source).
* **Content blocker.** The CI WebKit build enables `ENABLE_CONTENT_EXTENSIONS=ON`
  (`ci/platforms/windows.sh`), so `installContentBlocker` compiles the combined rules
  (`resources/content-blocker.json` plus the uBlock Origin / EasyList filter lists compiled by
  `core/src/adblock.cpp`) with `WKUserContentExtensionStoreCompile` and adds the filter with
  `WKUserContentControllerAddUserContentFilter`. The first navigation waits for the compile.
  If the WebKit build has no content extensions the compile fails and the CSS fallback from
  `resources/content-blocker.json` is still injected.
* **Cookies and Firefox import.** All persistent engines share one `WKWebsiteDataStore` per
  profile directory whose cookie storage is `<profile>/webkit-data/cookies.sqlite`. File › Import
  Cookies from Firefox… writes the imported cookies into that SQLite database with QtSql
  (WebKit curl CookieJarDB schema v2, expiry in milliseconds, session cookies stored as
  `session = 1` and removed by WebKit when the database next opens). The Windows build links
  `Qt6::Sql` for this.
* **Manifest V2 extensions.** WinCairo has no `WKWebExtension`. The browser's own Manifest V2
  engine runs on Windows exactly as on Linux: manifest parsing in the shared core, `chrome.*`
  shim (`resources/js/shim.js`) over the `safariExt` script-message handler, background pages
  hosted in hidden views, and content scripts injected as user scripts.
* **Share.** The share button copies a share summary to the clipboard on Windows.

## What is verified

The shared C++ core, the Qt UI, and the CMake project are built and tested on Linux.
The GitHub Actions Windows job (`windows-2022`) builds upstream WebKit WinCairo from source
with `ENABLE_CONTENT_EXTENSIONS=ON`, compiles and links `engine/windows/engine_wincairo.cpp`
against the WinCairo C API, deploys Qt with `windeployqt` and uploads
`webkit-browser-windows-<run-id>.zip`. The content-extension compile and the cookie import
have not been run interactively on Windows in this sandbox; run the browser on a Windows
machine and report any issues.
