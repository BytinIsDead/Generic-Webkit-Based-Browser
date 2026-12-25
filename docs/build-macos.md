# Building and running GWB on macOS

> **Temporarily paused in CI:** the macOS job is disabled in `.github/workflows/build.yml` for now.
> The source code and the local build instructions below remain available.

On macOS the browser is a native **AppKit** application whose web content is rendered by
**WKWebView from the system WebKit** (`engine/apple/engine_wkwebview.mm`, Objective-C++ with ARC).
The window, toolbar, tab strip, panels, settings, Finder-style dialogs and menus are built with
AppKit (`macos/src/main.mm`); the shared browser core (`core/`) provides history, bookmarks,
reading list, downloads, settings, session restore, page scripts and the GWB Shield rule
compiler. No Qt, no GTK, no Chromium code, no Rust and no bundled engine are used.

## Prerequisites

* macOS 13 (Ventura) or newer. macOS 15.4 or newer (with a matching SDK) is needed for the
  native `WKWebExtension` Manifest V2/V3 loader. On older systems extensions are not loaded by
  the native AppKit frontend.
* Xcode Command Line Tools (clang, Objective-C++ toolchain, system WebKit framework headers and
  SDK):

  ```bash
  xcode-select --install
  ```

* CMake 3.21+; Ninja is optional:

  ```bash
  brew install cmake ninja
  ```

* Python 3 (used at build time to embed `resources/js/*.js`; install it with
  `xcode-select --install` or `brew install python`).

No Qt installation, Homebrew Qt prefix or `CMAKE_PREFIX_PATH` is needed.

## Configure, build, run

From the repository root:

```bash
scripts/build-macos.sh            # configure + build a .app bundle
scripts/build-macos.sh --run      # build, then `open` the bundle
```

or with CMake directly:

```bash
cmake -S . -B build-cmake -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-cmake -j"$(sysctl -n hw.ncpu)"
open build-cmake/webkit-browser.app
```

The build produces `build-cmake/webkit-browser.app` (bundle identifier
`com.webkitbrowser.macos`, Info.plist template in `packaging/macos/Info.plist.in`,
`LSMinimumSystemVersion 13.0`). Inside the bundle the executable is
`Contents/MacOS/webkit-browser` and `resources/` is copied to
`Contents/Resources/resources` by a post-build step.

The `browser_engine` target compiles `engine/apple/engine_wkwebview.mm` with `-fobjc-arc` and
links Cocoa, Foundation and WebKit. The `webkit-browser` target compiles `macos/src/main.mm` and
`macos/src/app_context.cpp`, links the shared core, the engine and the Cocoa/Foundation/WebKit
frameworks. Native sharing uses `NSSharingServicePicker` directly from `main.mm`.

## Command line options

```bash
"build-cmake/webkit-browser.app/Contents/MacOS/webkit-browser" --data-dir ~/gwb-profile --private https://example.com
```

* `--data-dir <dir>` — profile/settings/history directory (default
  `~/Library/Application Support/GWB`; the `WEBKIT_BROWSER_DATA_DIR` environment variable works
  too).
* `--private` — start the first tab in private browsing mode.
* `--install-extension <folder>` — install an unpacked Manifest V2 extension folder into the
  data directory before the window opens.
* Positional arguments are opened as URLs or search terms (search terms use the configured
  search engine).

## Features of the native AppKit frontend

* Standard AppKit window with a toolbar (Back/Forward, Reload/Stop, New Tab, smart
  address/search field, Shield, Downloads, Share), a tab strip that appears with two or more
  tabs, a thin progress bar and a status line for link previews and messages.
* Start page (`safari-start://start`) with Top Sites (6 on low-end machines, otherwise 12),
  bookmarks bar entries and links to History, Bookmarks, Reading List, Downloads, Settings and
  New Private Tab.
* History, Bookmarks, Reading List and Downloads panels (search, open, delete, clear, show in
  Finder), native JavaScript dialogs (`NSAlert`), downloads (`NSSavePanel` when enabled in
  Settings, otherwise automatic to the download folder), file uploads, popup blocking with
  View › Allow Blocked Popup.
* Find on Page (live search with match count), Reader mode, AutoFill from the default saved
  profile, zoom in/out/actual size, home, share sheet, Firefox cookie import
  (`File › Import Cookies from Firefox…`), extension install (`File › Install Extension…`).
* Settings window: homepage, search engine, default zoom, custom User Agent, download folder,
  reader theme and font size, restore session, pop-up blocking, JavaScript, extensions,
  cross-site tracking, clear on quit, GWB Shield, ask where to save, AutoFill, full URLs and
  Start Page bookmarks bar. Keyboard shortcuts can be edited in a plain-text editor window
  (`actionId = shortcut` per line) opened from Settings.
* GWB Shield panel with per-site and global switches, rule/list counts and Update Filter Lists
  (downloads the uBlock Origin / EasyList / EasyPrivacy lists with `NSURLSession`, recompiles
  and reloads tabs).
* Low-end profile: when the machine has 4 GB RAM or less or 2 CPU cores or fewer (or
  `GWB_LOW_END=1`), the start page shows 6 Top Sites and `GWB_LOW_END=0` disables the profile.
  The frontend skips favicon downloads (no favicon callback), restores background tabs lazily
  (their WKWebView is created when selected), hides inactive web views and pauses the active
  view when the window is minimized or occluded.

## Runtime notes

* **System appearance.** The AppKit controls follow the macOS light/dark appearance
  automatically.
* **Engine features.** `WKURLSchemeHandler` serves `safari-start://` (Top Sites start page).
  `WKContentRuleList` compiles `resources/content-blocker.json` plus the uBlock Origin /
  EasyList filter lists for native content blocking; the first navigation waits for the async
  compile. `WKDownload` + `WKDownloadDelegate` handle downloads. JavaScript alerts, confirms
  and prompts are rendered as native `NSAlert` panels through `EngineCallbacks::onScriptDialog`.
* **Manifest V2 extensions.** On macOS 15.4+ with a matching SDK, enabled unpacked extensions
  in `<data-dir>/extensions` are loaded with `WKWebExtension` + `WKWebExtensionContext` +
  `WKWebExtensionController` (compiled when `<WebKit/WKWebExtension.h>` exists; guarded with
  `@available(macOS 15.4, *)`). When `settings.enableExtensions` is off, or in private tabs,
  the engine gets no data directory and does not load extensions. On macOS versions before
  15.4 the browser's own JS MV2 host is not included in this lean frontend, so extensions do
  not run there.
* **Cross-site tracking.** WKWebView applies WebKit's tracking prevention automatically; the
  Settings checkbox is kept for parity with other ports but has no separate effect.
* **Developer extras.** The `developerExtras` engine option is honoured on Unix-like systems
  (WPE WebKit) and Windows (WinCairo). WKWebView has no public API to enable developer extras,
  so macOS leaves the option off.
* **No sidebar or bookmarks bar in the window.** Bookmarks and Reading List live in panels and
  on the Start Page; the native frontend does not draw a sidebar or a persistent bookmarks bar.

## Tests

```bash
scripts/run-tests.sh          # builds and runs core_tests (shared core, platform independent)
scripts/run-tests.sh --asan
```

## Packaging, signing and notarization

The CMake build already produces an app bundle. For distribution:

1. Version: `-DCMAKE_PROJECT_VERSION` / `project(WebKitBrowser VERSION 1.0.0)` sets
   `CFBundleShortVersionString` and `CFBundleVersion`.
2. Icon: add an `.icns` as `Contents/Resources/AppIcon.icns` and set `CFBundleIconFile` to
   `AppIcon` in `packaging/macos/Info.plist.in` (or as a post-build step).
3. Sign with a Developer ID Application certificate and hardened runtime:

   ```bash
   codesign --deep --force --options runtime --sign "Developer ID Application: <Name> (TEAMID)" \
       "build-cmake/webkit-browser.app"
   ```

4. Notarize and staple:

   ```bash
   ditto -c -k --keepParent "build-cmake/webkit-browser.app" WebKitBrowser.zip
   xcrun notarytool submit WebKitBrowser.zip --keychain-profile <profile> --wait
   xcrun stapler staple "build-cmake/webkit-browser.app"
   ```

## What is verified

The shared C++ core is built and tested on CI; the Unix-like WPE + X11/cairo port is built in
CI. **The native AppKit frontend (`macos/src/main.mm`, `macos/src/app_context.cpp`) has not
been compiled or run**: it was written in the Linux sandbox where no macOS SDK, AppKit or
WebKit headers exist. Build it on a Mac with the commands above and expect possible
compile/runtime fixes. Before the macOS CI job was paused, `engine/apple/engine_wkwebview.mm`
compiled far enough to find one fixed error (`WKPreferences.developerExtrasEnabled` is not
public API); a complete macOS build and run has not been verified yet.
