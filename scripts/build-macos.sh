#!/usr/bin/env bash
# Build GWB on macOS (native AppKit UI + WKWebView engine from the system WebKit; no Qt, no GTK).
#
# Usage: scripts/build-macos.sh [--run [browser arguments...]]
# Environment: BUILD_DIR (default: build-cmake), BUILD_TYPE (default: Release), JOBS,
#              WB_CONFIGURE_ARGS (extra cmake arguments).
#
# Requirements: Xcode Command Line Tools (clang, Objective-C++ toolchain, system WebKit headers),
#               CMake >= 3.21, Python 3. No third-party UI toolkit is needed.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${BUILD_DIR:-$ROOT/build-cmake}"
BUILD_TYPE="${BUILD_TYPE:-Release}"
RUN=0
if [ "${1:-}" = "--run" ]; then
    RUN=1
    shift
fi

die() { echo "build-macos: $*" >&2; exit 1; }

[ "$(uname -s)" = "Darwin" ] || die "this script builds the macOS app and must run on macOS."
command -v xcode-select >/dev/null 2>&1 && xcode-select -p >/dev/null 2>&1 \
    || die "Xcode Command Line Tools are not installed. Run: xcode-select --install"
command -v cmake >/dev/null 2>&1 || die "cmake not found. Install it with: brew install cmake ninja"
command -v python3 >/dev/null 2>&1 || die "python3 not found. Install it with: xcode-select --install (or brew install python)."

GENERATOR_ARGS=()
if command -v ninja >/dev/null 2>&1; then
    GENERATOR_ARGS=(-G Ninja)
fi

# shellcheck disable=SC2086
cmake -S "$ROOT" -B "$BUILD_DIR" "${GENERATOR_ARGS[@]}" \
    -DCMAKE_BUILD_TYPE="$BUILD_TYPE" \
    -DWB_BUILD_TESTS=ON \
    ${WB_CONFIGURE_ARGS:-}

cmake --build "$BUILD_DIR" -j "${JOBS:-$(sysctl -n hw.ncpu 2>/dev/null || echo 4)}"

APP="$BUILD_DIR/WebKit Browser.app"
BINARY="$APP/Contents/MacOS/webkit-browser"
if [ ! -x "$BINARY" ]; then
    APP="$BUILD_DIR/webkit-browser.app"
    BINARY="$APP/Contents/MacOS/webkit-browser"
fi
if [ ! -x "$BINARY" ]; then
    BINARY="$BUILD_DIR/webkit-browser"
fi
[ -x "$BINARY" ] || die "Build finished but no webkit-browser binary was produced."

echo
if [ -d "$APP" ]; then
    echo "Built app bundle: $APP"
    echo "Open it with: open \"$APP\""
else
    echo "Built: $BINARY"
fi
if [ "$RUN" = "1" ]; then
    if [ -d "$APP" ]; then
        open "$APP" --args "$@"
    else
        exec "$BINARY" "$@"
    fi
fi
