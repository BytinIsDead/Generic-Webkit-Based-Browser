# Building and running WebKit Browser on macOS

> **Temporarily paused in CI:** the macOS job is disabled in `.github/workflows/build.yml` for now.
> The source code and the local build instructions below remain available.

On macOS the browser is a Qt 6 Widgets application whose web content is rendered by **WKWebView
from the system WebKit** (`engine/apple/engine_wkwebview.mm`, Objective-C++ with ARC). The
`WKWebView` is added as an `NSView` subview of the native view that backs the Qt window, so the
app is a thin native shell over WebKit — no Chromium, no Qt WebEngine, no bundled engine.

## Prerequisites

* macOS 13 (Ventura) or newer. macOS 15.4 or newer is needed for the native
  `WKWebExtension` Manifest V2/V3 extension loader. On older systems the browser's own Manifest V2
  engine (the same one the Windows/Linux Qt desktop uses) runs the extensions.
* Xcode Command Line Tools (clang, Objective-C++ toolchain, system WebKit framework headers and
  SDK):

  ```bash
  xcode-select --install
  ```

* CMake 3.21+ and Ninja (optional):

  ```bash
  brew install cmake ninja python
  ```

* Qt 6 (Widgets):

  ```bash
  brew install qt
  ```

  `scripts/build-macos.sh` finds Qt through `brew --prefix qt`. For a Qt installer build set
  `QT_PREFIX=/Users/<you>/Qt/6.7.2/macos`.

* Python 3 (used at build time to embed `resources/js/*.js`).

## Configure, build, run

From the repository root:

```bash
scripts/build-macos.sh            # configure + build a .app bundle
scripts/build-macos.sh --run      # build, then `open` the bundle
```

or with CMake directly:

```bash
cmake -S . -B build-cmake -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_PREFIX_PATH="$(brew --prefix qt)"
cmake --build build-cmake -j"$(sysctl -n hw.ncpu)"
open "build-cmake/WebKit Browser.app"
```

The build produces `build-cmake/WebKit Browser.app` (bundle identifier
`com.webkitbrowser.macos`, Info.plist template in `packaging/macos/Info.plist.in`,
`LSMinimumSystemVersion 13.0`). Inside the bundle the executable is
`Contents/MacOS/webkit-browser`. Without `-DCMAKE_PREFIX_PATH` CMake may not find Qt 6; set
`CMAKE_PREFIX_PATH` or `Qt6_DIR` if configuration reports `Could not find a package
configuration file provided by "Qt6"`.

The `browser_engine` target compiles `engine/apple/engine_wkwebview.mm` with `-fobjc-arc` and
links Cocoa, Foundation and WebKit. `desktop/mac/share.mm` provides the native share sheet
(`NSSharingServicePicker`).

## Command line options

The same Qt desktop options as on Windows are available when you start the binary directly, for example:

```bash
"build-cmake/WebKit Browser.app/Contents/MacOS/webkit-browser" --data-dir ~/wb-profile --theme dark
```

`--private`, `--install-extension <folder>`, `--screenshot <file>`, `--exit-after <ms>` and URL /
search arguments work the same way as documented in the README Qt desktop notes.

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
       "build-cmake/WebKit Browser.app"
   ```

4. Notarize and staple:

   ```bash
   ditto -c -k --keepParent "build-cmake/WebKit Browser.app" WebKitBrowser.zip
   xcrun notarytool submit WebKitBrowser.zip --keychain-profile <profile> --wait
   xcrun stapler staple "build-cmake/WebKit Browser.app"
   ```

## Runtime notes

* **Brushed metal appearance.** The desktop UI uses the classic brushed metal Safari look
  with light and dark graphite metal textures. The Qt UI follows macOS dark/light mode and
  updates when the system appearance changes. `--theme light|dark` overrides the brightness
  for one run.
* **Engine features.** `WKURLSchemeHandler` serves `safari-start://` (Top Sites start page) and
  `safari-ext://` (extension pages). `WKContentRuleList` compiles `resources/content-blocker.json` plus the uBlock
  Origin / EasyList filter lists for native content blocking; the first navigation waits for the
  async compile. File › Import Cookies from Firefox… adds cookies with
  `WKHTTPCookieStore setCookie:`. `WKDownload` + `WKDownloadDelegate` handle downloads. JavaScript
  alerts/confirms/prompts are rendered as native `NSAlert` panels. Pop-ups are blocked by default
  unless the link was opened by a user gesture, with an address-bar override.
* **Manifest V2 extensions.**
  * macOS 15.4+ with a matching SDK: unpacked extensions in `<data-dir>/extensions` are loaded
    with `WKWebExtension` + `WKWebExtensionContext` + `WKWebExtensionController` (compiled when
    `<WebKit/WKWebExtension.h>` exists; guarded with `@available(macOS 15.4, *)`).
    `WKWebExtension` accepts both Manifest V2 and V3.
  * Otherwise (or when the host uses the JavaScript bridge): the shared Manifest V2 engine runs
    the same way as on the Windows Qt desktop — `chrome.*` shim (`resources/js/shim.js`) over the
    `window.webkit.messageHandlers.safariExt` message handler and injected content scripts.
* **Developer extras.** The `developerExtras` engine option is honoured on Unix-like systems
  (WPE WebKit) and Windows (WinCairo). WKWebView has no public API to enable developer extras, so macOS
  leaves the option off.

## What is verified

The shared C++ core is built and tested on CI; the Windows Qt desktop and the Unix-like WPE +
X11/cairo port are built in CI. The Qt UI sources are not compiled on the Linux CI runner anymore.
Before the macOS CI job was paused, `engine/apple/engine_wkwebview.mm` compiled far enough to
find one fixed error (`WKPreferences.developerExtrasEnabled` is not public API); a complete
macOS build and run has not been verified yet. Build it on a Mac with the commands above.
