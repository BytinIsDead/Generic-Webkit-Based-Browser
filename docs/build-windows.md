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

Prerequisites (Windows 10/11 x64):

* Visual Studio 2022 with the **Desktop development with C++** workload (MSVC v143, Windows SDK).
* Git for Windows, Python 3 (the WebKit build scripts need it), Perl is bundled by WebKit's
  dependency update.
* CMake (WebKit's `build-webkit` can use the copy installed by Visual Studio or a standalone one).
* Several GB of free disk space and a stable network connection for WebKit's dependencies.

In an **x64 Native Tools Command Prompt for VS 2022**:

```bat
git clone https://github.com/WebKit/WebKit.git C:\WebKit
cd C:\WebKit

REM Download WebKit's prebuilt Windows libraries and toolchain (WebKitLibraries\win, etc.)
Tools\Scripts\update-webkit-dependencies.bat

REM Configure and build the WinCairo port in Release mode.
REM Tools\PlatformWin.cmd sets up the environment; build-webkit drives CMake.
Tools\PlatformWin.cmd Tools\Scripts\build-webkit --wincairo --release
```

Notes:

* `Tools/Scripts/build-webkit --wincairo --release` builds WebKit (WebKit2, WebCore, JavaScriptCore,
  PAL, WTF, bmalloc, ANGLE, etc.) and installs the result under `C:\WebKit\WebKitBuild\Release`.
* Use `--clean` only when needed (it roughly doubles the build time). Incremental rebuilds are
  much faster.
* The optional `--use-lld` / `--use-clang` flags can speed up linking; plain MSVC is the
  best-tested configuration.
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
* `lib64\WebKit2.lib` and `lib64\WebKit2CFLite.lib` — the import libraries of the WinCairo DLLs;
* `bin64\*.dll` — WebKit, WebCore, JavaScriptCore, ICU, Cairo, ... runtime DLLs.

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

1. checks that `WebKit\WKBase.h` and `WebKit2.lib` exist under `-WebKitBuildDir`;
2. runs `cmake -S . -B build-cmake -DCMAKE_BUILD_TYPE=Release -DWEBKIT_WINCAIRO_INCLUDE_DIR=... -DWEBKIT_WINCAIRO_LIBRARY_DIR=... -DCMAKE_PREFIX_PATH=<Qt6Dir>`;
3. runs `cmake --build build-cmake --config Release`;
4. copies the WinCairo runtime DLLs from `bin64` next to `webkit-browser.exe`.

The result is `build-cmake\Release\webkit-browser.exe` (Qt's `windeployqt`
`build-cmake\Release\webkit-browser.exe` can copy the Qt DLLs next to the executable if Qt is not
on `PATH`; the WinCairo `bin64` folder must be on `PATH` or its DLLs next to the exe).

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
| `WEBKIT_WINCAIRO_ROOT` | WinCairo build output directory (`include\WebKit`, `lib64\WebKit2.lib`). |
| `WEBKIT_WINCAIRO_INCLUDE_DIR` | Directory that contains the `WebKit` header folder (overrides detection). |
| `WEBKIT_WINCAIRO_LIBRARY_DIR` | Directory that contains `WebKit2.lib` (overrides detection). |
| `CMAKE_PREFIX_PATH` / `Qt6_DIR` | Qt 6 installation prefix. |
| `WB_ENABLE_ASAN` | Builds with AddressSanitizer (MSVC: not supported by this flag; use GCC/Clang on other platforms). |

If CMake reports `WebKit WinCairo was not found`, the paths above are wrong: point
`-DWEBKIT_WINCAIRO_INCLUDE_DIR` at the folder that directly contains `WebKit\WKBase.h` and
`-DWEBKIT_WINCAIRO_LIBRARY_DIR` at the folder with `WebKit2.lib`.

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
* **Content blocker.** There is no public WinCairo rule-list compiler; `installContentBlocker`
  returns `false` and the browser injects the content-blocker CSS generated from
  `resources/content-blocker.json` instead.
* **Manifest V2 extensions.** WinCairo has no `WKWebExtension`. The browser's own Manifest V2
  engine runs on Windows exactly as on Linux: manifest parsing in the shared core, `chrome.*`
  shim (`resources/js/shim.js`) over the `safariExt` script-message handler, background pages
  hosted in hidden views, and content scripts injected as user scripts.
* **Share.** The share button copies a share summary to the clipboard on Windows.

## What is verified

The shared C++ core, the Qt UI, and the CMake project are built and tested on Linux.
`engine/windows/engine_wincairo.cpp` is written against the public WinCairo C API headers
(mirroring `Tools/MiniBrowser/win/WebKitBrowserWindow.cpp`) and has not been compiled in this
repository's Linux sandbox. Build WebKit WinCairo and the browser on a Windows machine with the
steps above; report any header differences against your WebKit revision.
