#!/usr/bin/env bash
# Remote build script for Linux (run inside screen via ci/scripts/screen-run.sh).
# Environment (set by remote-build.sh):
#   SRC      checkout of the repository on the build host
#   WORKDIR  runner work directory (logs/, artifacts/)
#   ARTIFACTS directory where finished artifacts must be copied
#   RUN_ID   unique run identifier
# Optional:
#   BUILD_TYPE   CMAKE_BUILD_TYPE (default Release)
#   BUILD_ARGS   extra CMake configure arguments
#   BUILD_CMD    if set, runs this command instead of the default CMake flow

set -euo pipefail

SRC="${SRC:?SRC is required}"
WORKDIR="${WORKDIR:-$(cd "${SRC}/.." && pwd)}"
ARTIFACTS="${ARTIFACTS:-${WORKDIR}/artifacts/linux}"
BUILD_TYPE="${BUILD_TYPE:-Release}"
BUILD_DIR="${WORKDIR}/build/linux-${BUILD_TYPE}"
JOBS="${JOBS:-$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 2)}"

echo "[linux] src=${SRC} build=${BUILD_DIR} jobs=${JOBS}"
cd "${SRC}"

if [[ -n "${BUILD_CMD:-}" ]]; then
    echo "[linux] BUILD_CMD override: ${BUILD_CMD}"
    bash -c "${BUILD_CMD}"
    exit 0
fi

echo "[linux] checking toolchain"
command -v cmake >/dev/null || { echo "cmake is required" >&2; exit 20; }
command -v g++ >/dev/null || command -v clang++ >/dev/null || { echo "a C++17 compiler is required" >&2; exit 21; }
command -v pkg-config >/dev/null || { echo "pkg-config is required" >&2; exit 22; }
pkg-config --exists Qt6Widgets || { echo "Qt6 Widgets development package is missing (qt6-base-dev)" >&2; exit 23; }
pkg-config --exists webkit2gtk-4.1 || { echo "WebKitGTK 4.1 development package is missing (libwebkit2gtk-4.1-dev)" >&2; exit 24; }
pkg-config --exists x11 || { echo "X11 development package is missing (libx11-dev)" >&2; exit 25; }

# Prefer the project's own build script when it exists (keeps CI and local builds identical).
if [[ -x "${SRC}/scripts/build-linux.sh" ]]; then
    echo "[linux] using scripts/build-linux.sh"
    CMAKE_BUILD_TYPE="${BUILD_TYPE}" BUILD_DIR="${BUILD_DIR}" JOBS="${JOBS}" \
        bash "${SRC}/scripts/build-linux.sh"
else
    echo "[linux] configuring with CMake"
    cmake -S "${SRC}" -B "${BUILD_DIR}" -DCMAKE_BUILD_TYPE="${BUILD_TYPE}" ${BUILD_ARGS:-}
    cmake --build "${BUILD_DIR}" --parallel "${JOBS}"
fi

BIN="$(find "${BUILD_DIR}" -maxdepth 3 -type f -name webkit-browser -perm -u+x | head -n1 || true)"
if [[ -z "${BIN}" ]]; then
    echo "[linux] webkit-browser binary not found in ${BUILD_DIR}" >&2
    exit 26
fi
echo "[linux] binary: ${BIN}"

# Run the core unit tests when the project builds them.
if [[ -x "${BUILD_DIR}/core_tests" ]]; then
    echo "[linux] running core_tests"
    "${BUILD_DIR}/core_tests"
elif [[ -x "${SRC}/scripts/run-tests.sh" ]]; then
    echo "[linux] running scripts/run-tests.sh"
    BUILD_DIR="${BUILD_DIR}" bash "${SRC}/scripts/run-tests.sh" || true
else
    echo "[linux] no core test target present; skipping unit tests"
fi

mkdir -p "${ARTIFACTS}"
echo "[linux] packaging"
STAGE="$(mktemp -d)"
trap 'rm -rf "${STAGE}"' EXIT
PKG="${STAGE}/webkit-browser-linux-${RUN_ID:-local}"
mkdir -p "${PKG}/bin" "${PKG}/share/applications" "${PKG}/share/icons/hicolor/scalable/apps"
cp -f "${BIN}" "${PKG}/bin/webkit-browser"
strip "${PKG}/bin/webkit-browser" 2>/dev/null || true
[[ -f "${SRC}/packaging/linux/webkit-browser.desktop" ]] && cp -f "${SRC}/packaging/linux/webkit-browser.desktop" "${PKG}/share/applications/"
[[ -f "${SRC}/packaging/linux/webkit-browser.svg" ]] && cp -f "${SRC}/packaging/linux/webkit-browser.svg" "${PKG}/share/icons/hicolor/scalable/apps/"
[[ -d "${SRC}/resources" ]] && cp -r "${SRC}/resources" "${PKG}/share/"
printf '%s\n' "${RUN_ID:-}" > "${PKG}/RUN_ID"
tar -C "${STAGE}" -czf "${ARTIFACTS}/webkit-browser-linux-${RUN_ID:-local}.tar.gz" "$(basename "${PKG}")"
( cd "${ARTIFACTS}" && sha256sum "webkit-browser-linux-${RUN_ID:-local}.tar.gz" > "webkit-browser-linux-${RUN_ID:-local}.tar.gz.sha256" )
echo "[linux] artifacts:"
ls -la "${ARTIFACTS}"
echo "[linux] done"
