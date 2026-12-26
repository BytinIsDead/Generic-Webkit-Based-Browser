# Building GWB on Unix-like systems (BSD, illumos, Solaris, OpenIndiana)

The Unix-like port of GWB targets **FreeBSD, OpenBSD, NetBSD, illumos (OpenIndiana, OmniOS),
Solaris 11.4 and other Unix-like systems** with an X11 display. It uses:

| Component | Role |
|---|---|
| **WPE WebKit 2.54** (`wpe-webkit-2.0`, `wpe-platform-2.0`) | Rendering engine (WebKit, not Chromium/Blink, no Rust) |
| **In-tree WPEPlatform X11 backend** (`engine/unix/wpe_x11.cpp`) | Small `WPEDisplay` / `WPEToplevel` / `WPEView` implementation on EGL + Xlib; no WPEPlatformGTK. Exposes the DRM render node (`/dev/dri/renderD*`) to WebKit so the web process renders with the GPU |
| **EGL + GLES2** | GPU compositor in `engine/unix/engine_wpe.cpp`: imports WebKit's DMA-BUF/EGL frames as `EGLImage` textures, composites them with GLES2 into an FBO and reads back pixels for the X11 pixmap (shared-memory fallback when no GPU/DRM device is available) |
| **Xlib + cairo** | Native X11 window with the window manager title bar, **Safari-style old-Safari brushed-metal toolbar and a tab strip below it**, menus and dialogs drawn directly with cairo |
| **GLib main loop** | X11 event source, timers and idle callbacks |
| **libsoup 3** | Optional filter-list downloads for GWB Shield |
| CMake ≥ 3.21, Ninja (optional), pkg-config, Python 3 | Build |

**There is no GTK, no Qt and no WebKitGTK on this target**, and WPEPlatformGTK is not used.
The engine is `engine/unix/engine_wpe.cpp`; the frontend is `unix/src/` (plain C++ with Xlib
and cairo; the macOS app uses native AppKit and no Qt either).

> **Engine availability limit (BSD / illumos / Solaris).** Upstream WPE WebKit is developed
> for Linux only (WPEPlatform and its DRM/GBM path assume Linux). FreeBSD, OpenBSD, NetBSD
> and OpenIndiana package **WebKitGTK**, not WPE WebKit, and this project deliberately does
> not use GTK or WebKitGTK. The source in `engine/unix/` and `unix/src/` contains no Linux
> kernel API calls, but building and running it on a BSD or Solaris/illumos system requires
> first porting WPE WebKit 2.54 to that system; that has not been done or tested. There is no
> ready-to-install WPE WebKit package on those systems, so treat BSD/Solaris support as an
> unverified porting target, not as a working build.

## The window (Safari approach)

The window manager draws the native title bar (showing the page title); the browser draws the
client area on a plain X11 window:

- **Toolbar on top**: an old-Safari brushed-metal toolbar with a conjoined glossy back/forward
  capsule, New Tab `+`, a centered smart search field (padlock for HTTPS, warning triangle for
  HTTP, with the GWB Shield and reload/stop buttons inside the field) and the menu button.
- **Tab strip below the toolbar**: shown when two or more tabs are open (hidden with one tab,
  like old Safari); rounded-top tabs with a site globe icon, title, close button and a dim
  title with a `z` badge while the tab is unloaded.
- The chrome is painted with cairo: one cached 512x96 brushed-aluminium tile is stretched over
  the toolbar and tab strip, so repainting stays cheap. Primary buttons use an Aqua blue gloss,
  secondary buttons a white gloss and toggles are gloss pills.
- WebKit frames arrive as GPU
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
  popup blocking, cross-site tracking, Shield on/off, session restore, clear on exit, unload
  idle tabs, clear history), JavaScript dialogs, popup blocker, process-crash auto-reload guard,
  error banner.
- Automatic tab unloading: idle background tabs free their WPE engine and reload when selected.
  The idle limit is 2 minutes on a machine with fewer than 2 CPU cores or 4 GB RAM or less
  (`browser::util::tabUnloadLowHardware()`), and 15 minutes otherwise, or about 10 seconds when
  Linux `/proc/meminfo` reports less than 256 MB of `MemAvailable`. The active tab, loading
  tabs, tabs with a crash-reload timer and dialogs are never unloaded. The Settings toggle
  **Unload idle tabs** (stored as `sleepBackgroundTabs` in `settings.json`) turns it off.

Not included in the lean Unix frontend (present in the native AppKit app on macOS):
MV2 extension host, download manager, bookmarks/reading-list UI, Find on Page, Reader mode,
form autofill, Firefox cookie import, share dialog. Also not included: system clipboard
integration, input method support and custom mouse cursor changes (WPE falls back to its
XKB/headless defaults), and HiDPI scale factors (24/32-bit X visual expected).

### Low-end machine profile

`browser::util::lowEndDevice()` detects machines with 4 GB RAM or less, or two CPU cores or
fewer; `browser::util::tabUnloadLowHardware()` is the tab-unloading rule (true with fewer than
2 CPU cores, for example 1 core, or 4 GB RAM or less); `GWB_LOW_END=1` / `GWB_LOW_END=0`
overrides both detections. On such machines the Unix
port:

- shares one `WebKitWebContext` per profile in addition to the shared WPE display and network
  session;
- uses the document-browser cache model instead of the full web-browser cache, disables page
  cache, WebGL, WebAudio and 2D canvas acceleration (smooth scrolling is always off);
- applies a 768 MB WebKit memory-pressure budget (conservative policy at 35 %, strict at
  55 %, polled every 2 seconds) so web processes release memory sooner;
- shows 6 Top Sites instead of 12 on the start page;
- reuses one GPU readback buffer and one GL texture instead of allocating them per frame;
- blits only the page area for WebKit frames (the cairo-drawn chrome is not repainted per
  frame) and pauses tab rendering while the window is minimized or fully obscured;
- unloads idle background tabs (2 minutes on machines with fewer than 2 CPU cores or 4 GB
  RAM or less, 15 minutes otherwise, about 10 seconds under low memory) and reloads them when
  selected.

### Speed and size optimizations

- Compile flags: `-O3 -ffunction-sections -fdata-sections -fno-semantic-interposition`,
  linker `--gc-sections`, optional LTO (`-DWB_UNIX_LTO=ON`, the default). The shared core is a
  static library, so unused code is still dropped from the final executable. The distribution
  WPE WebKit library is used as-is (JIT is enabled in distro builds).
- One **WPE display**, one **WebKitWebContext per profile** and one **WebKit network session
  per profile** are shared by all tabs (one compositor connection, one web process pool, one
  network process, shared HTTP cache and cookies) instead of one per tab.
- Lazy background tab loading on session restore; background tab views are unmapped and the
  active view is hidden while the window is minimized or fully obscured.
- No widget toolkit in the UI process: only Xlib, cairo, GLib and GLES2 on top of WPE WebKit.
- GPU compositing: WebKit's web process renders with the GPU (DMA-BUF + EGL) and the engine
  composites with GLES2 on the UI process side; the shared-memory blit path is kept as a
  fallback for systems without a usable DRM render node or EGL display.
- Native WebKit content-blocker rules instead of injecting a large JS filter engine into
  every page.
- Filter lists are compiled to JSON once and cached; startup only reads the cache when the
  lists did not change.
- Smooth scrolling disabled in the engine settings, no favicon polling/heartbeat timers.
- The brushed-metal chrome tile is generated once and cached; `syncActiveBounds()` skips
  redundant `setBounds` IPC calls, and switching tabs hides only the previous tab's view.
- Idle background tab unloading frees the WPE engine of tabs you are not using.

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
# No WPE WebKit package exists: FreeBSD packages www/libwpe (the small library, not the
# WebKit engine) and WebKitGTK. To use this port you must build/port WPE WebKit 2.54 from
# source yourself; WPEPlatform/DRM is Linux-only upstream and this has not been tested.
```

### OpenBSD

```sh
pkg_add cmake ninja pkgconf python3 x11-libs/libX11 cairo libsoup3 libepoxy mesa
# No WPE WebKit package exists (only www/libwpe and WebKitGTK). Port/build WPE WebKit 2.54
# from source; not tested.
```

### NetBSD (pkgsrc)

```sh
pkgin install cmake ninja-base pkgconf python313 x11-libs/libX11 cairo libsoup3 mesa
# No WPE WebKit package exists (pkgsrc has WebKitGTK). Port/build WPE WebKit 2.54 from
# source; not tested.
```

### OpenIndiana / illumos / Solaris 11.4

Install the compiler, CMake, Ninja, pkg-config, Python 3, Git, X11 development headers, cairo,
EGL/Mesa (`KHR/khrplatform.h`), GLib and libsoup 3 from your package repository (on
OpenIndiana use `pkg install` with the `developer/build/...`, `library/desktop/cairo`,
`system/library/mozilla-nss`-style and `library/libsoup3` packages plus the X11 and Mesa
headers; on Solaris 11.4 use `pkg install` with the matching `library/` and
`developer/` packages). **WPE WebKit 2.54 is not part of the illumos/Solaris package sets**
(OpenIndiana packages WebKitGTK instead), so build/port WPE WebKit from source first; WPE's
DRM/GBM path has no illumos/Solaris support upstream, so this is untested:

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
`build-unix` is reused between runs, so only changed files are compiled and linked again.
When `ccache` or `sccache` is in `PATH`, CMake uses it as the compiler launcher for the
browser's own sources (Makefile/Ninja generators only); set `WB_COMPILER_CACHE=OFF` to
disable this. The CI container installs `ccache` and keeps its cache directory
(`CCACHE_DIR`) between GitHub Actions runs.
Environment variables:

| Variable | Default | Purpose |
|---|---|---|
| `BUILD_DIR` | `./build-unix` | Build directory |
| `BUILD_TYPE` | `Release` | CMake build type |
| `JOBS` | CPU count | Parallel build jobs |
| `WB_UNIX_LTO` | `ON` | Link-time optimization (`-flto`) |
| `WB_COMPILER_CACHE` | `ON` | Use `ccache`/`sccache` as compiler launcher when available |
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
