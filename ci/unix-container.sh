#!/usr/bin/env bash
# Builds and tests the Unix-like port (WPE WebKit 2.54 + in-tree WPEPlatform X11 backend +
# raw Xlib/cairo frontend; no GTK, no Qt, no WebKitGTK) inside a Debian sid container.
# Debian sid is used because only it packages WPE WebKit 2.54. No extra source builds are
# needed: the WPEPlatform X11 backend lives in engine/unix/wpe_x11.cpp.
set -euo pipefail
export DEBIAN_FRONTEND=noninteractive

echo "::group::Install Debian sid build dependencies"
apt-get update
apt-get install -y --no-install-recommends \
    build-essential cmake ninja-build ccache pkg-config python3 ca-certificates \
    libwpewebkit-2.0-dev libx11-dev libcairo2-dev libegl-dev libgles-dev libgl-dev libsoup-3.0-dev
echo "::endgroup::"

echo "Toolchain and library versions:"
c++ --version | head -n 1
cmake --version | head -n 1
ccache --version | head -n 1
pkg-config --modversion wpe-webkit-2.0 wpe-platform-2.0 x11 cairo-xlib egl glesv2 libsoup-3.0

BUILD_DIR="${BUILD_DIR:-/tmp/build-unix}" BUILD_TYPE="${BUILD_TYPE:-Release}" bash scripts/build-unix.sh

echo "::group::Core tests"
"${BUILD_DIR:-/tmp/build-unix}/core_tests"
echo "::endgroup::"

ls -lh "${BUILD_DIR:-/tmp/build-unix}/webkit-browser"
