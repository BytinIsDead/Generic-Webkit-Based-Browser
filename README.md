# GWB — Generic WebKit Browser

GWB (Generic WebKit Browser) is a cross-platform, old-Safari-style web browser that renders **only with WebKit** — no Chromium/Blink, no Rust.
It blocks ads and trackers with its built-in GWB Shield, an uBlock Origin inspired blocker that compiles WebKit content filters from a built-in clean-room list plus EasyList, EasyPrivacy and uBlock Origin lists downloaded on request (no Chromium code, no GPL code copied), can import cookies from Firefox, and its desktop chrome follows the Safari 1 (Panther) and Safari 2 (Tiger) reference screens: a conjoined back/forward capsule, glossy reload and new-tab buttons, a long address field with a rounded search field beside it, an open-book sidebar toggle in the bookmarks bar, a tab strip that only appears with two or more tabs, and a status bar that only appears for link previews and short messages.
It is built for Unix-like systems (**FreeBSD, OpenBSD, NetBSD, illumos/Solaris/OpenIndiana and other Unix**), Windows, macOS, Android and iOS. The Unix-like port uses **WPE WebKit 2.54 + WPEPlatformGTK in a native GTK4 window with Firefox-style tabs in the title bar** — no Qt and no WebKitGTK. MV2 extensions are supported on Windows, macOS, iOS and Android (the lean Unix frontend omits the extension host).
CI currently builds the Unix-like port (Debian sid container compile check + core tests + source package), Windows and Android; the macOS and iOS CI jobs are temporarily disabled, but their source code and local build scripts stay in the repo.

Licensed under the **Apple Public Source License 2.0 (APSL 2.0)** — see [LICENSE](LICENSE).

| Platform | Rendering engine | UI layer | Status |
|---|---|---|---|
| Unix-like: FreeBSD, OpenBSD, NetBSD, illumos/Solaris/OpenIndiana, other Unix | WPE WebKit 2.54 (`wpe-webkit-2.0`) via WPEPlatformGTK (`wpe-platform-gtk-1.0`) | C++17 + GTK4, Firefox-style window with tabs in the title bar; no Qt, no WebKitGTK | Compile-tested + core tests in CI (Debian sid); runtime on BSD/illumos/Solaris not yet tested here |
| Windows | Upstream WebKit Windows port (**WinCairo**, built from WebKit/WebKit main) | Same Qt 6 desktop app, `WKView` inside an `HWND` | Built and packaged in CI (WinCairo build cached after the first run) |
| Android | WPE WebKit Android port (`org.wpewebkit.wpeview`) | Kotlin + AndroidX views | Debug APK built in CI |
| macOS | System WebKit (`WKWebView`) | Same Qt 6 desktop app, `WKWebView` inside an `NSView` | Source and local scripts kept; **CI job temporarily disabled** |
| iOS | System WebKit (`WKWebView`) | SwiftUI | Source and local scripts kept; **CI job temporarily disabled** |

## Tech stack and why

- **C++17 shared core** (`core/`) for everything that is platform-independent: URL/search parsing, JSON, settings, session, history, bookmarks, reading list, downloads, autofill, shortcuts, MV2 extension parsing and runtime, page scripts (find, Reader, autofill, favicon), content-blocker rules, ABP/uBlock filter-list compiler (`adblock.cpp`), and a read-only Firefox cookie reader (`cookies.cpp`).
- **C++17 engine abstraction** (`engine/include/browser/engine.hpp`) implemented once per WebKit port.
- **Lean GTK4 Unix frontend** (`unix/`) for BSD, illumos/Solaris/OpenIndiana and other Unix-like systems: native Firefox-style window (tabs in `GtkHeaderBar`), compact toolbar, Shield popover, start page, history/settings dialogs. It links only the shared core, the WPE engine and GTK4/WPE libsoup — **no Qt, no WebKitGTK**.
- **Qt 6 Widgets desktop UI** (`desktop/`) for Windows and macOS only. Qt is used only for widgets, layout and native window chrome — **not** Qt WebEngine. Native WebKit views are embedded as child windows through native handles, so the rendering engine is always WebKit.
- **SwiftUI on iOS** and **Kotlin on Android** use each platform's native WebKit port directly.

No Go/Java cross-language bridge is needed on desktop; the mobile apps use platform-native WebKit APIs directly.

## Repository layout

```
core/            shared platform-independent core (C++17) + core/tests/core_tests.cpp
engine/
  include/browser/engine.hpp   BrowserEngine interface, EngineCallbacks, EngineOptions, NativeHandle
  unix/engine_wpe.cpp          WPE WebKit 2.54 + WPEPlatformGTK implementation (Unix-like target)
  apple/engine_wkwebview.mm    WKWebView / WKWebExtension implementation (macOS)
  windows/engine_wincairo.cpp  WinCairo WKView implementation
unix/            lean GTK4 Firefox-style frontend (main.cpp, shield.cpp/.h)
desktop/         Qt 6 desktop app for Windows/macOS (main window, tabs, toolbar, sidebar, dialogs, extension host, themes)
  mac/share.mm   native macOS share picker
resources/       JS page scripts, sample MV2 extensions, content-blocker.json
ios/             SwiftUI iOS app + Xcode project
android/         Kotlin WPEView Android app + Gradle project
ci/              local/optional SSH + screen CI scripts and per-platform build commands
.github/         GitHub Actions workflows that build the active platforms (Unix-like, Windows, Android) on GitHub-hosted runners
scripts/         local build/package helpers (build-unix.sh, build-wpe-platform-gtk.sh, package-unix.sh, build-macos.sh, build-windows.ps1, ...)
packaging/       .desktop file, icon, macOS Info.plist template
docs/            build-unix.md, build-macos.md, build-windows.md
CMakeLists.txt   build (Unix-like: WPE WebKit + GTK4; Windows/macOS: Qt desktop)
```

## Engine abstraction design

`engine/include/browser/engine.hpp` is the only header the UI knows about:

- `browser::BrowserEngine` — one object per web view (tab, background page or popup): navigation (`loadUrl`, `back`, `forward`, `reload`, `stop`), JavaScript evaluation, zoom, document-start scripts, content-blocker installation, focus, visibility, bounds and `attachTo(NativeHandle)`.
- `NativeHandle` carries the host's native view (`void*` pointer plus an integer id). Each platform engine embeds the real WebKit view into it: the WPE GTK widget is appended to the tab's `GtkBox` (Unix-like), `WKWebView` is added as a subview of the host `NSView` (macOS), `WKView` is parented into the host `HWND` (Windows).
- `EngineCallbacks` reports everything back to the UI: load started/finished/progress, URL/title, navigation state, hovered link, favicon, new-tab and popup requests, navigation policy, downloads (request + progress), JavaScript dialogs, script messages, custom-scheme requests (`safari-start://`, `safari-ext://`), process termination, key events and page focus.
- `EngineOptions` carries private-mode, data directory, popup-blocking, cross-site tracking, content-blocker and custom user-agent settings. Live setters (`setUserAgent`, `setJavaScriptEnabled`, `setBlockPopups`, `setBlockCrossSiteTracking`) apply preference changes to open web views without recreating them; an empty user agent restores each WebKit port's default.
- `browser::createBrowserEngine(options)` is implemented once per platform and selected at link time.

The GTK4 Unix frontend runs on the GLib main loop directly (no event pumping needed). Navigation policy, JavaScript dialogs, popups and keyboard shortcuts are handled by each desktop frontend; the shared core keeps URL/search, settings, history and content-blocker behavior consistent.

## Windows: WebKit porting path

Windows has no system WebKit, so the browser uses the **WinCairo** port built from **upstream WebKit**:

1. Clone `https://github.com/WebKit/WebKit.git` and install the upstream Windows port prerequisites (Visual Studio 2022 C++ workload, LLVM clang-cl, XAMPP 8.1 Perl, Python 3.11 + pywin32, CMake, Ninja, gperf, Ruby, and vcpkg with `VCPKG_ROOT` set). CI pins each run to the latest upstream `main` commit SHA.
2. Build with `perl Tools/Scripts/build-webkit --release --cmakeargs=-DENABLE_API_TESTS=OFF --cmakeargs=-DENABLE_LAYOUT_TESTS=OFF` in a VS 2022 x64 environment with `CC=clang-cl` and `CXX=clang-cl` (older trees used `--wincairo --release`). The two `cmakeargs` skip WebKit's own test tools (TestWebKitAPI's `BitVector.cpp` does not compile with the current Windows SDK macro `small`). Current upstream stores headers in `WebKitBuild/Release/WebKit/Headers/WebKit`, DLLs/helper processes in `bin` and import libraries in `lib` (older trees used `bin64`/`lib64`).
3. Build this browser with `scripts/build-windows.ps1 -WebKitBuildDir <WebKitBuild/Release>`; CMake links `engine/windows/engine_wincairo.cpp` against the WinCairo headers and import libraries.

`engine/windows/engine_wincairo.cpp` uses the public WebKit C API (`WKViewCreate`, `WKPage*Client` callbacks, `WKDownloadClient`, `WKUserContentController` message handler named `safariExt`, `WKPageLoadHTMLString`/`WKPageLoadFile` for the browser's custom schemes, and an HWND subclass for key forwarding). There is no Chromium fallback. Details and caveats are in `docs/build-windows.md` and the header comment of the file.

## Manifest V2 extension strategy per platform

MV2 is supported everywhere extensions work; MV3-only substitution is not used.

| Platform | Mechanism |
|---|---|
| macOS 15.4+ | `WKWebExtension` + `WKWebExtensionContext` + `WKWebExtensionController` in `engine/apple/engine_wkwebview.mm` (loads unpacked MV2 extensions from `<dataDir>/extensions`), with the JS-shim path kept as fallback for hosts that do not use the native API. |
| iOS 18.4+ | `WKWebExtension` via the Objective-C bridge (`ios/WebKitBrowser/WBNativeExtensions.m`). |
| iOS < 18.4 | Own MV2 runtime in Swift (`ExtensionManager.swift`): manifest parser, background page in a hidden `WKWebView`, content scripts, `chrome.*` shim over the `safariExt` message handler and native storage/messaging/tabs/action handlers. |
| Windows (Qt desktop) | Own MV2 engine in the shared core, modeled on Chromium's MV2 API surface but written from scratch (no Chromium/Blink code): `core/src/extensions.cpp` parses MV2 manifests (content scripts, background page/scripts, browser/page action, `options_ui`, `content_security_policy`, `web_accessible_resources`, permissions, root-relative `/js/...` paths), `core/src/extension_runtime.cpp` implements the `chrome.*` API (runtime messaging, storage local/sync/session, tabs, windows, action badge/title/popup, i18n, alarms, contextMenus, privacy, webNavigation, webRequest, extension aliases), `resources/js/shim.js` is the page-side `chrome.*` shim talking to the host over `window.webkit.messageHandlers.safariExt`. The desktop host runs background pages and action popups in hidden WebKit views and injects declared content scripts when a page finishes loading, in `run_at` stage order (top frame). |
| Android | Own MV2 runtime in Kotlin (`android/.../extensions/`): `ManifestParser` + `Mv2Runtime` + hidden WPEView background pages + the same `shim.js` protocol through a JavaScript bridge. |

Details common to all platforms: unpacked extensions live in `<dataDir>/extensions/<name>`; extension id is `wb` + the first 14 hex characters of the 64-bit FNV-1a hash of the lower-cased folder name; state is stored in `extensions-state.json` / `extension-state.json`. Two sample MV2 extensions ship in `resources/extensions/` (`reading-tint` with a content script, storage, action popup and badge; `link-collector` with a background page, tabs API and action popup).

MV2 hardening in the shared runtime (desktop/tests; the mobile runtimes keep their own permission checks):

- Every extension context (background page, popup, each content script) gets a random capability token. Native requests must echo the token, so one extension page or content script cannot drive another context's API session.
- API calls are checked against the manifest permissions and host permissions: storage needs `storage` (plus `unlimitedStorage` for the 5 MiB local quota), tab URL/title are hidden without `tabs`, `tabs.executeScript`/`insertCSS`/`removeCSS` require host permission for the tab, and runtime messages from content scripts only reach extension pages, not other tabs' content scripts.
- `webRequestBlocking` filters must be registered from an extension page, need `webRequest` + `webRequestBlocking`, must be valid match patterns covered by the manifest's host permissions, and block-all filters (`<all_urls>`, `http://*/*`, `https://*/*`) are refused so a broad listener cannot make the declarative runtime block every page.
- Extension pages get a strict CSP (`script-src 'self'; object-src 'self'`; unsafe or remote sources in the manifest policy fall back to this), storage has per-area quotas and reserved-key checks, and session storage is memory-only.
- Manifest paths are root-relative safe (leading `/` allowed, `/js/...` works), traversal/`..`/URL schemes/drive letters are rejected, installed files are copied without following symlinks, served/read files must stay inside the extension directory (32 MiB cap), and installs are limited to 128 MiB / 4096 files.
- Tab navigation from extensions allows only `http`, `https`, `about`, `safari-start`, `mailto` and the extension's own `safari-ext://` pages; `javascript:`, `data:` and `file:` targets are refused. Message size and pending-message counts are capped. `tabs.insertCSS`/`executeScript` file reads use the same canonical containment check.
- Content-script boot code runs in a private function scope: the boot factory and capability token are not put on `window`, and the delivery hook is installed non-writable. The page still shares the JavaScript world with content scripts on these engines (no isolated content world yet).

Known MV2 limits: declarative `webRequestBlocking` filters only drive top-level navigation blocking and refuse block-all filters, and desktop never sends `webRequest` events; scriptlets (`##+js`), procedural/HTML cosmetic filters and regex filters cannot be expressed in WebKit content blockers. `options_ui` is parsed, but there is no desktop options-page opener yet, and an extension page opened as a normal tab does not get the page bootstrap.

## Native ad blocking and Firefox cookie import

- **Filter lists → WebKit content blocker.** `core/src/adblock.cpp` parses Adblock Plus / uBlock Origin filter lists (network filters with `$domain`, resource-type and first/third-party options, `@@` exception filters, element-hiding rules) and compiles them into WebKit content-blocker JSON (the format `WKContentRuleList`, `WebKitUserContentFilter` and `WKUserContentExtensionStore` accept). The compiler sanitizes every rule for WebKit's URL-filter subset (ASCII, no alternation `|`, one domain condition per rule, domains lowercase ASCII) and caps the rules below WebKit's 150,000-rule limit, keeping host-anchored rules first.
- **Where the lists come from.** `AppContext::refreshAdblock()` discovers, in priority order: uBlock Origin style lists downloaded or saved by the user in `<data folder>/filters/*.txt` (uBO lists first, then `my-filters.txt`, then other lists), the built-in clean-room list in `resources/filters/gwb-default.txt` (APSL 2.0, works offline), and lists bundled with enabled extensions — for uBlock Origin: `assets/ublock/filters.min.txt`, `quick-fixes.min.txt`, `unbreak.min.txt`, `privacy.min.txt`, `badware.min.txt`, `assets/thirdparties/easylist/easylist.txt` and `easyprivacy.txt`. The compiled JSON is cached in `<data folder>/adblock-cache.json` with an FNV-1a signature (`adblock-cache.sig`) and rule counts (`adblock-cache.stats`), so it is only recompiled when a list changes. With the uBlock Origin 1.78 lists this is about 139,000 rules (114,000 block rules kept host-first, 3,367 exception rules, 21,356 cosmetic selectors), including uBO's YouTube ad rules.
- **GWB Shield UI (uBlock Origin inspired).** A shield button at the right of the smart search field opens a panel with the current site, the on/off switch for that site, the global shield switch and compiled rule/list counts. **Shield settings…** opens a dashboard with three tabs: *Filter lists* (lists in use, Update lists, Reload rules, Open filters folder), *My filters* (edit `<data folder>/filters/my-filters.txt` in ABP/uBO syntax and apply it), and *Allowlist* (sites where blocking is off). **Update lists** downloads EasyList, EasyPrivacy and the uBlock Origin filter lists from their official servers into the user's data folder; the same download runs automatically on first launch and then every 6 days (the built-in list keeps blocking when offline, and failed downloads retry on the next launch). Those GPL/CC data files are not shipped in the repository or release packages (attribution is shown in the dialog and in `resources/filters/README.md`). If uBlock Origin is installed as an extension, GWB Shield still compiles its bundled lists, but the extension's background page, content scripts, toolbar button and broken MV2 popup are skipped/redirected to the built-in shield panel. Per-site switches are stored in `blockerAllowlist` in settings.json and compiled to trailing `ignore-previous-rules` + `if-domain` content-blocker rules, which also suppress the CSS hiding stylesheet; the main-frame navigation check and manual CSS injection skip allowlisted hosts. Changing the shield, allowlist or rules updates the rules immediately; per-site toggles restart only tabs on that host, while global/rule changes recreate open web engines.
- **Native filtering on every desktop port.** WPE WebKit (Unix-like port) and WebKitGTK compile the rules with `WebKitUserContentFilterStore`; WKWebView uses `WKContentRuleList`; WinCairo uses `WKUserContentExtensionStoreCompile` (the Windows WebKit build enables `ENABLE_CONTENT_EXTENSIONS=ON` in `ci/platforms/windows.sh`). The first navigation of a tab waits for the async compile so the first page load is already filtered; if a port cannot compile the rules the engine still works and the host falls back to the CSS rules from `content-blocker.json` (as do iOS/Android). The lean Unix GTK4 frontend compiles the same combination (built-in rules + filter lists + allowlist exceptions) with `WebKitUserContentFilterStore`.
- **Closing tabs safely.** JavaScript evaluation and content-filter compile completion callbacks on WPE WebKit, WebKitGTK and WinCairo carry the engine's alive token and are dropped after the engine is destroyed, so a late result can no longer touch a closed tab's engine or window; WKWebView also checks its alive token in the generic JavaScript completion. Engine destructors clear host callbacks, WinCairo detaches and cancels active downloads with a failed progress event before teardown, and its favicon worker checks the alive token before posting to the window. Tab close buttons defer `closeTab` to the next event-loop turn (GTK idle on Unix, deferred call on Qt) so the tab engine and the clicked button are not destroyed inside the button's own signal handler.
- **Firefox cookie import (Qt desktop on Windows/macOS).** File › Import Cookies from Firefox… finds the newest Firefox `cookies.sqlite` (or asks for a file), reads it while Firefox is running — the reader in `core/src/cookies.cpp` handles SQLite table B-trees, overflow pages and committed WAL frames from `cookies.sqlite-wal` — and copies name/value/host/path/expiry/secure/HttpOnly/SameSite. WKWebView adds them with `WKHTTPCookieStore setCookie:`, and WinCairo writes the shared profile cookie database (`<profile>/webkit-data/cookies.sqlite`, WebKit curl CookieJarDB schema v2, expiry in milliseconds) through QtSql. Session cookies stay session-only on Windows because WebKit's curl cookie store deletes `session = 1` rows when it opens.

- **Custom User Agent and live settings:** Settings has a Custom User Agent field (empty = each WebKit port's default). It is stored in `settings.json` (`userAgent` / `customUserAgent`), applied live to every open web view (WPE WebKit settings API on Unix, `WKWebView.customUserAgent` on macOS, `WKPageSetCustomUserAgent` on WinCairo, WPE `setUserAgentString` on Android), and tabs reload when the user agent, JavaScript, content blocker or cross-site tracking setting changes so the new value applies from the start of the load. The obsolete Do Not Track option was removed because upstream WebKit removed DNT; cross-site tracking uses WebKit's native tracking prevention (`webkit_network_session_set_itp_enabled` on the Unix WPE port, Resource Load Statistics on WinCairo, WebKit's built-in prevention on Apple platforms).
- **Hang and crash recovery:** a frozen web content process no longer blocks the whole app behind a modal question. Desktops poll WebKit's native process-responsiveness API (`webkit_web_view_get_is_web_process_responsive` on WPE WebKit / WebKitGTK, WinCairo `WKPageStateClient` responsiveness callbacks) and fall back to a JavaScript heartbeat on macOS; the Unix port uses the WPE `web-process-terminated` signal and reloads crashed tabs automatically with a crash-loop guard (no JS heartbeat); a tab whose main thread stops answering (even while its native view still scrolls) shows a non-modal in-tab bar with **Wait** and **Reload Page**. Reload Page destroys the hung engine and creates a fresh one at the same URL; background tabs hung for 45 s are restored automatically; crashed processes restart automatically with a crash-loop guard instead of a modal dialog. iOS uses a JavaScript heartbeat that reloads the active tab after 12 s; Android uses a JS heartbeat that shows a non-modal Snackbar with Reload (which recreates the `WPEView`).
- **Content blocking / GWB Shield:** Apple platforms compile `resources/content-blocker.json`, the compiled filter lists and the allowlist exceptions to `WKContentRuleList`; WPE WebKit (Unix) and WebKitGTK compile them to a `WebKitUserContentFilter`; WinCairo compiles them with `WKUserContentExtensionStore` when WebKit is built with `ENABLE_CONTENT_EXTENSIONS=ON` (and falls back to the base CSS if compile fails); Android and iOS keep the CSS/JS fallback. On the Qt desktop (Windows/macOS) the shield button in the address bar opens the per-site panel and Shield settings manages lists, custom filters, allowlist and list downloads; on the lean Unix GTK4 port the Shield button opens a compact popover with the per-site switch, rule/list counts, Update filter lists and Shield settings. The uBlock Origin extension is no longer required for blocking: its lists are used when present, but the built-in GWB Shield replaces its popup UI.

## Safari-familiarity choices

- Unified smart search/address bar: URL vs. search detection, configurable engine (Google, DuckDuckGo), lock icon for HTTPS, warning icon for HTTP, Reader button when the page is readable.
- Old-Safari toolbar layout: conjoined back/forward capsule, glossy reload/stop and new-tab buttons, long address field, rounded Google-style search field, then quiet extension, share and download icons. The tab strip only appears with two or more tabs and sits below the bookmarks bar; the open-book sidebar toggle is at the left of the bookmarks bar; the status bar is hidden until a link is hovered or a short message is shown.
- Tab bar with favicons, titles and close buttons (hidden for a single tab); home icon on the start page tab.
- Optional left sidebar with Bookmarks (folders) and Reading List, plus a bookmarks bar.
- Thin progress bar under the address bar, status-bar link preview, page title in the window title bar.
- GWB desktop UI, matched to Safari 1 (Panther) and Safari 2 (Tiger) reference screens: neutral silver anodized-aluminium grain on the toolbar, bookmarks bar, menu bar and sidebar with a deliberately subtle roll-off; a conjoined glossy back/forward capsule; glossy reload and new-tab buttons; a white address field with a dark border and blue focus ring; a rounded search field beside it; a compact bookmark bar with the open-book icon; Aqua pinstriped dialogs with capsule push buttons and combo boxes, blue scrolling handles and selection gradients. The metal texture is generated in code and cached in the app cache folder. Dark mode uses the same finish in graphite (system colour scheme; Android values-night; iOS keeps its native look).
- Searchable history viewer, bookmarks manager with folders/reading list, download manager with progress.
- Find-in-page with highlight and match count, zoom in/out/reset, Reader mode (injected CSS/JS that strips clutter), private browsing (non-persistent data store or isolated data directory), basic form autofill from a saved profile.
- Native JavaScript dialogs, popup blocking with an explicit override, file upload and download support.
- Remappable keyboard shortcuts: `Cmd` on macOS/iOS, `Ctrl` on Windows/Android; on Unix-like systems the lean GTK4 frontend has fixed Firefox-style `Ctrl` shortcuts (`Ctrl+T`, `Ctrl+W`, `Ctrl+L`, `Ctrl+R`, `Ctrl+Tab`, ...); defaults follow Safari (smart search field, new/close tab, find, reload, Reader, bookmark, reading list, autofill, back/forward, zoom...), editable in Settings.
- Start page / Top Sites grid with Favorites and frequently used sites, plus internal links (History, Bookmarks, Reading List, Downloads, Settings, New Private Tab).
- Native share: `NSSharingServicePicker` on macOS, `UIActivityViewController` on iOS, `ACTION_SEND` chooser on Android, `QDesktopServices`/clipboard-based share dialog on Windows.
- Session and tab state restored on relaunch (JSON under the profile directory).

## Build and run

Desktop builds use CMake ≥ 3.21:

```bash
# Unix-like (FreeBSD, OpenBSD, NetBSD, illumos/Solaris/OpenIndiana, other Unix)
# WPE WebKit 2.54 + GTK4; see docs/build-unix.md for packages and WPEPlatformGTK build
./scripts/build-unix.sh             # then run ./build-unix/webkit-browser
# macOS
./scripts/build-macos.sh            # then open build/webkit-browser.app
# Windows (after building WinCairo, see docs/build-windows.md)
pwsh scripts/build-windows.ps1 -WebKitBuildDir C:\WebKit\WebKitBuild\Release
```

Full instructions, dependencies and troubleshooting: `docs/build-unix.md`, `docs/build-macos.md`, `docs/build-windows.md`, `ios/README.md`, `android/README.md`.

### Unix-like port details

- Engine: `engine/unix/engine_wpe.cpp` (WPE WebKit 2.54 + WPEPlatformGTK, no WebKitGTK, no X11 reparenting, no Qt).
- Window: native GTK4 window with the tabs in the client-side title bar (`GtkHeaderBar`) and a compact toolbar — the Firefox layout on Unix.
- Lean frontend (`unix/src/main.cpp`, `unix/src/shield.cpp`): tabs, private tabs, navigation/address/search, start page and history, settings, JavaScript dialogs, popup blocking, crash auto-reload, GWB Shield with native WebKit content filters + allowlist + libsoup filter-list downloads, session restore. Omitted by design: MV2 extension host, downloads manager, bookmarks/reading-list UI, Find, Reader, autofill, Firefox cookie import, share dialog.
- Optimizations: `-Os -ffunction-sections -fdata-sections`, `--gc-sections`, default LTO (`WB_UNIX_LTO=ON`), static core trimmed by the linker, one shared WPE display and one shared network session per profile, lazy background tabs on session restore, cached filter-list compilation, no JS heartbeat polling.
- CI compiles it in a Debian sid container (WPE WebKit 2.54 packages + WPEPlatformGTK built from source at a pinned commit) and runs `core_tests`; `.github/workflows/unix.yml` gives quick feedback on feature branches.

Desktop command line options: `--data-dir <dir>`, `--theme light|dark|system`, `--private`, `--install-extension <dir>`, `--screenshot <file>`, `--exit-after <ms>`, followed by optional URLs.

Core tests: `./scripts/run-tests.sh` (or `build/core_tests`) covering URL/search, JSON, settings, session, history, bookmarks, downloads, autofill, shortcuts, extensions, extension runtime, MV2 security (tokens, permissions, CSP, quotas, broad webRequest filters, path safety), content blocker, the filter-list compiler (unit rules plus the real uBlock Origin lists when `build/ubo-release/ext/uBlock0.chromium` is present) and the Firefox cookie reader (`core/tests/fixtures/firefox-cookies*.sqlite`, including an overflow page, interior B-tree pages and a committed WAL frame). The last local run reported `core_tests: all 1487738 checks passed`.

## CI: GitHub-hosted builds

`.github/workflows/build.yml` builds the active platforms directly on GitHub-hosted runners. It needs no secrets, no SSH hosts and no self-hosted runners:

- `unix`: Ubuntu 24.04 runner with a Debian sid container: installs WPE WebKit 2.54 + GTK4 dev packages, builds WPEPlatformGTK from source at a pinned commit, builds the Unix port in `/tmp/build-unix` (not in the workspace), runs `core_tests` and packages the Unix source tarball `dist/webkit-browser-unix-*.tar.gz`.
- `windows`: Windows Server 2022 runner (`runs-on: windows-2022`, Visual Studio 2022 + LLVM 20; `windows-latest` moved to Visual Studio 2026 whose STL needs Clang 22 or newer, while its LLVM is Clang 20), resolves the current upstream `WebKit/WebKit.git` `main` commit SHA and restores a rolling WinCairo cache (`wincairo-v3-<os>-<sha>-done` for completed builds, `...-<sha>-wip-<run id>` for failed runs, with `restore-keys: wincairo-v3-<os>-` restoring the newest cached tree of any commit when upstream moved). `ci/platforms/windows.sh` pulls the resolved revision into the cached checkout with git (`git fetch --depth 1` + `git reset --hard FETCH_HEAD`), applies automatic upstream fixes for `ENABLE_CONTENT_EXTENSIONS=ON` on WinCairo when the upstream file still has them (wrap the 8-bit `NetworkCache::Data(sourceJSON.span8())` call in `asBytes()`, add a Windows `defaultStorePath()` definition), runs `perl Tools/Scripts/build-webkit --release` incrementally (WebKit's API/Layout test tools disabled, content extensions enabled) and skips it entirely when the checkout, flags and patches match the `.gwb-webkit-build-id` marker of a present `WebKit2.dll`. A successful run saves its completed tree as `-done`; a failed run saves its partial tree as `-wip`, so the next run continues from the last compiled files and persists the completed tree under `-done` when it finishes. The job installs XAMPP Perl, Python 3.11 + pywin32, gperf and Qt 6, sets up `VCPKG_ROOT`, builds the browser, deploys Qt with `windeployqt`, packs the whole WinCairo `bin` runtime (`bin64` on older trees) and uploads a zip. Build failures print an escaped tail of the build log first, then filtered error lines, and failed jobs upload their build logs as artifacts.
- `android`: Ubuntu runner, JDK 17 + Android SDK 35 + Gradle 8.7, builds the debug APK with the WPEView dependency.

**Temporarily disabled:** the macOS and iOS jobs were removed from the workflow. Their source code (`engine/apple/`, `desktop/mac/`, `ios/`), local build scripts (`scripts/build-macos.sh`, `ci/platforms/macos.sh`, `ci/platforms/ios.sh`) and docs remain in the repository. Asking the workflow for `platform: macos` or `platform: ios` fails with a clear "temporarily disabled" message.

Use **Run workflow** to build one platform (`platform: linux`, `windows`, `android` or a comma list), or omit it to build all three. `.github/workflows/build-webkit-runners.yml` runs the long WebKit-from-source targets (`windows-wincairo`, `android-wpe`) on GitHub-hosted runners too. The scripts under `ci/scripts/` and `ci/platforms/` also work on your own machines; the SSH + `screen` host setup is optional and described in `ci/runner-setup.md` and `ci/README.md`.

## Verification status

- `release.yml` (`Release` workflow): triggered by `workflow_run` when a `Build` run for a push to `main` completes successfully. It also runs on pushes that change `release.yml` and on manual dispatch; those two paths publish the newest successful push build on `main`. It runs in its own non-cancelling concurrency group, downloads the three artifacts of that run (`webkit-browser-linux-<run id>` tar.gz, `webkit-browser-windows-<run id>` zip, `webkit-browser-android-<run id>` APK) with `actions/download-artifact`, renames the debug APK to `webkit-browser-android-debug.apk`, and creates/updates a GitHub Release tagged `gwb-build-<run number>` (marked latest) using `GITHUB_TOKEN` with `contents: write` and `actions: read` (and `GH_REPO` set because the job has no checkout). Pull requests and partial manual runs do not create releases, and a new push cannot cancel an in-flight release. Pushes that change only workflow files or docs do not start a `Build` run. The release tag is created at the default branch tip rather than at the older built commit, because a tag at an older commit with different workflow files needs a `workflows: write` scope that `GITHUB_TOKEN` cannot have; the release notes name the built commit.
- **CI (`.github/workflows/build.yml`, active jobs):** the Unix-like job (WPE WebKit 2.54 + GTK4 compile check + core tests + source package) is new for this port; the previous run [51427270478](https://github.com/BytinIsDead/Generic-Webkit-Based-Browser/actions/runs/51427270478) passed the Linux/Windows/Android jobs, and the Windows and Android jobs are unchanged by the Unix port. The Windows job runs on `windows-2022` (Visual Studio 2022 + LLVM 20), pulls upstream WebKit with git into the cached checkout, applies the two automatic WinCairo content-extension fixes (8-bit `asBytes` compile fix and Windows `defaultStorePath` link fix), links `WebKit2.dll`, builds the browser and uploads a 504 MB zip (`webkit-browser-windows-51427270478`). It restored the partial cache of the previous run, then saved its completed tree as `wincairo-v3-Windows-29f3b3518b0f6b230f3f3d9e523affe8b98592ea-done`. macOS and iOS CI jobs are temporarily disabled.
- **Before pausing Apple CI:** the iOS simulator build passed in CI. The macOS job reached the Apple engine and found a compile error (`WKPreferences.developerExtrasEnabled` is not public API), which was fixed; the next attempt was cancelled while queued for an arm64 runner, so a full macOS build has not completed.
- **Local checks:** core tests pass (`core_tests: all 1487738 checks passed`, including the filter-list compiler unit tests with the built-in list, the allowlist exception JSON/discovery/settings tests, a compile of the real uBlock Origin 1.78 lists and the Firefox cookie fixtures). The Unix port's three translation units (`engine_wpe.cpp`, `shield.cpp`, `main.cpp`) were also syntax/object-compiled locally against extracted Debian sid headers with `-Os -Wall -Wextra` (no warnings).
- **Not verified end-to-end here:** the real GTK4/WPE window has not been run or viewed in this sandbox, runtime behavior on FreeBSD/OpenBSD/NetBSD/illumos/Solaris/OpenIndiana has not been tested, and Windows WinCairo desktop, macOS desktop, iOS app on a device were not run here. Verify the tabs-in-titlebar window, Shield popover/list update, dialogs and session restore locally after building. `ios/README.md` and `android/README.md` list the known limits of the APIs used.
