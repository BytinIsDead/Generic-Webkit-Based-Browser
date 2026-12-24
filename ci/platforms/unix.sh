#!/usr/bin/env bash
# Local/remote build script for Unix-like hosts (BSD, illumos/Solaris/OpenIndiana, other Unix).
# Builds the WPE WebKit + X11/cairo port, runs the shared-core tests and packages the source tarball.
# Environment: BUILD_DIR, BUILD_TYPE, JOBS, WB_UNIX_LTO, BUILD_ARGS, RUN_ID, PACKAGE.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
cd "${ROOT}"
BUILD_DIR="${BUILD_DIR:-${ROOT}/build-ci}"
BUILD_TYPE="${BUILD_TYPE:-Release}"

BUILD_DIR="${BUILD_DIR}" BUILD_TYPE="${BUILD_TYPE}" bash scripts/build-unix.sh
"${BUILD_DIR}/core_tests"

if [ "${PACKAGE:-1}" = "1" ]; then
    if [ -n "${RUN_ID:-}" ]; then
        PACKAGE_SUFFIX="${RUN_ID}" bash scripts/package-unix.sh
    else
        bash scripts/package-unix.sh
    fi
fi
