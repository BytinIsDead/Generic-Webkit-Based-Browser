#!/usr/bin/env bash
# Builds and installs WPEPlatformGTK, the GTK4 platform bridge for WPE WebKit 2.54. Most
# distributions and BSD ports do not package it yet, so the Unix-like port builds it from
# source. Installs into PREFIX (default /usr/local); run with sudo when needed.
set -euo pipefail

PREFIX="${PREFIX:-/usr/local}"
COMMIT="${WPE_PLATFORM_GTK_COMMIT:-dd5f60f9030790d8cb22c6278d74d7ff5ad0f37b}"
SRC="${WPE_PLATFORM_GTK_SRC:-/tmp/wpe-platform-gtk}"
BUILD="${WPE_PLATFORM_GTK_BUILD:-/tmp/wpe-platform-gtk-build}"

for tool in git meson ninja pkg-config; do
    if ! command -v "${tool}" >/dev/null 2>&1; then
        echo "error: '${tool}' is required to build WPEPlatformGTK" >&2
        exit 1
    fi
done

for module in gtk4 wpe-platform-2.0 epoxy; do
    if ! pkg-config --exists "${module}"; then
        echo "error: WPEPlatformGTK needs pkg-config module '${module}'" >&2
        exit 1
    fi
done
if ! pkg-config --exists "gtk4 >= 4.16"; then
    echo "error: WPEPlatformGTK needs GTK4 >= 4.16" >&2
    exit 1
fi
if ! pkg-config --exists "wpe-platform-2.0 >= 2.54"; then
    echo "error: WPEPlatformGTK needs WPE WebKit 2.54 or newer (wpe-platform-2.0)" >&2
    exit 1
fi
if ! pkg-config --exists "epoxy >= 1.4"; then
    echo "error: WPEPlatformGTK needs libepoxy 1.4 or newer" >&2
    exit 1
fi

if [ ! -d "${SRC}/.git" ]; then
    git clone https://github.com/Igalia/wpe-platform-gtk.git "${SRC}"
fi
git -C "${SRC}" checkout "${COMMIT}"

rm -rf "${BUILD}"
meson setup "${BUILD}" "${SRC}" --prefix="${PREFIX}" --libdir=lib --buildtype=release
meson compile -C "${BUILD}"
meson install -C "${BUILD}"

echo
echo "Installed WPEPlatformGTK into ${PREFIX}."
echo "If pkg-config does not find wpe-platform-gtk-1.0, export:"
echo "  PKG_CONFIG_PATH=\"${PREFIX}/lib/pkgconfig:\${PKG_CONFIG_PATH:-}\""
if [ "$(id -u)" -eq 0 ]; then
    command -v ldconfig >/dev/null 2>&1 && ldconfig
else
    echo "Run 'sudo ldconfig' (or your platform's equivalent) so the loader finds libwpeplatform-gtk."
fi
