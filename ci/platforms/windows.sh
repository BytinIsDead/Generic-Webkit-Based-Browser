#!/usr/bin/env bash
# Remote build script for Windows build hosts (run inside screen on an SSH host that
# provides bash + screen, e.g. Git Bash / MSYS2, WSL, or a Linux host driving a
# Windows toolchain through a mounted workspace).
#
# The browser uses the WebKit Windows port (WinCairo), built from the WebKit source
# repository. There is no Chromium fallback. Building WebKit WinCairo from source takes
# hours, so it runs inside the same detached `screen` session (mandatory for >30 min).
#
# Environment: SRC, WORKDIR, ARTIFACTS, RUN_ID, BUILD_TYPE, BUILD_CMD.
# Optional:
#   WEBKIT_SRC        path to the WebKit checkout (default: ${WORKDIR}/webkit)
#   WEBKIT_BUILD_DIR  path to the WebKit WinCairo build output (default: ${WEBKIT_SRC}/WebKitBuild/Release)
#   WEBKIT_LIBRARIES  path to the WinCairo dependencies bundle (default: ${WEBKIT_SRC}/WebKitLibraries/win)
#   SKIP_WEBKIT_BUILD 1 to reuse an existing WinCairo build
#   WEBKIT_ARGS       extra arguments for build-webkit (default: --wincairo --release)

set -euo pipefail

SRC="${SRC:?SRC is required}"
WORKDIR="${WORKDIR:-$(cd "${SRC}/.." && pwd)}"
ARTIFACTS="${ARTIFACTS:-${WORKDIR}/artifacts/windows}"
BUILD_TYPE="${BUILD_TYPE:-Release}"
JOBS="${JOBS:-$(nproc 2>/dev/null || echo 4)}"
WEBKIT_REPO_URL="${WEBKIT_REPO_URL:-https://github.com/WebKit/WebKit.git}"
WEBKIT_SRC="${WEBKIT_SRC:-${WORKDIR}/webkit}"
WEBKIT_BUILD_DIR="${WEBKIT_BUILD_DIR:-${WEBKIT_SRC}/WebKitBuild/${BUILD_TYPE}}"
WEBKIT_LIBRARIES="${WEBKIT_LIBRARIES:-${WEBKIT_SRC}/WebKitLibraries/win}"
WEBKIT_ARGS="${WEBKIT_ARGS:---wincairo --release}"
BROWSER_BUILD_DIR="${WORKDIR}/build/windows-${BUILD_TYPE}"

echo "[windows] src=${SRC} build=${BROWSER_BUILD_DIR}"
cd "${SRC}"

if [[ -n "${BUILD_CMD:-}" ]]; then
    echo "[windows] BUILD_CMD override: ${BUILD_CMD}"
    bash -c "${BUILD_CMD}"
    exit 0
fi

# ---------------------------------------------------------------------------
# Step 1: WebKit WinCairo port, built from the WebKit repository (source of truth).
# Skipped automatically when a usable build is already present, or when
# SKIP_WEBKIT_BUILD=1. This step can take hours; keep it inside screen.
# ---------------------------------------------------------------------------
if [[ "${SKIP_WEBKIT_BUILD:-0}" != "1" && ! -f "${WEBKIT_BUILD_DIR}/bin64/WebKit2.dll" && ! -f "${WEBKIT_BUILD_DIR}/bin32/WebKit2.dll" ]]; then
    command -v git >/dev/null || { echo "git is required to fetch WebKit" >&2; exit 20; }
    if [[ ! -d "${WEBKIT_SRC}/.git" ]]; then
        echo "[windows] cloning WebKit into ${WEBKIT_SRC} (shallow, this is large)"
        git clone --depth 1 "${WEBKIT_REPO_URL}" "${WEBKIT_SRC}"
    else
        echo "[windows] updating existing WebKit checkout in ${WEBKIT_SRC}"
        git -C "${WEBKIT_SRC}" fetch --depth 1 origin && git -C "${WEBKIT_SRC}" reset --hard FETCH_HEAD
    fi

    # WinCairo prerequisites: WebKit's own dependency script installs the toolchain
    # and libraries (VS Build Tools with C++ workload, Ruby, Python, ICU, Cairo, ...).
    if [[ -f "${WEBKIT_SRC}/Tools/Scripts/update-webkit-wincairo-libs" ]]; then
        echo "[windows] updating WinCairo libraries"
        (cd "${WEBKIT_SRC}" && WEBKIT_LIBRARIES="${WEBKIT_LIBRARIES}" bash Tools/Scripts/update-webkit-wincairo-libs)
    else
        echo "[windows] warning: Tools/Scripts/update-webkit-wincairo-libs not found; assuming WEBKIT_LIBRARIES is prepared"
    fi

    echo "[windows] building WebKit WinCairo (${WEBKIT_ARGS}) -- this can take hours"
    (cd "${WEBKIT_SRC}" && WEBKIT_LIBRARIES="${WEBKIT_LIBRARIES}" bash Tools/Scripts/build-webkit ${WEBKIT_ARGS})
else
    echo "[windows] using existing WinCairo build in ${WEBKIT_BUILD_DIR}"
fi

if [[ ! -f "${WEBKIT_BUILD_DIR}/bin64/WebKit2.dll" && ! -f "${WEBKIT_BUILD_DIR}/bin32/WebKit2.dll" ]]; then
    echo "[windows] WinCairo build output not found in ${WEBKIT_BUILD_DIR} (expected bin64/WebKit2.dll or bin32/WebKit2.dll)" >&2
    exit 21
fi

# ---------------------------------------------------------------------------
# Step 2: build the browser against the WinCairo tree.
# ---------------------------------------------------------------------------
export WEBKIT_LIBRARIES
export WEBKIT_WINCAIRO_ROOT="${WEBKIT_BUILD_DIR}"

if [[ -x "${SRC}/scripts/build-windows.sh" ]]; then
    echo "[windows] using scripts/build-windows.sh"
    CMAKE_BUILD_TYPE="${BUILD_TYPE}" BUILD_DIR="${BROWSER_BUILD_DIR}" JOBS="${JOBS}" \
        WEBKIT_WINCAIRO_ROOT="${WEBKIT_BUILD_DIR}" WEBKIT_LIBRARIES="${WEBKIT_LIBRARIES}" \
        bash "${SRC}/scripts/build-windows.sh"
elif [[ -f "${SRC}/scripts/build-windows.ps1" ]] && command -v pwsh >/dev/null 2>&1; then
    echo "[windows] using scripts/build-windows.ps1 via pwsh"
    pwsh -NoProfile -ExecutionPolicy Bypass -File "${SRC}/scripts/build-windows.ps1" \
        -BuildDir "${BROWSER_BUILD_DIR}" -BuildType "${BUILD_TYPE}" -WebKitBuildDir "${WEBKIT_BUILD_DIR}"
else
    echo "[windows] configuring with CMake"
    cmake -S "${SRC}" -B "${BROWSER_BUILD_DIR}" -DCMAKE_BUILD_TYPE="${BUILD_TYPE}" \
        -DWEBKIT_WINCAIRO_ROOT="${WEBKIT_BUILD_DIR}" -DWEBKIT_LIBRARIES="${WEBKIT_LIBRARIES}"
    cmake --build "${BROWSER_BUILD_DIR}" --config "${BUILD_TYPE}" --parallel "${JOBS}"
fi

BIN="$(find "${BROWSER_BUILD_DIR}" -maxdepth 4 -type f \( -name 'webkit-browser.exe' -o -name 'webkit-browser' \) | head -n1 || true)"
if [[ -z "${BIN}" ]]; then
    echo "[windows] webkit-browser.exe not found in ${BROWSER_BUILD_DIR}" >&2
    exit 22
fi
echo "[windows] binary: ${BIN}"

mkdir -p "${ARTIFACTS}"
STAGE="$(mktemp -d)"
trap 'rm -rf "${STAGE}"' EXIT
PKG="${STAGE}/webkit-browser-windows-${RUN_ID:-local}"
mkdir -p "${PKG}/bin"
cp -f "${BIN}" "${PKG}/bin/"
# Ship the WinCairo runtime DLLs needed next to the executable.
for dir in "$(dirname "${BIN}")" "${WEBKIT_BUILD_DIR}/bin64" "${WEBKIT_BUILD_DIR}/bin32"; do
    for dll in WebKit2.dll WebKit.dll WebCore.dll JavaScriptCore.dll Cairo.dll libcairo-2.dll icudt*.dll ICU*.dll; do
        [[ -f "${dir}/${dll}" ]] && cp -f "${dir}/${dll}" "${PKG}/bin/" || true
    done
done
[[ -d "${SRC}/resources" ]] && cp -r "${SRC}/resources" "${PKG}/"
printf '%s\n' "${RUN_ID:-}" > "${PKG}/RUN_ID"
( cd "${STAGE}" && zip -qr "${ARTIFACTS}/webkit-browser-windows-${RUN_ID:-local}.zip" "$(basename "${PKG}")" 2>/dev/null \
    || tar -czf "${ARTIFACTS}/webkit-browser-windows-${RUN_ID:-local}.tar.gz" "$(basename "${PKG}")" )
( cd "${ARTIFACTS}" && sha256sum webkit-browser-windows-${RUN_ID:-local}.* > "webkit-browser-windows-${RUN_ID:-local}.sha256" 2>/dev/null || true )
echo "[windows] artifacts:"
ls -la "${ARTIFACTS}"
echo "[windows] done"
