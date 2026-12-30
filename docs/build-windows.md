# Building and running WebKit Browser on Windows

On Windows the browser uses the **WebKit Windows port (WinCairo)** — the same WebKit engine as
the other platforms, built from source from the official WebKit repository. There is **no
Chromium/Blink fallback** and **no Qt**: the SDL3 frontend
(`windows/src/main.cpp`) embeds a WinCairo `WKView` into the HWND of its SDL3 window through
`engine/windows/engine_wincairo.cpp` (WebKit C API). Pages are painted with Skia (the port's
default renderer) and composited with GPU acceleration by WinCairo's GPU process (ANGLE on
Direct3D 11).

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

  WebKit downloads and builds its C++ dependencies (ICU, Skia, HarfBuzz, curl, OpenSSL, ...) through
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
  --cmakeargs=-DENABLE_CONTENT_EXTENSIONS=ON ^
  --cmakeargs=-DENABLE_JIT=ON ^
  --cmakeargs=-DENABLE_DFG_JIT=ON ^
  --cmakeargs=-DENABLE_FTL_JIT=ON ^
  --cmakeargs=-DENABLE_WEBASSEMBLY=ON ^
  --cmakeargs=-DENABLE_WEBASSEMBLY_BBQJIT=ON ^
  --cmakeargs=-DENABLE_WEBASSEMBLY_OMGJIT=ON ^
  --cmakeargs=-DUSE_SKIA=ON ^
  --cmakeargs=-DDEVELOPER_MODE=OFF ^
  --cmakeargs=-DLTO_MODE=thin ^
  --cmakeargs=-DCMAKE_EXE_LINKER_FLAGS=/opt:lldltojobs=2 ^
  --cmakeargs=-DCMAKE_SHARED_LINKER_FLAGS=/opt:lldltojobs=2 ^
  --cmakeargs=-DCMAKE_MODULE_LINKER_FLAGS=/opt:lldltojobs=2
```

CI passes the same CMake arguments:

* `--cmakeargs=-DENABLE_API_TESTS=OFF --cmakeargs=-DENABLE_LAYOUT_TESTS=OFF` skip WebKit's own
test tools (TestWebKitAPI and WebKitTestRunner). This browser does not need them, and
`Tools/TestWebKitAPI/Tests/WTF/BitVector.cpp` does not compile with the current Windows SDK
(10.0.26100), where `rpcndr.h` defines `small` as a macro.
* `--cmakeargs=-DENABLE_CONTENT_EXTENSIONS=ON` compiles the WebKit content-extension engine so
  `WKUserContentExtensionStoreCompile` and `WKUserContentControllerAddUserContentFilter` work
  and the browser's uBlock Origin / EasyList rules block requests natively. Without it the
  WebKit build has no content filters and only the CSS fallback applies.
* `--cmakeargs=-DENABLE_JIT=ON --cmakeargs=-DENABLE_DFG_JIT=ON --cmakeargs=-DENABLE_FTL_JIT=ON
  --cmakeargs=-DENABLE_WEBASSEMBLY=ON --cmakeargs=-DENABLE_WEBASSEMBLY_BBQJIT=ON
  --cmakeargs=-DENABLE_WEBASSEMBLY_OMGJIT=ON` forces every JavaScriptCore JIT tier on in the
  Release build: Baseline, DFG and FTL for JavaScript and BBQ and OMG for WebAssembly. Current
  upstream defaults for x86_64 Windows already enable them, but CI and `ci/platforms/windows.ps1`
  pass them explicitly so the rolling cached build tree always stays on JIT.
* `--cmakeargs=-DUSE_SKIA=ON` selects Skia as the renderer. Upstream `OptionsWin.cmake` already
  sets `USE_SKIA` ON and the vcpkg manifest already includes the `skia` feature, so this pins
  the choice; the Windows package ships no Cairo DLLs.
* `--cmakeargs=-DDEVELOPER_MODE=OFF --cmakeargs=-DLTO_MODE=thin` builds WebKit in production
  mode with clang-cl ThinLTO. `build-webkit` always passes `-DDEVELOPER_MODE=ON`, and
  `Source/cmake/WebKitCompilerFlags.cmake` enables its clang-cl LTO branch (`-flto=thin` for C/C++
  compilation, `/opt:lldlto=2` for the lld-link linker the Windows build already uses) only when
  `LTO_MODE` is set and `DEVELOPER_MODE` is OFF. `--cmakeargs` are appended after
  build-webkit's own flags, so the later `-DDEVELOPER_MODE=OFF` wins. The Windows WebKit port
  already compiles with LLVM `clang-cl` (Clang 20.1.8 on CI) and links with `lld-link`;
  ThinLTO uses those LLVM tools. Upstream WebKit's `Source/cmake/WebKitCommon.cmake` records the
  build identity variables (including `DEVELOPER_MODE`) in
  `WebKitBuild/Release/.webkit-config-stamp` and refuses to reconfigure an existing build
  directory when one changes (`DEVELOPER_MODE changed from 'ON' to 'OFF'. ... Delete the
  build directory and reconfigure.`). `ci/platforms/windows.sh` and the standalone WebKit
  workflow use the shared `ci/reset-webkit-build-cache.sh` helper for this; `ci/platforms/windows.ps1`
  has the same logic inline. They delete the contents of the build directory except
  `vcpkg_installed` (`CMakeCache.txt`, `CMakeFiles`, ninja files, `.webkit-config-stamp`, the
  build marker, generated files and old outputs) before `build-webkit` runs on a cached tree
  whose `DEVELOPER_MODE` differs from the requested one. The checkout and vcpkg packages stay;
  CMake reconfigures and ninja builds everything with the new flags. For the manual command
  above on an existing `WebKitBuild\Release` tree, delete everything in that folder except
  `vcpkg_installed` first if WebKit stops with `DEVELOPER_MODE changed from 'ON' to 'OFF'`. ThinLTO optimizes
  JavaScriptCore, WebCore and WebKit2 across translation units, which is expected to speed up
  JavaScript and WebAssembly execution and page rendering (not measured yet). The three
  `-DCMAKE_*_LINKER_FLAGS=/opt:lldltojobs=2` arguments cap ThinLTO codegen at two threads per
  link so the links fit in a 16 GB machine; the CI build steps also set
  `WEBKIT_NINJA_LINK_MAX=1` so only one target links at a time. Upstream `main` already enables
  WebAssembly fast memory on Windows and the improved Windows run loop by default; they need
  no extra flag.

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
  layout test tools off, `ENABLE_CONTENT_EXTENSIONS=ON`, all JIT tiers forced on, `USE_SKIA=ON`,
  `DEVELOPER_MODE=OFF`, `LTO_MODE=thin` and `/opt:lldltojobs=2`); set `WEBKIT_ARGS` to override
  them. Changing the
  flags changes `.gwb-webkit-build-id`, so the next build reconfigures and rebuilds the WebKit
  tree; when `DEVELOPER_MODE` changed, the script first deletes the contents of the old build
  directory except `vcpkg_installed` because upstream WebKit refuses to change identity
  variables in an existing build directory (switching to LTO triggers a full WebKit rebuild).
  The GitHub Actions Build workflow keeps this checkout and build tree in a rolling cache
  (`wincairo-v3-…`). Cache keys include a hash of `ci/platforms/windows.sh` and
  `ci/reset-webkit-build-cache.sh`, so a flag change
  misses the exact key and saves its rebuilt tree instead of being treated as an exact hit: a
  successful build saves `…-<script hash>-<upstream commit>-done`, a failed build saves
  `…-<script hash>-<upstream commit>-wip-<run id>`, and restore picks the newest entry by
  prefix (any commit/flags). When upstream moved, the cached checkout is updated with git and
  `build-webkit` rebuilds incrementally; a retry that completes a partial cache saves the
  finished `-done` entry.
* The browser's own compiled objects are cached too (the WebKit tree cache above is separate):
  the Windows CI jobs (`build.yml`, `update-webkit-runtime.yml`) install `sccache` with
  `mozilla-actions/sccache-action` (GitHub Actions cache storage, `SCCACHE_GHA_ENABLED=true`)
  and set `CMAKE_GENERATOR=Ninja` for the browser build, so CMake passes
  `CMAKE_CXX_COMPILER_LAUNCHER=sccache` and MSVC compilations with `/GL` hit the cache; the
  final `/LTCG` link still runs. `ci/platforms/windows.sh` loads the MSVC environment before
  the browser build when the WebKit step was skipped because the restored cache was already
  up to date. The Unix CI jobs use a mounted `ccache` directory saved with `actions/cache`,
  and the Android job enables the Gradle build cache (`org.gradle.caching=true`) reusing the
  Gradle user home cached by `setup-gradle`.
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
* `bin\*.dll` (older trees: `bin64\*.dll`) — WebKit2, JavaScriptCore, ICU, OpenSSL, HarfBuzz, ANGLE, ... runtime DLLs and helper processes (no Cairo DLLs).

Current upstream WebKit (`main`) copies the public C API headers to
`WebKit\Headers\WebKit\*.h` (the folder to pass as `WEBKIT_WINCAIRO_INCLUDE_DIR` is then
`WebKitBuild\Release\WebKit\Headers`), puts the import library in `lib\WebKit2.lib` and
emits helper processes `WebKitWebProcess.exe`, `WebKitNetworkProcess.exe` and
`WebKitGPUProcess.exe` into `bin`; copy the whole `bin` folder next to the browser
executable when packaging. Older trees used `lib64`/`bin64`; both layout variants are detected by CMake and
`scripts/build-windows.ps1`.

## 2. Build WebKit Browser

Prerequisites for this stage:

* Visual Studio 2022 with the **Desktop development with C++** workload (MSVC compiler and
  Windows SDK).
* CMake ≥ 3.21 (in `PATH`), Python 3 (in `PATH`, for `tools/embed_scripts.py`).
* **No Qt** is needed. The Windows target is an SDL3 application. SDL 3.4.22 is pinned in
  `CMakeLists.txt` and fetched by CMake FetchContent on the first configure (network access
  needed once), then linked statically (`SDL3::SDL3-static`); the package needs no SDL DLL. GDI+
  is not used: `windows/src/sdl_gdiplus.cpp` draws the chrome through SDL_RenderGeometry with
  glyph textures from the vendored `stb_truetype`/`stb_image` headers. The target links Windows
  system libraries (`winhttp`, `comctl32`, `shell32`, `ole32`, `user32`, `gdi32`) and uses the
  static MSVC runtime. The WinCairo DLLs use the shared VC++ runtime;
  the CI package (`ci/platforms/windows.sh`, `ci/platforms/windows.ps1`) copies the Microsoft
  VC++ runtime DLLs (`MSVCP140.dll`, `MSVCP140_2.dll`, `VCRUNTIME140.dll`,
  `VCRUNTIME140_1.dll`, ...) from the Visual Studio redistributable folder into `bin` next to
  the exe, so the zip runs on Windows without the VC++ redistributable installed.

From the repository root in PowerShell:

```powershell
.\scripts\build-windows.ps1 -WebKitBuildDir C:\WebKit\WebKitBuild\Release
```

The script:

1. checks that `WebKit\Headers\WebKit\WKBase.h` (or `include\WebKit\WKBase.h`) and
   `WebKit2.lib` exist under `-WebKitBuildDir`;
2. runs `cmake -S . -B build-cmake -DCMAKE_BUILD_TYPE=Release -DWEBKIT_WINCAIRO_ROOT=... -DWEBKIT_WINCAIRO_INCLUDE_DIR=... -DWEBKIT_WINCAIRO_LIBRARY_DIR=...` (picking the default MSVC toolchain);
3. runs `cmake --build build-cmake --config Release`;
4. copies the WinCairo runtime files (`.dll`, `.exe`, `.dat`, `.pak`, without `.pdb`) from `bin` (or `bin64` on older trees) next to `webkit-browser.exe`.

The result is `build-cmake\Release\webkit-browser.exe`. No Qt deployment step is needed. The
WinCairo `bin` files must be next to the exe or on `PATH`. The CI package
(`ci/platforms/windows.sh`) does all of this automatically and additionally strips debug symbols,
import libraries and WebKit's own test/developer tools, and bundles the Microsoft VC++ runtime
DLLs. Local builds do not copy those DLLs: they use the VC++ runtime installed with Visual
Studio.

`build-cmake` is reused between runs, so the Visual Studio generator rebuilds only changed
files. To cache compiled objects across clean build directories, install `sccache` and use the
Ninja generator from an x64 Native Tools Command Prompt (`set CMAKE_GENERATOR=Ninja`); CMake
sets `CMAKE_CXX_COMPILER_LAUNCHER=sccache` automatically (`WB_COMPILER_CACHE=ON` by default,
`-DWB_COMPILER_CACHE=OFF` disables it). Only Ninja/Makefile generators support the compiler
launcher; the Visual Studio generator ignores it. With MSVC only sccache is used (ccache is
used for GCC/Clang; the option skips ccache with MSVC). MSVC Release `/GL` and `/LTCG` stay
enabled, so sccache caches the per-file objects while the linker still runs the whole-program
code generation.

Release builds are speed-optimized: `browser_core`, `browser_engine` and `webkit-browser` all
compile with MSVC `/O2 /Gy /Gw /GL` and the executable links with `/LTCG /OPT:REF /OPT:ICF`.
CMake defaults to `Release`, and CI builds only `Release` (never Debug).

Equivalent manual commands (from an x64 Native Tools Command Prompt for VS 2022):

```bat
cmake -S . -B build-cmake -A x64 ^
  -DCMAKE_BUILD_TYPE=Release ^
  -DWEBKIT_WINCAIRO_ROOT=C:\WebKit\WebKitBuild\Release
cmake --build build-cmake --config Release
```

CMake variables:

| Variable | Meaning |
|---|---|
| `WEBKIT_WINCAIRO_ROOT` | WinCairo build output directory (`WebKit\Headers\WebKit` or `include\WebKit`, and `lib\WebKit2.lib`; older trees use `lib64` and `bin64`). |
| `WEBKIT_WINCAIRO_INCLUDE_DIR` | Directory that contains the `WebKit` header folder (overrides detection). |
| `WEBKIT_WINCAIRO_LIBRARY_DIR` | Directory that contains `WebKit2.lib` (overrides detection). |
| `WB_ENABLE_ASAN` | Builds with AddressSanitizer (MSVC: not supported by this flag; use GCC/Clang on other platforms). |
| `WB_COMPILER_CACHE` | `ON` by default: use `sccache` (or `ccache` for GCC/Clang) as `CMAKE_CXX_COMPILER_LAUNCHER` when found, for Makefile/Ninja generators only; `OFF` disables it. |

If CMake reports `WebKit WinCairo was not found`, the paths above are wrong: point
`-DWEBKIT_WINCAIRO_INCLUDE_DIR` at the folder that directly contains the `WebKit` header folder
(for example `C:\WebKit\WebKitBuild\Release\WebKit\Headers`, which contains
`WebKit\WKBase.h`) and `-DWEBKIT_WINCAIRO_LIBRARY_DIR` at the folder with `WebKit2.lib`.

## Run

From the repository root (so `resources\` is found next to the working directory, or next to the
executable):

```powershell
.\build-cmake\Release\webkit-browser.exe
.\build-cmake\Release\webkit-browser.exe https://example.com
```

The native Windows frontend accepts one optional positional argument (a URL or search text); it
starts with the start page when no argument is given. Features: tabs, private tabs,
navigation/address/search, start page with Top Sites and a bookmarks bar, history, bookmarks,
downloads manager, Find on Page, Reader mode, recent closed tabs, settings (search engine,
homepage, custom user agent, JavaScript, popup blocking, cross-site tracking, Shield, session
restore, clear on exit, unload idle tabs, bookmarks bar on Start Page, Reader theme), GWB Shield
with native WebKit content filters and filter-list downloads, downloads to
`%USERPROFILE%\Downloads`, JavaScript dialogs, popup blocking, crash auto-reload and session
restore. It omits the MV2 extension host, reading-list UI, autofill, Firefox cookie import and
share, like the lean Unix frontend.

The frontend uses SDL3 (no Qt, no WinUI 3 runtime) with a Safari 2 (Mac OS X Tiger)
window chrome: the native Windows title bar shows the page title, and the client area has a
brushed-metal toolbar with the conjoined glossy back/forward capsule, a separate Stop/Reload
glossy square, the New Tab `+` glossy square, a rectangular white address field (site favicon, a
Safari-blue fill that grows while the page loads, a padlock for HTTPS or a warning for HTTP, a
bookmark star and a Reader `R` button when the page supports Reader), a separate pill-shaped
search field (shows the configured search engine name and always searches), and the GWB Shield
and menu glossy squares. Buttons, tabs, tab close boxes, menu items, list rows and Aqua buttons
show hover highlights. A tab strip sits below the toolbar and appears when two or more tabs are
open, like Safari 2; tabs have rounded top corners, a close box on the left edge (red on hover),
a site favicon (globe fallback), a bold active title, a gray `z` while unloaded, close on middle
click, and scroll arrows with mouse-wheel scrolling when many tabs do not fit. A slim Safari-style
status bar at the bottom shows the hovered link target and the zoom level; click the zoom text to
reset to 100%. The menu lists New Tab, New Private Tab, Reopen Closed Tab, Search Tabs, Duplicate
Tab, Bookmarks, Downloads, History, Find on Page, Reader, Settings and Quit with their shortcuts.

Tab Search (`Ctrl+Shift+A` or the menu) opens an overlay with a filter field and a list of open
tabs; type to filter by title, host or URL, then click a row or press `Enter` for the first match.
Duplicate Tab (`Alt+Shift+D` or the menu) opens a copy of the active tab. The History overlay has
a search field at the top (focused when the overlay opens) that filters entries by title and URL
as you type. HTTPS-Only mode (Privacy settings, `httpsOnly` in `settings.json`) upgrades typed and
clicked `http://` navigations to `https://` for public host names; local addresses (`localhost`,
`*.local`, `127.*`, `10.*`, `172.16-31.*`, `192.168.*`) are left unchanged.

Find on Page uses a bar above the page: type in the field and press `Enter` or `F3` for the next
match, `Shift+Enter` or `Shift+F3` for the previous one, `Aa` toggles match case, the count shows
`1 of N` or `Not found`, and `Esc` or **Done** closes the bar and clears the highlights. Reader
mode uses the shared extraction script; the `R` button in the address field (or `Ctrl+Shift+R`,
or the menu) opens and closes it, and the Reader theme and font size in the Settings window set
light, sepia or dark and 70-200%.
Bookmarks: the star in the address field (or `Ctrl+D`) adds or removes the current page in the
bookmarks bar; `Ctrl+Alt+B` or `Ctrl+B` (or the menu) opens the Bookmarks overlay with open and
remove per row and **Add this page**; the start page shows the bookmarks bar when **Bookmarks bar
on Start Page** is on. Downloads: records are stored in `downloads.json` and listed in the
Downloads overlay (`Ctrl+Shift+J` or the menu) with progress bars, **Open folder**, **Clear list**
and click-to-show for finished files. `Ctrl+Shift+T` reopens the most recently closed non-private
tab (up to 20 are remembered for the session).

Settings open in a separate SDL3 top-level window (its own SDL window, renderer and
native EDIT controls in `windows/src/settings_window.cpp`; `Ctrl+,` or the menu opens it) with a sidebar and these
sections: **General** (search engine, homepage, custom User-Agent, restore session, clear history
on exit, show full URL, clear history now), **Appearance** (bookmarks bar on Start Page, Reader
theme, Reader font size, default zoom), **Privacy** (JavaScript, pop-ups, cross-site tracking,
HTTPS-Only, extended cosmetic filtering), **Shield** with sub-tabs **Filter lists** (stats,
content blocker and cosmetic toggles, update filter lists, open filters folder), **My filters**
(multiline editor saving `filters/my-filters.txt`, then Save & Apply recompiles) and **Trusted
sites** (add, trust current site, remove), **Tabs** (unload idle tabs, unload background tabs
now), **Downloads** (download folder, open folder), **Shortcuts** (read-only list of the current
bindings) and **About**. The Shield popup's **Shield settings...** button opens the window on the
Shield section. Editable fields are native EDIT controls; values save when you press `Enter`,
leave the field or close the window.

GWB Shield compiles Adblock Plus / uBlock Origin filter lists with the shared C++ compiler
(`core/src/adblock.cpp`). The native WebKit content blocker gets network blocks and exceptions
(including `top-document`, `child-document`, `fetch`, `websocket`, `ping`, `other`, `popup`
resource types, `domain=`/`from=`, first/third-party, `match-case`, `@@` exceptions and
`@@||site^$document` site allowlist rules) plus almost all cosmetic CSS as native
`css-display-none` rules: generic and specific selectors are grouped by condition and batched
into comma-separated selector lists (up to 256 selectors or 24,000 characters per rule;
pseudo-classes, escapes and malformed selectors stay on separate rules), wildcard domain
patterns become `if-top-url`/`unless-top-url` regex conditions in WebKit's URLFilterParser
subset (the `getDomainList` format for plain domains, label-wise `*` wildcards for patterns
such as `example.*`), and `$elemhide`/`$generichide` controls become ordered
`ignore-previous-rules` actions: generic CSS first, `$generichide` cancels, specific CSS,
`$elemhide` cancels, then network rules, so hide controls never cancel network blocking.
`composeContentBlockerJson` composes the base `content-blocker.json` rules, the compiled
sections and the allowlist in this order (base specific CSS between the cancels, base network
rules after all hide-control cancels and before compiled blocks/exceptions, allowlist last) and
removes the compiler's section markers; the Windows, Unix and macOS frontends use it.
`$specifichide` (and specific rules that can overlap it), cosmetic exceptions on specific
rules, specific include+exclude rules, wildcard-specific rules while a `$specifichide` control
exists, and cap overflow stay in the extended engine. A global `#@#` exception drops the
selector; an exception with include and exclude domains becomes an `unless-domain`
approximation that under-hides on the excluded subdomains.

The extended in-page engine (`resources/js/blocker.js`, injected at document start through
`setDocumentStartScript`) receives only the remaining rules for the current host
(`ExtendedBlocker::rulesJsonForHost`, cached in the frontend): procedural cosmetic operators
(`:has-text`, `:matches-css` and `-before`/`-after`, `:matches-attr`, `:matches-path`,
`:upward`, `:xpath`, `:nth-ancestor`, `:min-text-length`, `:if`/`:if-not`, `:has`, `:remove`,
`:style`, `:matches-prop`), style filters (`#$#`, `##selector:style(...)`), HTML filters
(`##^`), scriptlets (`##+js(...)` and `#%#//scriptlet(...)`) with uBO aliases (`nostif`,
`aopr`, `acs`, `nowoif`, `rmnt`, `aeld`, `ra`, `rc`, ...), cosmetic exceptions, hosts-file
lines (`0.0.0.0 domain`), `$badfilter`, and the CSS rules that cannot be native. Network
options WebKit content blockers cannot express (`redirect=`, `removeparam`, `csp=`, `to=`,
`denyallow=`, `method=`, regex lines, ...) are counted in Shield stats but never turned into a
broader rule. `rulesJsonForHost` resolves host matching, cosmetic exceptions and hide controls
in C++ and returns `{}` when nothing is left for the page, so hosts whose rules are all native
(the common case) get no document-start script. For hosts with leftover CSS it prebuilds the
hiding CSS (`cssS`/`cssG`; plain selectors grouped, non-plain selectors one rule each) and
uses the small `resources/js/blocker-lite.js` bootstrap (1,258 bytes) instead of the full
`resources/js/blocker.js` engine (53,831 bytes); hosts that also have procedural, style or HTML
rules or scriptlets get the full engine together with the prebuilt leftover CSS. Scriptlets
are filtered against scriptlet exceptions and de-duplicated in C++ as well.

A local probe with the real uBlock Origin lists compiles 129,972 native rules: 117,059 block
rules, 9,482 native cosmetic rules (selector batches and per-condition rules) and 3,431
exception rules (including 3 hide-control cancellations), with 1,430 leftover CSS rules left
for the extended engine (down from 12,000). `rulesJsonForHost` returns `{}` for `example.com`,
`example.invalid`, `news.ycombinator.com`, `github.com`, `www.wikipedia.org` and
`magyarhang.org`, so those hosts get no document-start script; `www.youtube.com` gets a
5,771-byte JSON (scriptlets and procedural rules) and `www.reddit.com` a 530-byte JSON
(procedural/style rules). The native JSON is 17.7 MB and the extended JSON 2.0 MB. The cache
stores both JSON files (`adblock-cache.json`, `adblock-cache.ext.json`) keyed by a
compiler-versioned signature, so the lists recompile once after an update.

Idle background tabs unload: after 2 minutes without being active when the machine has fewer
than 2 CPU cores or 4 GB of RAM or less (15 minutes otherwise), or after about 10 seconds when
Windows reports low physical memory or the commit limit is nearly full, the tab frees its WebKit
engine and shows a small `z` in the tab strip; selecting it recreates the engine and loads the
page again. Tabs that are loading, downloading or showing a dialog are skipped. The Settings
toggle **Unload idle tabs** (stored as `sleepBackgroundTabs` in `settings.json`) turns the
feature off. The rule lives in `browser::util::tabUnloadLowHardware()` (counterpart of
`lowEndDevice()`; `GWB_LOW_END=1` / `0` overrides both). On low-end machines (`GWB_LOW_END=1` or
4 GB RAM / 2 cores or less) the chrome shows 6 Top Sites instead of 12. Shape drawing uses
`SDL_RenderGeometry` triangles without shape anti-aliasing on every machine; text is
antialiased through glyph alpha. The chrome draws into one cached SDL canvas texture and repaints only the invalid
region; the brushed-metal texture, SDL glyph-texture fonts and tab favicons are cached, and WebKit is not sent
a new `setBounds` call unless the content rectangle changes.

Keyboard shortcuts: `Ctrl+T` new tab, `Ctrl+Shift+P` (or `Ctrl+Shift+N`) new private tab, `Ctrl+W`
close tab, `Ctrl+Shift+T` reopen closed tab, `Ctrl+Tab` / `Ctrl+Shift+Tab` next/previous tab,
`Ctrl+L` address/search field, `Ctrl+F` Find on Page, `F3` / `Shift+F3` / `Ctrl+G` / `Ctrl+Shift+G`
find next/previous, `Ctrl+D` add or remove bookmark, `Ctrl+Alt+B` (or `Ctrl+B`) bookmarks,
`Ctrl+Shift+J` downloads, `Ctrl+H` (or `Ctrl+Y`) history, `Ctrl+Shift+R` Reader, `Ctrl+,` settings,
`Ctrl+Shift+A` tab search, `Alt+Shift+D` duplicate tab, `Ctrl+=` / `Ctrl+-` / `Ctrl+0` zoom,
`Ctrl+R` / `F5` reload, `Ctrl+Alt+R` reload ignoring cache, `Alt+Left` / `Alt+Right`
back/forward, `F11` maximize or restore.

Data is stored under `%LOCALAPPDATA%\GWB` (settings, history, bookmarks, downloads, session,
filter lists, WebKit data, favicon cache and content-filter cache). The frontend looks for
`resources\` next to the executable, its parent folder or the repository root.

## GPU acceleration

WinCairo is built with WebKit's GPU acceleration enabled by upstream defaults
(`Source/cmake/OptionsWin.cmake`): `ENABLE_GPU_PROCESS=ON`, `USE_ANGLE=ON`,
`USE_ANGLE_EGL=ON`, `USE_GRAPHICS_LAYER_TEXTURE_MAPPER=ON` and WebGL. No extra CMake flags are
needed in `ci/platforms/windows.sh` or `scripts/build-windows.ps1`.

* Web content is rendered and composited in `WebKitGPUProcess.exe` using ANGLE on Direct3D 11,
  and frames are presented in the browser window through the texture mapper / GPU process path
  instead of CPU-only rendering. The package must keep `WebKitGPUProcess.exe` and the ANGLE
  DLLs (`libEGL.dll`, `libGLESv2.dll`) next to the browser; the CI packaging does.
* WebKit selects software rendering automatically when no usable Direct3D device is present
  (for example in a VM or Remote Desktop session).
* The frontend draws its own chrome (tabs, toolbar, overlays) through SDL3 (`SDL_RenderGeometry` and glyph textures, no GDI+) and does not
  block the message loop while WebKit renders; GPU compositing removes the slow CPU path that
  made the start page and scrolling stutter on Windows.

## Daily WebKit runtime update

`.github/workflows/update-webkit-runtime.yml` runs every day at 04:23 UTC (and on manual
dispatch). It resolves the current upstream `WebKit/WebKit.git` `main` commit, checks whether a
release tagged `gwb-runtime-<sha12>` already exists, and stops when the runtime is current.
Otherwise it restores the same rolling WinCairo cache as the Build workflow, rebuilds WinCairo
incrementally with `ci/platforms/windows.sh`, repackages the native Windows browser with the
updated runtime, saves the cache as `wincairo-v3-<os>-<script hash>-<sha>-done` and publishes release
`gwb-runtime-<sha12>` (not marked latest) with the runtime zip. Only the Windows runtime is
updated; other platforms and normal browser releases are not changed.

## Windows engine notes

* **Embedding.** `WKViewCreate` creates the WebKit view in a hidden owner window; it is then
  reparented into the content-area `HWND` of the SDL3 window. Resize and visibility
  follow the content area through `WKViewSetFrame` / `ShowWindow`.
* **Policies, dialogs, downloads.** Navigation policy goes through the navigation client to the
  shared `onNavigationPolicy` callback (pop-ups are blocked unless there is a user gesture; new
  windows become tabs). JavaScript dialogs use `onScriptDialog` (native message boxes owned by
  the browser window, run as a nested loop so WebKit gets its answer synchronously). Downloads
  are created from the navigation response and saved through `onDownloadRequested` to
  `%USERPROFILE%\Downloads` with progress from the download client.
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
* **Runtime JavaScriptCore tuning.** `wWinMain` calls `browser::util::applyJscTuningEnv()`
  before creating the window. It sets 11 `JSC_thresholdFor*` variables to half of the
  JavaScriptCore defaults: `JSC_thresholdForJITAfterWarmUp=250`,
  `JSC_thresholdForJITSoon=50`, `JSC_thresholdForOptimizeAfterWarmUp=500`,
  `JSC_thresholdForOptimizeAfterLongWarmUp=500`, `JSC_thresholdForOptimizeSoon=500`,
  `JSC_thresholdForFTLOptimizeAfterWarmUp=32000`, `JSC_thresholdForFTLOptimizeSoon=500`,
  `JSC_thresholdForBBQOptimizeAfterWarmUp=50`, `JSC_thresholdForBBQOptimizeSoon=25`,
  `JSC_thresholdForOMGOptimizeAfterWarmUp=12500` and `JSC_thresholdForOMGOptimizeSoon=125`
  (upstream defaults: 500, 100, 1000, 1000, 1000, 64000, 1000, 100, 50, 25000, 250), so
  JavaScript Baseline/DFG/FTL and WebAssembly BBQ/OMG tier up with half as many executions.
  JavaScriptCore reads `JSC_*` variables when `WebKitWebProcess` starts, and WinCairo's
  `ProcessLauncherWin` creates that process with a null environment block, so the web
  process inherits the values from the UI process. The threshold options are set directly
  instead of `JSC_jitPolicyScale=0.5` because on Windows JSC's
  `overrideOptionWithHeuristic` path assigns an option without marking it overridden, and
  `notifyOptionsChanged()` only runs `scaleJITPolicy()` when `jitPolicyScale` was set
  through `Options::setOption()` (the Cocoa/Linux environment path); setting
  `JSC_jitPolicyScale` alone changes no threshold on Windows. Variables that are already set
  are not overwritten, so a user can restore an upstream threshold (for example
  `set JSC_thresholdForOptimizeAfterWarmUp=1000` or
  `set JSC_thresholdForFTLOptimizeAfterWarmUp=64000`). The WinCairo Release build already
  forces the JIT and WebAssembly tiers on at compile time. The speed effect of this tuning
  has not been measured yet.
* **Cookies.** All persistent engines share one `WKWebsiteDataStore` per profile directory
  whose cookie storage is `<profile>/webkit-data/cookies.sqlite` (WebKit curl CookieJarDB
  schema v2). The shared cookie reader in `core/src/cookies.cpp` is used by the native macOS
  AppKit frontend and the Unix WPE port; the lean native Windows frontend does not include a
  cookie import dialog.
* **Manifest V2 extensions.** WinCairo has no `WKWebExtension`. The shared core has the
  browser's own Manifest V2 engine, but the lean native Windows frontend does not include the
  extension host (same as the lean Unix frontend). The native macOS AppKit frontend uses
  system `WKWebExtension` on macOS 15.4+.

## What is verified

The shared C++ core, the Unix frontend and the CMake project are built and tested on Linux.
The earlier (pre-SDL3) native Windows frontend (`windows/src/main.cpp`, `windows/src/shield.cpp`)
and the shared core sources were also compile- and link-checked locally with MinGW-w64 against
stubbed engine symbols. The GitHub Actions Windows job (`windows-2022`) builds upstream WebKit WinCairo from
source with `ENABLE_CONTENT_EXTENSIONS=ON` and the JIT CMake flags, compiles and links the
native Win32/GDI+ frontend and `engine/windows/engine_wincairo.cpp` against the WinCairo C API
with MSVC, strips debug symbols/import libraries/test tools from the package and uploads
`webkit-browser-windows-<run-id>.zip`. The build scripts now also pass Skia, production ThinLTO
(`DEVELOPER_MODE=OFF`, `LTO_MODE=thin`) and `/opt:lldltojobs=2`. The first CI run with these
flags (run 51941823168) failed during CMake configure, before any compilation, because the
restored cache tree was configured with `DEVELOPER_MODE=ON` and upstream WebKit's identity
guard rejects changing it to OFF. The build scripts now delete the contents of the old build
directory except `vcpkg_installed` in that case. The retry, run 51949868917 (build 44, commit
`6b1bcd8`), passed all active jobs: its Windows job built WinCairo with the ThinLTO flags (build
step 13:00–14:39 UTC), uploaded the Windows package and Release published `gwb-build-44`. The
JavaScript/WebAssembly speed of that package has not been measured yet.

The release 42 Windows package (run 51849343524, built before the ThinLTO flags were added) was
inspected here: `WebKit2.dll` contains Skia symbols and no `cairo_` symbols, there are no Cairo
DLLs, and `JavaScriptCore.dll` contains FTL, DFG, B3 and OMG/BBQ/IPInt JIT code. The Windows
WebKit port already builds with LLVM `clang-cl` 20.1.8 (shown by the failed run's configure
log) and links with `lld-link` (CMake's clang-cl linker selection; earlier inspection of the
release 42 DLLs showed lld-linked binaries). The Skia
pinning and ThinLTO flags were checked with CMake 4.5.1 on a minimal project (the later
`-DDEVELOPER_MODE=OFF` wins over `-DDEVELOPER_MODE=ON`; `LTO_MODE=thin`), the cache-reset
logic of `ci/reset-webkit-build-cache.sh` was tested on fake build trees (ON to OFF, OFF to
OFF, CRLF stamps, cache-only fallback using the real `DEVELOPER_MODE:UNINITIALIZED=...` cache
format, missing files, `vcpkg_installed` kept and old outputs removed), a CMake 4.5.1 mock
reproduced upstream's identity-guard error and the clean reconfigure after the reset, and the
changed scripts and workflows pass their syntax checks here. The full WebKit ThinLTO compile/link
was later confirmed by CI run 51949868917 (see above); the resulting JavaScript/WebAssembly speed
was not measured in this sandbox.

For the later UI and features pass, `core_tests` passes `core_tests: all 1487751 checks passed`
locally (including boundary checks for the new tab-unloading rule: 1 core, 2 cores, 4 GB, 8 GB
and unknown hardware; with `GWB_LOW_END=1` or `0` two hardware-consistency checks are skipped and
1487749 checks pass), and `core/src/util.cpp` compiles with `g++ 13.3 -Wall -Wextra` without
warnings. `windows/src/main.cpp` and `windows/src/shield.cpp` were syntax-checked with
llvm-mingw Clang against the Windows headers (`-Wall -Wextra`) with no errors (only ignored
`#pragma comment` pragma warnings); the frontend was not linked or run.

For the caching pass, the WinCairo checkout/build-tree cache already present in `build.yml`,
`update-webkit-runtime.yml` and `build-webkit-runners.yml` was kept, and compiled-browser
caches were added: `sccache` (GitHub Actions cache storage) with Ninja for the Windows browser
build in `build.yml` and `update-webkit-runtime.yml`, a mounted `ccache` directory saved with
`actions/cache` for the Debian sid Unix container in `build.yml` and `unix.yml`, the Gradle
build cache (`org.gradle.caching=true`) for Android, and automatic `ccache`/`sccache` launcher
detection in CMake for Makefile/Ninja builds (`WB_COMPILER_CACHE`, default `ON`).
`ci/platforms/windows.sh` now loads the MSVC environment from `vcvars64.bat` through a shared
`load_msvc_env` helper before the browser build when the restored WebKit cache skipped the
WebKit step, and unsets `CMAKE_GENERATOR` when Ninja is missing. **Checks run here:** the three
changed workflow YAML files parse with PyYAML; `bash -n` passes for `ci/platforms/windows.sh`,
`ci/unix-container.sh` and `scripts/build-unix.sh`; CMake 4.5 configure of the real
`CMakeLists.txt` with fake `sccache`/`ccache` executables in `PATH` printed
`Compiler cache: .../sccache`, set `CMAKE_CXX_COMPILER_LAUNCHER` to sccache with both present
and to ccache with only ccache present, and left it unset with `-DWB_COMPILER_CACHE=OFF`
(including clearing a launcher the option set earlier in the same build directory; a user-set
`CMAKE_CXX_COMPILER_LAUNCHER` stays; configure then stopped at the missing WPE pkg-config
modules, expected here). The Unix workflows chown the root-written ccache directory back to
the runner user after `docker run`. The GitHub
Actions cache hits, the Windows Ninja/MSVC/sccache build, the Debian container ccache mount and
the Gradle build cache were not executed here.

For the JavaScript/WebAssembly tuning and blocker-script pass, `core_tests` passed
`core_tests: all 1433625 checks passed` locally (`GWB_LOW_END=1`: `1433623`), including checks
for the exact tuning name/value set, user-value preservation, the empty `rulesJsonForHost`
result for hosts with only exceptions/hide controls, lite CSS-only payloads, host-resolved
cosmetic/scriptlet exceptions, duplicate scriptlets and procedural exceptions; `core/src/util.cpp`,
`core/src/adblock.cpp` and `core/src/page_scripts.cpp` compiled with `g++ 13.3 -Wall -Wextra`
without warnings, and `resources/js/blocker.js`, `resources/js/blocker-lite.js` passed
`node --check`. The lite bootstrap ran in a Node fake DOM and the full engine started for the
`www.youtube.com` payload without uncaught errors.

For the native cosmetic blocker pass, `core_tests` passes `core_tests: all 1393596 checks passed`
locally (`GWB_LOW_END=1`: `1393594`), including checks for native CSS selector batching and
malformed-selector isolation, wildcard top-URL regex conditions on generic and specific rules,
ordered hide-control cancellation rules, wildcard hide-control domains parsed from the filter
pattern, include+exclude cosmetic exceptions, dropped global exceptions, the rule budget,
base/compiled/allowlist composition order and host-resolved lite CSS; `core/src/adblock.cpp` compiles with `g++ 13.3 -O2 -Wall -Wextra`
without warnings, both blocker scripts pass `node --check` (unchanged), and `git diff --check`
passes. A probe of the real uBlock Origin lists produces 129,972 native rules (117,059 blocks,
9,482 native cosmetic rules, 3,431 exception/hide-control rules) and 1,430 extended CSS
fallback rules, under the 150,000-rule cap; `rulesJsonForHost` returns `{}` for `example.com`,
`example.invalid`, `news.ycombinator.com`, `github.com`, `www.wikipedia.org` and
`magyarhang.org`, while `www.youtube.com` gets 5,771-byte and `www.reddit.com` 530-byte JSON.
WebKit itself does not compile or run in this sandbox (no WinCairo/WebKit runtime or Windows
machine here), so the new `if-top-url`/`unless-top-url` conditions, the `ignore-previous-rules`
ordering and the hidden-element behavior on real pages remain to be verified in a Windows CI
build.

For the SDL3 frontend pass, `windows/src/main.cpp`, `windows/src/settings_window.cpp` and
`windows/src/sdl_gdiplus.cpp` are syntax-checked with llvm-mingw Clang targeting x86_64 Windows
(`-std=c++17 -fsyntax-only -Wall -Wextra -Wno-unknown-pragmas`, no warnings) against the
SDL 3.4.22 headers; the `stb_truetype`/`stb_image` headers (v1.28/v2.34) are vendored under
`windows/src/third_party/`. `sdl_gdiplus.cpp` was also built against SDL 3.4.22 on Linux and run
with the offscreen video driver and software renderer (solid and gradient fills, rounded paths,
polygons, ellipses, arcs, rectangular and path clipping, PNG/BMP/ICO loading (stb_image plus
PNG and BMP entries in ICO containers), a software bitmap canvas, and regular, bold and centered
text); the read-back pixels matched the expected colors and text pixels. The SHA256 of the SDL 3.4.22 source archive matches the pinned
`URL_HASH`, and a small CMake FetchContent test project using the same SDL options builds and
links `SDL3::SDL3-static`. Favicons decode PNG, JPEG, GIF and BMP through stb_image and PNG/BMP
entries in `.ico` containers. Text uses the Segoe UI face (DejaVu Sans/Arial fallback) with no
CJK/emoji fallback face yet, and shortcuts take their modifier state from the SDL key event. The Windows binary was not linked or run here (no WinCairo libraries,
Windows runtime or Windows machine in this sandbox), the SDL3 chrome, Settings window, native
EDIT integration, input, timers and custom events were not viewed or tested on Windows, and no
speed was measured. The first Windows CI build that includes this pass must confirm the full
FetchContent build of SDL3 with MSVC and the linked executable.

The GUI has not been run on Windows in this sandbox: verify the window, hover highlights,
favicons, tab-strip scrolling and middle-click close, status bar link/zoom text, Find on Page,
Reader button and themes, bookmark star/overlay/start-page bar, Downloads overlay and
show-in-folder, reopen closed tab, GPU rendering, dialogs, Shield and downloads locally on a
Windows 10/11 machine and report any issues.
