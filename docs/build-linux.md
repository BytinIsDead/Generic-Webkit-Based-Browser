# Building and running WebKit Browser on Linux

WebKit Browser on Linux is a Qt 6 Widgets application whose browser view is a **WebKitGTK**
(`webkit2gtk-4.1`) `WebKitWebView`. The native GTK window is embedded into the Qt window over X11
(`XReparentWindow`), so no Qt WebEngine, Chromium or Blink code is used. GLib's main context is
pumped from a Qt timer, so the whole app runs in one process on Qt's event loop.

## Prerequisites

| Component | Why | Ubuntu 22.04 / 24.04, Debian 12 | Fedora 39+ | Arch Linux |
|---|---|---|---|---|
| C++17 compiler | Builds the core, engine and UI | `g++` (or `clang`) | `gcc-c++` | `base-devel` |
| CMake ≥ 3.21 | Build system | `cmake` | `cmake` | `cmake` |
| Ninja (optional, faster) | Build tool | `ninja-build` | `ninja-build` | `ninja` |
| Python 3 | Embeds `resources/js/*.js` into `scripts.inc` | `python3` | `python3` | `python` |
| Qt 6 (Widgets, X11 plugin) | Browser chrome (tabs, toolbar, sidebar, dialogs) | `qt6-base-dev` | `qt6-qtbase-devel` | `qt6-base` |
| WebKitGTK 4.1 | Rendering engine | `libwebkit2gtk-4.1-dev` | `webkit2gtk4.1-devel` | `webkit2gtk-4.1` |
| Xlib headers and library | Embeds the GTK window into the Qt window | `libx11-dev` | `libX11-devel` | `libx11` |
| pkg-config | Finds Qt 6 and WebKitGTK | `pkg-config` | `pkgconf-pkg-config` | `pkgconf` |

Install them in one step:

```bash
# Ubuntu / Debian
sudo apt install build-essential cmake ninja-build python3 pkg-config \
    qt6-base-dev libwebkit2gtk-4.1-dev libx11-dev

# Fedora
sudo dnf install gcc-c++ cmake ninja-build python3 pkgconf-pkg-config \
    qt6-qtbase-devel webkit2gtk4.1-devel libX11-devel

# Arch Linux
sudo pacman -S --needed base-devel cmake ninja python pkgconf qt6-base webkit2gtk-4.1 libx11
```

WebKitGTK 2.40 or newer is recommended (the engine uses `WebKitUserContentFilterStore`,
`webkit_web_view_evaluate_javascript` and `webkit_website_data_manager_new`). If your distribution
only ships `webkit2gtk-4.0`, the 4.1 package is normally available in the same repositories under
the name shown above.

## Configure, build, run

From the repository root:

```bash
scripts/build-linux.sh            # configure + build (Release, Ninja when available)
scripts/build-linux.sh --run      # build, then start the browser
```

or with CMake directly:

```bash
cmake -S . -B build-cmake -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-cmake -j"$(nproc)"
./build-cmake/webkit-browser
```

The binary is `build-cmake/webkit-browser`. Useful environment variables for the script:
`BUILD_DIR`, `BUILD_TYPE`, `JOBS`, `CMAKE_GENERATOR`, `WB_CONFIGURE_ARGS` (for example
`WB_CONFIGURE_ARGS="-DWB_ENABLE_ASAN=ON"`).

### Command line options

```
webkit-browser [--data-dir <dir>] [--theme light|dark] [--private]
               [--install-extension <unpacked MV2 folder>] [urls...]
```

* `--data-dir` selects the profile folder (settings, history, bookmarks, reading list, downloads,
  session, extension state, favicon cache, WebKit website data). The default is the platform
  data location for the application.
* `--theme light|dark` overrides the brushed metal brightness for one run. Without it the browser
  follows the desktop dark/light preference and switches live when it changes.
* `--private` opens the first tab in Private Browsing (in-memory WebKit website data store; no
  history is written).
* `--install-extension <folder>` installs an unpacked Manifest V2 extension folder into the
  profile's `extensions/` directory and exits.
* Positional arguments are URLs or search text. Search text uses the configured search engine.
* `--screenshot <file>` and `--exit-after <ms>` exist for smoke tests and CI: they save a window
  screenshot and quit after the given time.

## Tests

```bash
scripts/run-tests.sh          # configures with -DWB_BUILD_TESTS=ON, builds and runs core_tests
scripts/run-tests.sh --asan   # same with AddressSanitizer
```

`core_tests` is the self-contained test program in `core/tests/core_tests.cpp`. It exercises the
platform-independent core: URL/search classification, settings, session, history, bookmarks,
reading list, downloads, shortcuts, autofill, Manifest V2 parsing, extension runtime, extension
pages and content blocker rules.

## Install and package

```bash
cmake --install build-cmake --prefix /usr/local
```

installs the binary to `/usr/local/bin`, the desktop entry to
`/usr/local/share/applications/webkit-browser.desktop`, the icon to
`/usr/local/share/icons/hicolor/scalable/apps/webkit-browser.svg` and the resources to
`/usr/local/share/webkit-browser/resources` (the app finds them relative to the binary:
`../share/webkit-browser/resources`).

For a relocatable archive:

```bash
scripts/package-linux.sh
# -> dist/webkit-browser-linux-<arch>.tar.gz
sudo tar -C /usr/local -xzf dist/webkit-browser-linux-<arch>.tar.gz
```

## Runtime notes and troubleshooting

* **X11 is required for the embedded view.** `main.cpp` forces `QT_QPA_PLATFORM=xcb` and
  `GDK_BACKEND=x11` before Qt starts, because Wayland does not allow a foreign window to be
  reparented into another application's window. On a Wayland desktop the app therefore runs
  through XWayland (installed by default on GNOME, KDE, Xfce, etc.); no configuration is needed.
* **Blank or unpainted web area.** Check that the X11 platform plugin for Qt 6 is installed
  (`qt6-qpa-plugins` / part of `qt6-base`). A pure Wayland session without XWayland cannot host
  the WebKitGTK view.
* **`libwebkit2gtk-4.1.so` not found at runtime.** Install the runtime package
  (`libwebkit2gtk-4.1-0` on Debian/Ubuntu, `webkit2gtk4.1` on Fedora/Arch).
* **WebKit sandbox messages on startup.** WebKitGTK starts its sandboxed web/content processes
  on first page load. In containers or CI environments without user namespaces you can set
  `WEBKIT_DISABLE_SANDBOX_THIS_IS_DANGEROUS=1` for smoke tests only.
* **HiDPI scaling.** Qt 6 handles fractional scaling automatically; set `QT_SCALE_FACTOR` only
  for testing.
* **Share button.** On Linux the Share button copies a shareable text/link summary to the
  clipboard and opens the desktop's `mailto:` handler if one is configured; macOS uses
  `NSSharingServicePicker` (`desktop/mac/share.mm`).
* **Manifest V2 extensions.** Linux uses the browser's own Manifest V2 engine
  (`core/src/extensions.cpp`, `core/src/extension_runtime.cpp`, `resources/js/shim.js`,
  `core/src/extension_pages.cpp`), injected as WebKit user scripts with a
  `window.webkit.messageHandlers.safariExt` bridge, because WebKitGTK has no `WKWebExtension`.
  Content blocking uses the native `WebKitUserContentFilter` compiled from
  `resources/content-blocker.json` plus the uBlock Origin / EasyList filter lists compiled by
  `core/src/adblock.cpp` (with an injected CSS fallback if compiling fails). The first tab
  navigation is held until the async filter compile finishes. File › Import Cookies from
  Firefox… adds the cookies with `webkit_cookie_manager_add_cookie` (libsoup 3
  `SoupCookie`, SameSite policy kept).
* **Building in CI.** If a build runs longer than 30 minutes (for example a WebKitGTK built from
  source), run it inside a `screen` session as described in `ci/README.md` and
  `ci/runner-setup.md`.

## What is verified

The Linux target is the reference port of this repository: the CMake project configures and
builds all targets (`browser_core`, `browser_engine`, `webkit-browser`, `core_tests`) on Linux
with Qt 6 and WebKitGTK 4.1, and the browser was run on X11 to check the start page, tabs,
address bar, find-in-page, sidebar, bookmarks bar, Reader, extension injection and storage.
