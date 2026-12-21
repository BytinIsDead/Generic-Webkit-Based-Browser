#!/usr/bin/env bash
# Build WebKit Browser on Linux (Qt 6 Widgets UI + WebKitGTK engine).
#
# Usage: scripts/build-linux.sh [--run [browser arguments...]]
# Environment: BUILD_DIR (default: build-cmake), BUILD_TYPE (default: Release), JOBS,
#              CMAKE_GENERATOR, WB_CONFIGURE_ARGS (extra cmake arguments).
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${BUILD_DIR:-$ROOT/build-cmake}"
BUILD_TYPE="${BUILD_TYPE:-Release}"
RUN=0
if [ "${1:-}" = "--run" ]; then
    RUN=1
    shift
fi

die() { echo "build-linux: $*" >&2; exit 1; }

command -v cmake >/dev/null 2>&1 || die "cmake not found. Install cmake (>= 3.21) first."
command -v g++ >/dev/null 2>&1 || command -v clang++ >/dev/null 2>&1 || die "No C++ compiler found (install g++ or clang++)."
command -v python3 >/dev/null 2>&1 || die "python3 not found (used to embed resources/js/*.js)."

if command -v pkg-config >/dev/null 2>&1; then
    missing=()
    pkg-config --exists Qt6Widgets || missing+=("Qt6Widgets (qt6-base-dev / qt6-qtbase-devel / qt6-base)")
    pkg-config --exists webkit2gtk-4.1 || missing+=("webkit2gtk-4.1 (libwebkit2gtk-4.1-dev / webkit2gtk4.1-devel / webkit2gtk-4.1)")
    if [ "${#missing[@]}" -gt 0 ]; then
        echo "build-linux: missing development packages:" >&2
        printf '  - %s\n' "${missing[@]}" >&2
        echo "See docs/build-linux.md for the package names per distribution." >&2
        exit 1
    fi
else
    echo "build-linux: pkg-config not found; CMake will try to locate Qt 6 and WebKitGTK itself." >&2
fi

GENERATOR_ARGS=()
if [ -n "${CMAKE_GENERATOR:-}" ]; then
    GENERATOR_ARGS=(-G "$CMAKE_GENERATOR")
elif command -v ninja >/dev/null 2>&1; then
    GENERATOR_ARGS=(-G Ninja)
fi

# shellcheck disable=SC2086
cmake -S "$ROOT" -B "$BUILD_DIR" "${GENERATOR_ARGS[@]}" \
    -DCMAKE_BUILD_TYPE="$BUILD_TYPE" \
    -DWB_BUILD_TESTS=ON \
    ${WB_CONFIGURE_ARGS:-}

cmake --build "$BUILD_DIR" -j "${JOBS:-$(nproc 2>/dev/null || echo 2)}"

BINARY="$BUILD_DIR/webkit-browser"
[ -x "$BINARY" ] || die "Build finished but $BINARY was not produced."

echo
echo "Built: $BINARY"
echo "Run it from the repository root (resources are read from resources/), for example:"
echo "  $BINARY"
if [ "$RUN" = "1" ]; then
    exec "$BINARY" "$@"
fi
