#!/usr/bin/env bash
# Builds GWB for Unix-like systems (BSD, illumos/Solaris/OpenIndiana, other Unix):
# WPE WebKit 2.54 + in-tree WPEPlatform X11 backend + raw Xlib/cairo frontend.
# No GTK, no Qt, no WebKitGTK, no WPEPlatformGTK.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${BUILD_DIR:-${ROOT}/build-unix}"
BUILD_TYPE="${BUILD_TYPE:-Release}"
JOBS="${JOBS:-$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)}"
WB_UNIX_LTO="${WB_UNIX_LTO:-ON}"
WB_COMPILER_CACHE="${WB_COMPILER_CACHE:-ON}"

if ! command -v pkg-config >/dev/null 2>&1; then
    echo "error: pkg-config is required (install pkgconf or pkg-config)" >&2
    exit 1
fi

missing=0
check_module() {
    if ! pkg-config --exists "$1"; then
        echo "error: missing pkg-config module '$1'${2:+ ($2)}" >&2
        missing=1
    fi
}
check_module "wpe-webkit-2.0 >= 2.54" "WPE WebKit 2.54 or newer development files"
check_module "wpe-platform-2.0" "WPEPlatform headers (normally shipped with WPE WebKit 2.54)"
check_module "glib-2.0" "GLib 2 development files"
check_module "x11" "X11 client library development files"
check_module "cairo-xlib" "cairo with Xlib surface support"
check_module "egl" "EGL development files"
check_module "glesv2" "OpenGL ES 2 development files (GLES2 GPU compositor)"
check_module "libsoup-3.0" "libsoup 3 development files"

if [ "${missing}" -ne 0 ]; then
    cat >&2 <<'EOF'

Install the missing packages with your system package manager (for example build-essential,
libwpewebkit-2.0-dev, libx11-dev, libcairo2-dev, libegl-dev, libgl-dev, libgles-dev and
libsoup-3.0-dev on Debian/Ubuntu). WPE WebKit 2.54 or newer is required.

See docs/build-unix.md for package names on FreeBSD, OpenBSD, NetBSD, OpenIndiana/Solaris
and other Unix-like systems.
EOF
    exit 1
fi

generator=()
if command -v ninja >/dev/null 2>&1; then
    generator=(-G Ninja)
fi

# shellcheck disable=SC2086
cmake -S "${ROOT}" -B "${BUILD_DIR}" "${generator[@]}" \
    -DCMAKE_BUILD_TYPE="${BUILD_TYPE}" \
    -DWB_UNIX_LTO="${WB_UNIX_LTO}" \
    -DWB_COMPILER_CACHE="${WB_COMPILER_CACHE}" \
    ${BUILD_ARGS:-}
cmake --build "${BUILD_DIR}" --parallel "${JOBS}" --target webkit-browser core_tests

echo "Built ${BUILD_DIR}/webkit-browser (${BUILD_TYPE}, LTO=${WB_UNIX_LTO})"
