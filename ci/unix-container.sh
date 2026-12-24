#!/usr/bin/env bash
# Builds and tests the Unix-like (WPE WebKit 2.54 + WPEPlatformGTK + GTK4) port inside a
# Debian sid container. Debian sid is used because only it packages WPE WebKit 2.54; the
# WPEPlatformGTK bridge is built from source at a pinned commit.
set -euo pipefail
export DEBIAN_FRONTEND=noninteractive

echo "::group::Install Debian sid build dependencies"
apt-get update
apt-get install -y --no-install-recommends \
    build-essential cmake ninja-build pkg-config python3 ca-certificates git meson \
    libwpewebkit-2.0-dev libgtk-4-dev libsoup-3.0-dev libepoxy-dev
echo "::endgroup::"

echo "Toolchain and library versions:"
c++ --version | head -n 1
cmake --version | head -n 1
pkg-config --modversion wpe-webkit-2.0 gtk4 libsoup-3.0

WPE_PLATFORM_GTK_COMMIT="${WPE_PLATFORM_GTK_COMMIT:-dd5f60f9030790d8cb22c6278d74d7ff5ad0f37b}"
echo "::group::Build WPEPlatformGTK (${WPE_PLATFORM_GTK_COMMIT})"
rm -rf /tmp/wpe-platform-gtk /tmp/wpe-platform-gtk-build
git clone https://github.com/Igalia/wpe-platform-gtk.git /tmp/wpe-platform-gtk
git -C /tmp/wpe-platform-gtk checkout "${WPE_PLATFORM_GTK_COMMIT}"
meson setup /tmp/wpe-platform-gtk-build /tmp/wpe-platform-gtk \
    --prefix=/usr/local --libdir=lib --buildtype=release
meson compile -C /tmp/wpe-platform-gtk-build
meson install -C /tmp/wpe-platform-gtk-build
ldconfig
echo "::endgroup::"

export PKG_CONFIG_PATH="/usr/local/lib/pkgconfig${PKG_CONFIG_PATH:+:${PKG_CONFIG_PATH}}"
BUILD_DIR="${BUILD_DIR:-/tmp/build-unix}" BUILD_TYPE="${BUILD_TYPE:-Release}" bash scripts/build-unix.sh

echo "::group::Core tests"
"${BUILD_DIR:-/tmp/build-unix}/core_tests"
echo "::endgroup::"

ls -lh "${BUILD_DIR:-/tmp/build-unix}/webkit-browser"
