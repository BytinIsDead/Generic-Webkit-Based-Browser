#!/usr/bin/env bash
# Remote build script for macOS (run inside screen via ci/scripts/screen-run.sh).
# Needs Xcode Command Line Tools (clang, cmake, Qt 6 from Homebrew or Qt installer).
# Environment: SRC, WORKDIR, ARTIFACTS, RUN_ID, BUILD_TYPE, BUILD_ARGS, BUILD_CMD.
# Qt is located through CMAKE_PREFIX_PATH or QT_PREFIX (e.g. "$(brew --prefix qt)").

set -euo pipefail

SRC="${SRC:?SRC is required}"
WORKDIR="${WORKDIR:-$(cd "${SRC}/.." && pwd)}"
ARTIFACTS="${ARTIFACTS:-${WORKDIR}/artifacts/macos}"
BUILD_TYPE="${BUILD_TYPE:-Release}"
BUILD_DIR="${WORKDIR}/build/macos-${BUILD_TYPE}"
JOBS="${JOBS:-$(sysctl -n hw.ncpu 2>/dev/null || echo 4)}"

echo "[macos] src=${SRC} build=${BUILD_DIR} jobs=${JOBS}"
cd "${SRC}"

if [[ -n "${BUILD_CMD:-}" ]]; then
    echo "[macos] BUILD_CMD override: ${BUILD_CMD}"
    bash -c "${BUILD_CMD}"
    exit 0
fi

command -v xcodebuild >/dev/null || { echo "Xcode Command Line Tools are required (xcode-select --install)" >&2; exit 20; }
command -v cmake >/dev/null || { echo "cmake is required (brew install cmake)" >&2; exit 21; }

if [[ -z "${QT_PREFIX:-}" ]]; then
    if command -v brew >/dev/null 2>&1 && brew --prefix qt >/dev/null 2>&1; then
        QT_PREFIX="$(brew --prefix qt)"
    elif [[ -d "${HOME}/Qt/6" ]]; then
        QT_PREFIX="$(find "${HOME}/Qt/6" -maxdepth 3 -type d -name macos | head -n1 || true)"
    fi
fi
if [[ -z "${QT_PREFIX:-}" || ! -d "${QT_PREFIX}" ]]; then
    echo "Qt 6 for macOS not found. Set QT_PREFIX (e.g. export QT_PREFIX=\$(brew --prefix qt))" >&2
    exit 22
fi
echo "[macos] Qt prefix: ${QT_PREFIX}"

# WebKit is the system framework on macOS (WKWebView); nothing is built from the WebKit repo here.
if [[ -x "${SRC}/scripts/build-macos.sh" ]]; then
    echo "[macos] using scripts/build-macos.sh"
    CMAKE_BUILD_TYPE="${BUILD_TYPE}" BUILD_DIR="${BUILD_DIR}" JOBS="${JOBS}" QT_PREFIX="${QT_PREFIX}" \
        bash "${SRC}/scripts/build-macos.sh"
else
    cmake -S "${SRC}" -B "${BUILD_DIR}" -G Ninja -DCMAKE_BUILD_TYPE="${BUILD_TYPE}" \
        -DCMAKE_PREFIX_PATH="${QT_PREFIX}" ${BUILD_ARGS:-} 2>/dev/null \
        || cmake -S "${SRC}" -B "${BUILD_DIR}" -DCMAKE_BUILD_TYPE="${BUILD_TYPE}" \
            -DCMAKE_PREFIX_PATH="${QT_PREFIX}" ${BUILD_ARGS:-}
    cmake --build "${BUILD_DIR}" --parallel "${JOBS}"
fi

APP="$(find "${BUILD_DIR}" -maxdepth 3 -type d -name 'webkit-browser.app' | head -n1 || true)"
if [[ -z "${APP}" ]]; then
    echo "[macos] webkit-browser.app not found in ${BUILD_DIR}" >&2
    exit 23
fi
echo "[macos] app bundle: ${APP}"

# Ad-hoc sign so the bundle launches on the build host / test machines.
codesign --force --deep --sign - "${APP}" 2>/dev/null || echo "[macos] warning: ad-hoc codesign failed (ignored)"

mkdir -p "${ARTIFACTS}"
ARCHIVE="${ARTIFACTS}/webkit-browser-macos-${RUN_ID:-local}.zip"
echo "[macos] packaging ${ARCHIVE}"
ditto -c -k --sequesterRsrc --keepParent "${APP}" "${ARCHIVE}"
( cd "${ARTIFACTS}" && shasum -a 256 "$(basename "${ARCHIVE}")" > "$(basename "${ARCHIVE}").sha256" )
# Optional DMG when the tooling is available.
if command -v hdiutil >/dev/null 2>&1; then
    STAGE="$(mktemp -d)"
    cp -R "${APP}" "${STAGE}/"
    ln -s /Applications "${STAGE}/Applications"
    hdiutil create -volname "WebKit Browser" -srcfolder "${STAGE}" -ov -format UDZO \
        "${ARTIFACTS}/webkit-browser-macos-${RUN_ID:-local}.dmg" >/dev/null 2>&1 || echo "[macos] warning: dmg creation failed (ignored)"
    rm -rf "${STAGE}"
fi
if [[ -x "${BUILD_DIR}/core_tests" ]]; then
    echo "[macos] running core_tests"
    "${BUILD_DIR}/core_tests"
fi
echo "[macos] artifacts:"
ls -la "${ARTIFACTS}"
echo "[macos] done"
