# Building GWB on Unix-like systems (BSD, illumos, Solaris, OpenIndiana)

The Unix-like port of GWB targets **FreeBSD, OpenBSD, NetBSD, illumos (OpenIndiana, OmniOS),
Solaris 11.4 and other Unix-like systems** with an X11 display. It uses:

| Component | Role |
|---|---|
| **WPE WebKit 2.54** (`wpe-webkit-2.0`, `wpe-platform-2.0`) | Rendering engine (WebKit, not Chromium/Blink, no Rust) |
| **In-tree WPEPlatform X11 backend** (`engine/unix/wpe_x11.cpp`) | Small `WPEDisplay` / `WPEToplevel` / `WPEView` implementation on EGL + Xlib; no WPEPlatformGTK. Exposes the DRM render node (`/dev/dri/renderD*`) to WebKit so the web process renders with the GPU |
| **EGL + GLES2** | GPU compositor in `engine/unix/engine_wpe.cpp`: imports WebKit's DMA-BUF/EGL frames as `EGLImage` textures, composites them with GLES2 into an FBO and reads back pixels for the X11 pixmap (shared-memory fallback when no GPU/DRM device is available) |
| **Xlib + cairo** | Native X11 window, **Firefox-style tabs in the title bar**, toolbar, menus and dialogs drawn directly with cairo |
| **GLib main loop** | X11 event source, timers and idle callbacks |
| **libsoup 3** | Optional filter-list downloads for GWB Shield |
| CMake ≥ 3.21, Ninja (optional), pkg-config, Python 3 | Build |

**There is no GTK, no Qt and no WebKitGTK on this target**, and WPEPlatformGTK is not used.
The engine is `engine/unix/engine_wpe.cpp`; the frontend is `unix/src/` (plain C++ with Xlib
and cairo). Qt is only used by the separate macOS desktop build.

## The window (Firefox approach)

The browser draws its own window contents on a plain X11 window:

- **Tabs live in the client-side title bar**: tab strip, a `+` button and the window buttons
  (minimize, maximize/restore, close) share the top bar, like Firefox on Linux/BSD.
- The title bar is client-side decorated when the window manager supports EWMH
  `_NET_WM_MOVERESIZE` and `_NET_WM_STATE` (Motif hints remove the WM frame); otherwise the
  window keeps the window manager title bar and the tab strip moves to its own row below it.
  Dragging the title bar uses `_NET_WM_MOVERESIZE`; double-click toggles maximize.
- A compact navigation toolbar below it: Back, Forward, Reload/Stop, Home, address/search
  field, **Shield** button and the menu button.
- The browser chrome is painted with cairo into an X11 window. WebKit frames arrive as GPU
  buffers (DMA-BUF backed `WPEBuffer`s) when the GPU path is active and are composited with
  EGL/GLES2 before being copied into an X11 pixmap with `XPutImage`/`XCopyArea`; shared-memory
  `WPEBufferSHM` buffers (ARGB8888) are blitted directly.
- X11 input (pointer motion, buttons, scroll wheel, keys) is translated into `WPEEvent`
  objects and sent to the WPE view; no custom IME, clipboard or cursor module is included.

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
- History overlay, settings overlay (search engine, homepage, custom user agent, JavaScript,
  popup blocking, cross-site tracking, Shield on/off, session restore, clear on exit, clear
  history), JavaScript dialogs, popup blocker, process-crash auto-reload guard, error banner.

Not included in the lean Unix frontend (present in the full Qt desktop app on macOS):
MV2 extension host, download manager, bookmarks/reading-list UI, Find on Page, Reader mode,
form autofill, Firefox cookie import, share dialog. Also not included: system clipboard
integration, input method support and custom mouse cursor changes (WPE falls back to its
XKB/headless defaults), and HiDPI scale factors (24/32-bit X visual expected).

### Size/RAM/CPU optimizations

- Compile flags: `-Os -ffunction-sections -fdata-sections`, linker `--gc-sections`, optional
  LTO (`-DWB_UNIX_LTO=ON`, the default). The shared core is a static library, so unused
  code is dropped from the final executable.
- One **WPE display** and one **WebKit network session per profile** are shared by all tabs
  (one compositor connection, one network process, shared HTTP cache and cookies) instead of
  one per tab.
- Lazy background tab loading on session restore; background tab views are unmapped.
- No widget toolkit in the UI process: only Xlib, cairo, GLib and GLES2 on top of WPE WebKit.
- GPU compositing: WebKit's web process renders with the GPU (DMA-BUF + EGL) and the engine
  composites with GLES2 on the UI process side; the shared-memory blit path is kept as a
  fallback for systems without a usable DRM render node or EGL display.
- Native WebKit content-blocker rules instead of injecting a large JS filter engine into
  every page.
- Filter lists are compiled to JSON once and cached; startup only reads the cache when the
  lists did not change.
- Smooth scrolling disabled in the engine settings, no favicon polling/heartbeat timers.

## Dependencies

Required:

- C++17 compiler (GCC or Clang)
- CMake ≥ 3.21, pkg-config, Python 3 (for embedding the shared JS resources), `bash`
- WPE WebKit **≥ 2.54** development files (`wpe-webkit-2.0`, `wpe-platform-2.0`,
  `wpe-1.0` headers, JavaScriptCore headers bundled with WPE WebKit)
- GLib 2 development files (`glib-2.0`, `gio-2.0`; usually pulled in by WPE WebKit)
- X11 client library development files (`x11`, plus `xorgproto` headers)
- cairo with Xlib support (`cairo-xlib`)
- EGL development files (`egl`) and the Khronos headers (`KHR/khrplatform.h`, usually from
  `libgl-dev` / `mesa-libGL-devel` / `libglvnd-dev`); the UI process initializes EGL on the
  X11 display so the web process can render with EGL
- OpenGL ES 2 development files (`glesv2`, e.g. `libgles-dev` on Debian/Ubuntu,
  `mesa-libGLES-devel` on Fedora, `mesa` on OpenBSD/NetBSD); used by the GPU compositor
- libsoup 3 (`libsoup-3.0`)

WPEPlatformGTK is **not** needed, and GTK is **not** needed.

### Debian sid / testing (CI environment)

```sh
sudo apt-get update
sudo apt-get install -y build-essential cmake ninja-build pkg-config python3 \
    libwpewebkit-2.0-dev libx11-dev libcairo2-dev libegl-dev libgl-dev libgles-dev libsoup-3.0-dev
```

Debian testing/sid currently ships WPE WebKit 2.54; older Debian/Ubuntu releases ship an
older WPE WebKit and must build WPE WebKit 2.54 from source first.

### FreeBSD

```sh
pkg install cmake ninja pkgconf python3 libX11 libxcb cairo libsoup3 libglvnd libepoxy
# Install WPE WebKit >= 2.54 (ports package `wpewebkit` when it is new enough; otherwise build
# WPE WebKit 2.54 from https://github.com/WebKit/WebKit with the WPE port for FreeBSD).
```

### OpenBSD

```sh
pkg_add cmake ninja pkgconf python3 x11-libs/libX11 cairo libsoup3 libepoxy mesa
# Install WPE WebKit >= 2.54 from ports or build it from source.
```

### NetBSD (pkgsrc)

```sh
pkgin install cmake ninja-base pkgconf python313 x11-libs/libX11 cairo libsoup3 mesa
# Install WPE WebKit >= 2.54 from pkgsrc (`wpe-webkit`) or build it from source.
```

### OpenIndiana / illumos / Solaris 11.4

Install the compiler, CMake, Ninja, pkg-config, Python 3, Git, X11 development headers, cairo,
EGL/Mesa (`KHR/khrplatform.h`), GLib and libsoup 3 from your package repository (on
OpenIndiana use `pkg install` with the `developer/build/...`, `library/desktop/cairo`,
`system/library/mozilla-nss`-style and `library/libsoup3` packages plus the X11 and Mesa
headers; on Solaris 11.4 use `pkg install` with the matching `library/` and
`developer/` packages). **WPE WebKit 2.54 is not part of the illumos/Solaris package sets
yet**, so build it from source first:

1. Build and install libwpe and WPE WebKit 2.54 from https://github.com/WebKit/WebKit using
   its WPE port (WPE WebKit 2.54 contains WPEPlatform 2.54, including the
   `wpe-platform-2.0` pkg-config module and the `wpe-platform/wpe` headers). It needs
   GLib/GObject/GIO, libsoup 3, libepoxy, Cairo and the usual WebKit build tools.
2. Build GWB (below). No extra platform library build is needed.

## GPU acceleration

WebKit renders pages with the GPU, and the lean X11 frontend composites the GPU frames itself:

- `engine/unix/wpe_x11.cpp` queries the EGL display for its DRM device
  (`EGL_EXT_device_query` / `eglQueryDeviceStringEXT`) and implements the
  `WPEDisplay::get_drm_device` vfunc; when the extension is unavailable it probes
  `/dev/dri/renderD128` … `/dev/dri/renderD135`. With a render node exposed, the WPE web process
  uses its GPU/GBM path and delivers `WPEBuffer`s backed by DMA-BUF instead of shared memory.
- `engine/unix/engine_wpe.cpp` imports the frame with `wpe_buffer_import_to_egl_image`, wraps it
  as a `GL_TEXTURE_2D` texture and composites it with a small GLES2 shader into an FBO
  (`EglCompositor`, one shared pbuffer context per EGL display). `glReadPixels` reads the frame
  back, flips it top-down and converts RGBA to the BGRX layout the X11 pixmap expects.
- Shared-memory `WPEBufferSHM` frames keep the direct `XPutImage` blit. If the GPU import or
  compositor setup fails (no DRM render node, EGL without the needed extensions, software
  rendering), the engine falls back to `wpe_buffer_import_to_pixels` and the CPU blit path.
- On startup the engine prints a short `[gwb]` line on stderr that says whether the GPU
  compositor path is active or the shared-memory fallback is used.

A working EGL implementation for X11 (Mesa or a vendor driver) and access to a DRM render node
(`/dev/dri/renderD*`, usually granted to local seats through logind/udev) are required for the
GPU path. In VMs, remote X sessions or containers without `/dev/dri` the browser still runs on
the shared-memory fallback.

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
| `PKG_CONFIG_PATH` | (system) | Where pkg-config finds WPE WebKit and other libraries |
| `WEBKIT_BROWSER_DATA_DIR` | `$XDG_DATA_HOME/gwb` or `~/.local/share/gwb` | Profile, settings, history, filter lists and cache |
| `WEBKIT_BROWSER_RESOURCES` | compiled-in `resources/` path | Override the resources directory |

Install system-wide:

```sh
cmake --install build-unix --prefix /usr/local
```

`scripts/package-unix.sh` creates a source tarball
`dist/webkit-browser-unix-<suffix>.tar.gz` (and `.sha256`); the hosted CI publishes that source
tarball instead of a Linux binary because each BSD/illumos system links against its own
WPE WebKit and X11/cairo build.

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

- **`cannot open the X11 display (is DISPLAY set?)`.** The port is an X11 client; set
  `DISPLAY` (for example `DISPLAY=:0`) or run it inside an X11 session. Pure Wayland sessions
  need XWayland. No Wayland backend is included.
- **`CMake Error: ... wpe-platform-2.0` / `wpe-webkit-2.0` not found.** Install WPE WebKit
  ≥ 2.54 development files; on systems without a package, build WPE WebKit 2.54 from source
  and point `PKG_CONFIG_PATH` at its `pkgconfig` directory.
- **EGL / `KHR/khrplatform.h` missing.** Install the EGL and GL/Mesa development packages
  (`libegl-dev` and `libgl-dev` on Debian/Ubuntu, `libglvnd` on FreeBSD, `mesa` on
  OpenBSD/NetBSD). The WPE display is initialized with `eglGetDisplay` on the X11 `Display*`
  and needs a working EGL implementation for X11.
- **`WPE display connection failed` / EGL initialization fails on startup.** Check that the
  X server offers GLX/EGL (Mesa or vendor driver) and that the web process helper
  (`WPEWebProcess`) matches the installed WPE WebKit version.
- **WPE WebKit is too old.** `wpe-webkit-2.0 >= 2.54` is required (WPEPlatform API). Check
  with `pkg-config --modversion wpe-webkit-2.0`.
- **Blank or stale page area.** Check the `[gwb]` GPU compositor status line printed at
  startup. If the GPU path fails on a particular driver, run with software GL
  (`LIBGL_ALWAYS_SOFTWARE=1`) or without `/dev/dri` access to use the shared-memory fallback.
  Make sure the X server supports the default 24/32-bit TrueColor visual and that no compositor
  interferes with `XPutImage` on the browser window.
- **Filter list update fails.** The browser needs outbound HTTPS access; settings and the list
  cache still work offline with the built-in rules in `resources/content-blocker.json`.

## CI status

The Unix port is compile-tested in CI inside a Debian sid container: WPE WebKit 2.54 and the
X11/cairo/EGL development packages are installed from Debian, the browser is compiled with
CMake/Ninja/LTO and `core_tests` is run. The real X11/WPE window has not been run in this
sandbox, and runtime behavior on FreeBSD, OpenBSD, NetBSD, illumos/Solaris and OpenIndiana
has not been tested here.
