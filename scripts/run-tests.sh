#!/usr/bin/env bash
# Build and run the shared-core tests (core/tests/core_tests.cpp).
#
# Usage: scripts/run-tests.sh [--asan]
# Environment: BUILD_DIR (default: build-cmake-tests), BUILD_TYPE (default: Debug), JOBS.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${BUILD_DIR:-$ROOT/build-cmake-tests}"
BUILD_TYPE="${BUILD_TYPE:-Debug}"
ASAN=OFF
if [ "${1:-}" = "--asan" ]; then
    ASAN=ON
    BUILD_DIR="${BUILD_DIR}-asan"
fi

TESTS_SRC="$ROOT/core/tests/core_tests.cpp"
if [ ! -f "$TESTS_SRC" ]; then
    echo "run-tests: no core tests found at core/tests/core_tests.cpp."
    echo "run-tests: nothing to run (the shared core is exercised by core/tests when it is present)."
    exit 0
fi

if ! command -v cmake >/dev/null 2>&1; then
    echo "run-tests: cmake not found; building the tests directly with the C++ compiler instead." >&2
    if ! command -v g++ >/dev/null 2>&1 && ! command -v clang++ >/dev/null 2>&1; then
        echo "run-tests: no C++ compiler found." >&2
        exit 1
    fi
    CXX="${CXX:-$(command -v g++ || command -v clang++)}"
    OUT_DIR="${TMPDIR:-/tmp}/wb-core-tests"
    mkdir -p "$OUT_DIR"
    EXTRA_FLAGS=()
    if [ "$ASAN" = "ON" ]; then
        EXTRA_FLAGS=(-fsanitize=address -fno-omit-frame-pointer)
    fi
    "$CXX" -std=c++17 -O1 -I"$ROOT/core/include" -DWB_RESOURCES_DIR="\"$ROOT/resources\"" \
        ${EXTRA_FLAGS[@]+"${EXTRA_FLAGS[@]}"} \
        "$ROOT"/core/src/*.cpp "$TESTS_SRC" -o "$OUT_DIR/core_tests"
    ( cd "$ROOT" && "$OUT_DIR/core_tests" )
    exit $?
fi

GENERATOR_ARGS=()
if command -v ninja >/dev/null 2>&1; then
    GENERATOR_ARGS=(-G Ninja)
fi

cmake -S "$ROOT" -B "$BUILD_DIR" "${GENERATOR_ARGS[@]}" \
    -DCMAKE_BUILD_TYPE="$BUILD_TYPE" \
    -DWB_BUILD_TESTS=ON \
    -DWB_ENABLE_ASAN="$ASAN"
cmake --build "$BUILD_DIR" --target core_tests -j "${JOBS:-$(nproc 2>/dev/null || echo 2)}"

echo "Running core_tests from $ROOT ..."
cd "$ROOT"
"$BUILD_DIR/core_tests"
