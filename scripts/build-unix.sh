#!/usr/bin/env bash
# Builds GWB for Unix-like systems (BSD, illumos/Solaris/OpenIndiana, other Unix):
# WPE WebKit 2.54 + WPEPlatformGTK + GTK4, no Qt and no WebKitGTK.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${BUILD_DIR:-${ROOT}/build-unix}"
BUILD_TYPE="${BUILD_TYPE:-Release}"
JOBS="${JOBS:-$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)}"
WB_UNIX_LTO="${WB_UNIX_LTO:-ON}"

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
check_module "gtk4 >= 4.16" "GTK4 development files, version 4.16 or newer"
check_module "wpe-webkit-2.0 >= 2.54" "WPE WebKit 2.54 or newer development files"
check_module "wpe-platform-gtk-1.0" "WPEPlatformGTK (build it with scripts/build-wpe-platform-gtk.sh)"
check_module "libsoup-3.0" "libsoup 3 development files"

if [ "${missing}" -ne 0 ]; then
    cat >&2 <<'EOF'

Install the missing packages with your system package manager. WPEPlatformGTK is not packaged
by most systems yet; build and install it first (needs GTK4 >= 4.16, WPE WebKit >= 2.54 and
epoxy, plus meson and ninja):

    sudo bash scripts/build-wpe-platform-gtk.sh
    sudo ldconfig        # when installing into /usr/local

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
    ${BUILD_ARGS:-}
cmake --build "${BUILD_DIR}" --parallel "${JOBS}" --target webkit-browser core_tests

echo "Built ${BUILD_DIR}/webkit-browser (${BUILD_TYPE}, LTO=${WB_UNIX_LTO})"
