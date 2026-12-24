# Building GWB on Unix-like systems (BSD, illumos, Solaris, OpenIndiana)

The Unix-like port of GWB targets **FreeBSD, OpenBSD, NetBSD, illumos (OpenIndiana, OmniOS),
Solaris 11.4 and other Unix-like systems**. It uses:

| Component | Role |
|---|---|
| **WPE WebKit 2.54** (`wpe-webkit-2.0`, `wpe-platform-2.0`) | Rendering engine (WebKit, not Chromium/Blink, no Rust) |
| **WPEPlatformGTK** (`wpe-platform-gtk-1.0`) | Renders the WPE view into a native GTK4 widget |
| **GTK 4.16 or newer** | Native client-side window, **Firefox-style tabs in the title bar**, toolbar, popovers, dialogs |
| **libsoup 3** | Optional filter-list downloads for GWB Shield |
| CMake ≥ 3.21, Ninja (optional), pkg-config, Python 3 | Build |

**There is no Qt and no WebKitGTK on this target.** The engine is
`engine/unix/engine_wpe.cpp` (WPE WebKit through WPEPlatformGTK); the frontend is `unix/src/`
(plain GTK4 C++). Qt is only used by the separate Windows and macOS desktop builds.

## The window (Firefox approach)

On Unix-like systems the browser is a normal native GTK4 window:

- **Tabs live in the client-side title bar** (`GtkHeaderBar`), like Firefox on Linux/BSD:
  tab strip, a `+` button, and the window buttons share one bar.
- A compact navigation toolbar below it: Back, Forward, Reload/Stop, Home, address/search
  entry, **Shield** button and the menu button.
- Client-side decorations, system GTK theme, no custom titlebar drawing, no Qt chrome.

Keyboard shortcuts: `Ctrl+T` new tab, `Ctrl+Shift+P` new private tab, `Ctrl+W` close tab,
`Ctrl+L` focus address bar, `Ctrl+R` / `F5` reload, `Alt+Left` / `Alt+Right` back/forward,
`Alt+Home` home, `Ctrl+Tab` / `Ctrl+Shift+Tab` next/previous tab, `Ctrl+H` history,
`Ctrl+,` settings, `Ctrl+=` / `Ctrl+-` / `Ctrl+0` zoom, `Ctrl+Q` quit. `Esc` in the address
bar returns focus to the page.

## Lean feature set (size, RAM and CPU)

The Unix port deliberately keeps a small, fast feature set:

Included:

- Tabs, private tabs, navigation, zoom, session restore (background tabs are restored
  **lazily** — their web process and WPE view are only created when the tab is selected).
- Built-in start page with Top Sites from history (no per-tab JS heartbeat polling).
- Smart address/search bar with Google, DuckDuckGo, Bing, Brave, Ecosia and Startpage.
- **GWB Shield**: `resources/content-blocker.json` built-in rules, the ABP/uBlock filter-list
  compiler (`core/src/adblock.cpp`), per-site allowlist and "Update filter lists"
  (libsoup 3). Rules are compiled once and cached (`<dataDir>/adblock-cache.json`), compiled
  to a native WebKit user content filter and applied by WebKit itself — no per-request JS
  filtering.
- History dialog, settings dialog (search engine, homepage, custom user agent, JavaScript,
  popup blocking, cross-site tracking, Shield on/off, session restore, clear on exit, clear
  history), native JavaScript dialogs, popup blocker, process-crash auto-reload guard, error
  banner.
- System GTK theme, no custom theme engine or metal texture rendering.

Not included in the lean Unix frontend (present in the full Qt desktop app on Windows/macOS):
MV2 extension host, download manager, bookmarks/reading-list UI, Find on Page, Reader mode,
form autofill, Firefox cookie import, share dialog.

### Size/RAM/CPU optimizations

- Compile flags: `-Os -ffunction-sections -fdata-sections`, linker `--gc-sections`, optional
  LTO (`-DWB_UNIX_LTO=ON`, the default). The shared core is a static library, so unused
  code is dropped from the final executable.
- One **WPE display** and one **WebKit network session per profile** are shared by all tabs
  (one compositor connection, one network process, shared HTTP cache and cookies) instead of
  one per tab.
- Lazy background tab loading on session restore.
- Native GTK4 chrome (no extra WebView, no Electron-like runtime).
- Native WebKit content-blocker rules instead of injecting a large JS filter engine into
  every page.
- Filter lists are compiled to JSON once and cached; startup only reads the cache when the
  lists did not change.
- Smooth scrolling disabled in the engine settings, no favicon polling/heartbeat timers.

## Dependencies

Required:

- C++17 compiler (GCC or Clang)
- CMake ≥ 3.21, pkg-config, Python 3 (for embedding the shared JS resources), `bash`
- GTK 4 **≥ 4.16** development files (`gtk4`)
- WPE WebKit **≥ 2.54** development files (`wpe-webkit-2.0`, `wpe-platform-2.0`,
  `wpe-1.0` headers, JavaScriptCore headers bundled with WPE WebKit)
- libsoup 3 (`libsoup-3.0`)
- WPEPlatformGTK (`wpe-platform-gtk-1.0`), built from source with meson + ninja; it also
  needs `gmodule-2.0` (GLib) and `epoxy ≥ 1.4`

WPEPlatformGTK is new and is **not packaged by most distributions or BSD/illumos ports yet**.
`scripts/build-wpe-platform-gtk.sh` clones it from
`https://github.com/Igalia/wpe-platform-gtk` at the pinned commit tested by CI, builds it with
Meson and installs it to `/usr/local` (override with `PREFIX=...`).

### Debian sid / testing (CI environment)

```sh
sudo apt-get update
sudo apt-get install -y build-essential cmake ninja-build pkg-config python3 git meson \
    libwpewebkit-2.0-dev libgtk-4-dev libsoup-3.0-dev libepoxy-dev
sudo bash scripts/build-wpe-platform-gtk.sh
sudo ldconfig
```

Debian testing/sid currently ships WPE WebKit 2.54; older Debian/Ubuntu releases ship an
older WPE WebKit and must build WPE WebKit 2.54 from source first.

### FreeBSD

```sh
pkg install cmake ninja pkgconf python3 git meson gtk4 libsoup3 libepoxy xkbcommon
# Install WPE WebKit >= 2.54 (ports package `wpewebkit` when it is new enough; otherwise build
# WPE WebKit 2.54 from https://github.com/WebKit/WebKit with the WPE port for FreeBSD).
sudo bash scripts/build-wpe-platform-gtk.sh
sudo ldconfig
```

### OpenBSD

```sh
pkg_add cmake ninja pkgconf python3 git meson gtk4 libsoup3 libepoxy libxkbcommon
# Install WPE WebKit >= 2.54 from ports or build it from source.
doas bash scripts/build-wpe-platform-gtk.sh
```

### NetBSD (pkgsrc)

```sh
pkgin install cmake ninja-base pkgconf python313 git meson gtk4 libsoup3 libepoxy libxkbcommon
# Install WPE WebKit >= 2.54 from pkgsrc (`wpe-webkit`) or build it from source.
su -c 'bash scripts/build-wpe-platform-gtk.sh'
```

### OpenIndiana / illumos / Solaris 11.4

Install the compiler, CMake, Ninja, pkg-config, Python 3, Git, Meson, GTK 4 ≥ 4.16, libsoup 3,
libepoxy and libxkbcommon from your package repository (on OpenIndiana `pkg install` the
corresponding `developer/build/...`, `library/desktop/gtk4`, `library/libsoup3` packages; on
Solaris 11.4 use `pkg install` with the matching `library/` packages). **WPE WebKit 2.54 and
WPEPlatformGTK are not part of the illumos/Solaris package sets yet**, so build them from
source first:

1. Build and install libwpe and WPE WebKit 2.54 from https://github.com/WebKit/WebKit using
   its WPE port (WPE WebKit 2.54 contains WPEPlatform 2.54, including the
   `wpe-platform-2.0` pkg-config module needed by WPEPlatformGTK). It needs GLib/GObject/GIO,
   libsoup 3, libepoxy, libxkbcommon, Cairo and the usual WebKit build tools.
2. Build and install WPEPlatformGTK:
   `sudo bash scripts/build-wpe-platform-gtk.sh` (then run `ldconfig` if your system uses it).
3. Build GWB (below).

## Build and run

```sh
./scripts/build-unix.sh              # builds into ./build-unix (override BUILD_DIR=...)
./build-unix/webkit-browser https://example.com
./build-unix/core_tests              # shared-core tests (also built by the script)
```

`scripts/build-unix.sh` checks the pkg-config modules first and prints what is missing.
Environment variables:

| Variable | Default | Purpose |
|---|---|---|
| `BUILD_DIR` | `./build-unix` | Build directory |
| `BUILD_TYPE` | `Release` | CMake build type |
| `JOBS` | CPU count | Parallel build jobs |
| `WB_UNIX_LTO` | `ON` | Link-time optimization (`-flto`) |
| `BUILD_ARGS` | (unset) | Extra CMake arguments |
| `PKG_CONFIG_PATH` | (system) | Add `/usr/local/lib/pkgconfig` when WPEPlatformGTK is in `/usr/local` |
| `WEBKIT_BROWSER_DATA_DIR` | `$XDG_DATA_HOME/gwb` or `~/.local/share/gwb` | Profile, settings, history, filter lists and cache |
| `WEBKIT_BROWSER_RESOURCES` | compiled-in `resources/` path | Override the resources directory |

Install system-wide:

```sh
cmake --install build-unix --prefix /usr/local
ldconfig        # on systems using ldconfig, so libwpeplatform-gtk is found at runtime
```

`scripts/package-unix.sh` creates a source tarball
`dist/webkit-browser-unix-<suffix>.tar.gz` (and `.sha256`); the hosted CI publishes that source
tarball instead of a Linux binary because each BSD/illumos system links against its own
GTK4/WPE WebKit build.

## Running and data directory

At startup GWB creates:

- `<dataDir>/settings.json` — preferences and the Shield allowlist
- `<dataDir>/history.json` — browsing history
- `<dataDir>/session.json` — open tabs (restored on next start when enabled)
- `<dataDir>/webkit-data/`, `<dataDir>/webkit-cache/` — WebKit network session data/cache
- `<dataDir>/content-filters/` — compiled WebKit user content filter cache
- `<dataDir>/adblock-cache.json`, `.sig`, `.stats` — compiled filter-list cache
- `<dataDir>/filters/*.txt` — downloaded filter lists

Private tabs use an ephemeral WPE network session and are never written to history or the
saved session.

## Troubleshooting

- **`CMake Error: ... wpe-platform-gtk-1.0` not found.** Build WPEPlatformGTK with
  `sudo bash scripts/build-wpe-platform-gtk.sh` and, if needed, set
  `PKG_CONFIG_PATH=/usr/local/lib/pkgconfig:$PKG_CONFIG_PATH`.
- **`error while loading shared libraries: libwpeplatform-gtk.so`.** Run `ldconfig`, add
  `/usr/local/lib` to your loader configuration, or rebuild with an appropriate rpath.
- **`WPE display connection failed` on startup.** WPEPlatformGTK needs a working GTK4 display
  with EGL (X11 or Wayland), like other GTK apps.
- **GTK4 is too old.** `gtk4 >= 4.16` is required by WPEPlatformGTK. Check with
  `pkg-config --modversion gtk4`.
- **WPE WebKit is too old.** `wpe-webkit-2.0 >= 2.54` is required (WPEPlatform API). Check
  with `pkg-config --modversion wpe-webkit-2.0`.
- **Filter list update fails.** The browser needs outbound HTTPS access; settings and the list
  cache still work offline with the built-in rules in `resources/content-blocker.json`.

## CI status

The Unix port is compile-tested in CI inside a Debian sid container: WPE WebKit 2.54 is
installed from Debian, WPEPlatformGTK is built from source at the pinned commit, the browser
is compiled with CMake/Ninja/LTO and `core_tests` is run. The real GTK4/WPE window has not been
run in this sandbox, and runtime behavior on FreeBSD, OpenBSD, NetBSD, illumos/Solaris and
OpenIndiana has not been tested here.
