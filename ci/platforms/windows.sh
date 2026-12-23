#!/usr/bin/env bash
# Windows build script (Git Bash / MSYS2 on a Windows host, including GitHub-hosted
# windows-2022 runners with Visual Studio 2022 + LLVM 20). It builds the WebKit Windows port (WinCairo) from the
# upstream WebKit repository and then builds WebKit Browser against it.
#
# Environment: SRC, WORKDIR, ARTIFACTS, RUN_ID, BUILD_TYPE, BUILD_CMD.
# Optional:
#   WEBKIT_SRC        path to the WebKit checkout (default: ${WORKDIR}/webkit)
#   WEBKIT_BUILD_DIR  path to the WebKit WinCairo build output (default: ${WEBKIT_SRC}/WebKitBuild/Release)
#   WEBKIT_LIBRARIES  path for WebKit's library variable (default: ${WEBKIT_SRC}/WebKitLibraries/win)
#   WEBKIT_REPO_URL   upstream WebKit repository (default: https://github.com/WebKit/WebKit.git)
#   WEBKIT_REF        upstream WebKit ref to build (default: main)
#   WEBKIT_SHA        exact upstream commit to check out (optional; overrides WEBKIT_REF)
#   SKIP_WEBKIT_BUILD 1 to reuse an existing WinCairo build
#   WEBKIT_ARGS       extra arguments for build-webkit (default: --release)

set -euo pipefail

SRC="${SRC:?SRC is required}"
WORKDIR="${WORKDIR:-$(cd "${SRC}/.." && pwd)}"
ARTIFACTS="${ARTIFACTS:-${WORKDIR}/artifacts/windows}"
BUILD_TYPE="${BUILD_TYPE:-Release}"
JOBS="${JOBS:-$(nproc 2>/dev/null || echo 4)}"
WEBKIT_REPO_URL="${WEBKIT_REPO_URL:-https://github.com/WebKit/WebKit.git}"
WEBKIT_REF="${WEBKIT_REF:-main}"
WEBKIT_SHA="${WEBKIT_SHA:-}"
WEBKIT_SRC="${WEBKIT_SRC:-${WORKDIR}/webkit}"
WEBKIT_BUILD_DIR="${WEBKIT_BUILD_DIR:-${WEBKIT_SRC}/WebKitBuild/${BUILD_TYPE}}"
WEBKIT_LIBRARIES="${WEBKIT_LIBRARIES:-${WEBKIT_SRC}/WebKitLibraries/win}"
WEBKIT_ARGS="${WEBKIT_ARGS:-}"
BROWSER_BUILD_DIR="${WORKDIR}/build/windows-${BUILD_TYPE}"

echo "[windows] src=${SRC} build=${BROWSER_BUILD_DIR}"
echo "[windows] upstream WebKit: ${WEBKIT_REPO_URL} ref=${WEBKIT_REF} sha=${WEBKIT_SHA:-latest}"
cd "${SRC}"

if [[ -n "${BUILD_CMD:-}" ]]; then
    echo "[windows] BUILD_CMD override: ${BUILD_CMD}"
    bash -c "${BUILD_CMD}"
    exit 0
fi

winCairoDll() {
    for sub in bin bin64 bin32; do
        if [[ -f "${WEBKIT_BUILD_DIR}/${sub}/WebKit2.dll" ]]; then
            echo "${WEBKIT_BUILD_DIR}/${sub}"
            return 0
        fi
    done
    return 1
}

winCairoLibDir() {
    for sub in lib lib64; do
        if [[ -f "${WEBKIT_BUILD_DIR}/${sub}/WebKit2.lib" ]]; then
            echo "${WEBKIT_BUILD_DIR}/${sub}"
            return 0
        fi
    done
    return 1
}

winCairoIncludeDir() {
    for sub in "WebKit/Headers" "include" "Include" ""; do
        if [[ -f "${WEBKIT_BUILD_DIR}/${sub:+${sub}/}WebKit/WKBase.h" ]]; then
            if [[ -n "${sub}" ]]; then
                echo "${WEBKIT_BUILD_DIR}/${sub}"
            else
                echo "${WEBKIT_BUILD_DIR}"
            fi
            return 0
        fi
    done
    return 1
}

# ---------------------------------------------------------------------------
# Step 1: upstream WebKit Windows port (WinCairo), built from source.
# Skipped automatically when a usable build is already present, or when
# SKIP_WEBKIT_BUILD=1. This step can take hours.
# ---------------------------------------------------------------------------
if [[ "${SKIP_WEBKIT_BUILD:-0}" != "1" && -z "$(winCairoDll || true)" ]]; then
    command -v git >/dev/null || { echo "git is required to fetch WebKit" >&2; exit 20; }
    if [[ ! -d "${WEBKIT_SRC}/.git" ]]; then
        echo "[windows] cloning upstream WebKit into ${WEBKIT_SRC} (shallow, this is large)"
        mkdir -p "$(dirname "${WEBKIT_SRC}")"
        git clone --depth 1 --branch "${WEBKIT_REF}" "${WEBKIT_REPO_URL}" "${WEBKIT_SRC}"
    fi
    if [[ -n "${WEBKIT_SHA}" ]]; then
        echo "[windows] checking out upstream WebKit commit ${WEBKIT_SHA}"
        if ! git -C "${WEBKIT_SRC}" fetch --depth 1 origin "${WEBKIT_SHA}"; then
            echo "[windows] commit fetch failed; fetching ${WEBKIT_REF}"
            git -C "${WEBKIT_SRC}" fetch --depth 1 origin "${WEBKIT_REF}"
        fi
        git -C "${WEBKIT_SRC}" reset --hard FETCH_HEAD
    else
        echo "[windows] updating existing upstream WebKit checkout"
        git -C "${WEBKIT_SRC}" fetch --depth 1 origin "${WEBKIT_REF}"
        git -C "${WEBKIT_SRC}" reset --hard FETCH_HEAD
    fi

    BUILD_ARGS="${WEBKIT_ARGS}"
    if [[ -z "${BUILD_ARGS}" ]]; then
        # Current upstream build-webkit selects the Windows port automatically on Windows
        # (--wincairo was removed; --win is the port flag). --release builds Release.
        # Skip WebKit's own test tools (TestWebKitAPI, WebKitTestRunner): they are not needed
        # for the browser, and BitVector.cpp in TestWebKitAPI does not compile with the
        # current Windows SDK, which defines "small" as a macro in rpcndr.h.
        TEST_ARGS="--cmakeargs=-DENABLE_API_TESTS=OFF --cmakeargs=-DENABLE_LAYOUT_TESTS=OFF --cmakeargs=-DENABLE_CONTENT_EXTENSIONS=ON"
        if grep -q -- "--wincairo" "${WEBKIT_SRC}/Tools/Scripts/build-webkit" 2>/dev/null; then
            BUILD_ARGS="--wincairo --release ${TEST_ARGS}"
        else
            BUILD_ARGS="--release ${TEST_ARGS}"
        fi
    fi

    case "$(uname -s 2>/dev/null || echo unknown)" in
        MINGW*|MSYS*|CYGWIN*)
            # vcpkg is required by upstream build-webkit on Windows (VCPKG_ROOT).
            VCPKG_DIR=""
            for d in "${VCPKG_ROOT:-}" "${VCPKG_INSTALLATION_ROOT:-}" "/c/vcpkg" "C:/vcpkg"; do
                [[ -n "$d" ]] || continue
                if [[ -f "$d/scripts/buildsystems/vcpkg.cmake" ]] && { [[ -f "$d/vcpkg.exe" ]] || [[ -x "$d/vcpkg" ]]; }; then
                    VCPKG_DIR="$d"
                    break
                fi
            done
            if [[ -z "${VCPKG_DIR}" ]]; then
                echo "[windows] vcpkg not found; bootstrapping C:/vcpkg"
                if [[ ! -d "C:/vcpkg/.git" ]]; then
                    git clone --depth 1 https://github.com/microsoft/vcpkg.git C:/vcpkg
                fi
                (cd "C:/vcpkg" && cmd //c "bootstrap-vcpkg.bat -disableMetrics")
                VCPKG_DIR="C:/vcpkg"
            fi
            export VCPKG_ROOT="${VCPKG_DIR}"
            echo "[windows] VCPKG_ROOT=${VCPKG_ROOT}"

            # Load the MSVC environment (Windows SDK + MSVC headers/libs) for clang-cl.
            VSW=""
            for cand in "/c/Program Files (x86)/Microsoft Visual Studio/Installer/vswhere.exe" "/c/Program Files/Microsoft Visual Studio/Installer/vswhere.exe"; do
                [[ -f "$cand" ]] && VSW="$cand" && break
            done
            if [[ -n "${VSW}" ]]; then
                VSPATH="$("${VSW}" -latest -property installationPath 2>/dev/null | tr -d '\r')"
                if [[ -n "${VSPATH}" ]]; then
                    VSPATH_POSIX="$(cygpath -u "${VSPATH}" 2>/dev/null || echo "${VSPATH}")"
                    VCVARS="${VSPATH_POSIX}/VC/Auxiliary/Build/vcvars64.bat"
                    VCVARS_W="$(cygpath -w "${VCVARS}" 2>/dev/null || echo "${VCVARS}")"
                    if [[ -f "${VCVARS}" ]]; then
                        echo "[windows] loading MSVC environment from ${VCVARS_W}"
                        while IFS='=' read -r key val; do
                            # cmd set includes names bash cannot export, e.g. ProgramFiles(x86).
                            [[ "${key}" =~ ^[A-Za-z_][A-Za-z0-9_]*$ ]] || continue
                            export "${key}=${val}"
                        done < <(cmd //c "call \"${VCVARS_W}\" >nul && set" 2>/dev/null | tr -d '\r')
                        # vcvars sets PATH as a Windows semicolon list, exported as "Path".
                        # Convert it back to a POSIX PATH so bash can find commands; MSYS
                        # converts it for native tools again.
                        _win_path="${Path:-${PATH:-}}"
                        PATH=""
                        IFS=';' read -r -a _entries <<< "${_win_path}"
                        for entry in "${_entries[@]}"; do
                            [[ -n "${entry}" ]] || continue
                            posix_entry="$(cygpath -u "${entry}" 2>/dev/null || echo "${entry}")"
                            PATH="${PATH:+${PATH}:}${posix_entry}"
                        done
                        unset Path 2>/dev/null || true
                        export PATH
                    else
                        echo "[windows] warning: vcvars64.bat not found at ${VCVARS_W}" >&2
                    fi
                fi
            fi

            # Upstream Windows docs put XAMPP's Perl and Apache first and LLVM (clang-cl) on PATH.
            for d in "/c/xampp/perl/bin" "/c/xampp/apache/bin" "/c/Program Files/LLVM/bin" "/c/Program Files (x86)/LLVM/bin"; do
                [[ -d "$d" ]] && export PATH="$d:${PATH}"
            done
            export PATH
            # Upstream WebKit dropped MSVC and requires clang-cl on Windows.
            export CC=clang-cl
            export CXX=clang-cl
            echo "[windows] perl: $(perl -v 2>&1 | head -n 2 | tr '\n' ' ')"
            echo "[windows] clang-cl: $(command -v clang-cl || echo 'not found')"
            if command -v clang-cl >/dev/null 2>&1; then
                echo "[windows] clang-cl version: $(clang-cl --version 2>/dev/null | head -n 1 || true)"
            fi
            ;;
    esac

    echo "[windows] building upstream WebKit Windows port (perl Tools/Scripts/build-webkit ${BUILD_ARGS}) -- this can take hours"
    (cd "${WEBKIT_SRC}" && WEBKIT_LIBRARIES="${WEBKIT_LIBRARIES}" perl Tools/Scripts/build-webkit ${BUILD_ARGS})
    # The browser links against Qt's MSVC libraries; let CMake pick the default MSVC compiler.
    unset CC CXX
else
    echo "[windows] using existing WinCairo build in ${WEBKIT_BUILD_DIR}"
fi

WEBKIT_BIN_DIR="$(winCairoDll || true)"
if [[ -z "${WEBKIT_BIN_DIR}" ]]; then
    echo "[windows] WinCairo build output not found in ${WEBKIT_BUILD_DIR} (expected bin/WebKit2.dll; older trees used bin64/WebKit2.dll)" >&2
    exit 21
fi
WEBKIT_LIB_DIR="$(winCairoLibDir || true)"
WEBKIT_INCLUDE_DIR="$(winCairoIncludeDir || true)"

# ---------------------------------------------------------------------------
# Step 2: build the browser against the WinCairo tree.
# ---------------------------------------------------------------------------
export WEBKIT_WINCAIRO_ROOT="${WEBKIT_BUILD_DIR}"

echo "[windows] browser build via scripts/build-windows.ps1 or CMake"
BROWSER_BUILT=0
if [[ -f "${SRC}/scripts/build-windows.ps1" ]] && command -v pwsh >/dev/null 2>&1; then
    echo "[windows] using scripts/build-windows.ps1 via pwsh"
    if ! pwsh -NoProfile -ExecutionPolicy Bypass -File "${SRC}/scripts/build-windows.ps1" \
        -BuildDir "${BROWSER_BUILD_DIR}" -BuildType "${BUILD_TYPE}" -WebKitBuildDir "${WEBKIT_BUILD_DIR}"; then
        echo "[windows] scripts/build-windows.ps1 failed; retrying CMake configure directly" >&2
    else
        BROWSER_BUILT=1
    fi
fi
if [[ "${BROWSER_BUILT}" != "1" ]]; then
    echo "[windows] configuring with CMake"
    CMAKE_EXTRA=()
    [[ -n "${WEBKIT_INCLUDE_DIR}" ]] && CMAKE_EXTRA+=("-DWEBKIT_WINCAIRO_INCLUDE_DIR=${WEBKIT_INCLUDE_DIR}")
    [[ -n "${WEBKIT_LIB_DIR}" ]] && CMAKE_EXTRA+=("-DWEBKIT_WINCAIRO_LIBRARY_DIR=${WEBKIT_LIB_DIR}")
    cmake -S "${SRC}" -B "${BROWSER_BUILD_DIR}" -DCMAKE_BUILD_TYPE="${BUILD_TYPE}" \
        -DWEBKIT_WINCAIRO_ROOT="${WEBKIT_BUILD_DIR}" \
        "${CMAKE_EXTRA[@]}" \
        -DWB_BUILD_TESTS=ON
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
# Ship the complete WinCairo runtime next to the executable (WebKit DLLs, helper
# processes such as WebKitWebProcess/WebKitNetworkProcess and ICU data).
if [[ -d "${WEBKIT_BIN_DIR}" ]]; then
    cp -a "${WEBKIT_BIN_DIR}/." "${PKG}/bin/"
fi
# Qt runtime DLLs and platform plugin (windeployqt from the Qt used for the build).
WINDEPLOYQT=""
for qt_path in ${CMAKE_PREFIX_PATH:-} C:/Qt/6.7.2/msvc2019_64; do
    for cand in "${qt_path}/bin/windeployqt.exe" "${qt_path}/bin/windeployqt" "/c/${qt_path#C:/}/bin/windeployqt.exe"; do
        if [[ -f "${cand}" ]]; then
            WINDEPLOYQT="${cand}"
            break 2
        fi
    done
done
if [[ -n "${WINDEPLOYQT}" ]]; then
    echo "[windows] running windeployqt"
    PKG_BIN_WIN="$(cygpath -w "${PKG}/bin/webkit-browser.exe" 2>/dev/null || echo "${PKG}/bin/webkit-browser.exe")"
    "${WINDEPLOYQT}" --release --no-translations "${PKG_BIN_WIN}" || echo "[windows] warning: windeployqt failed; add Qt's bin folder to PATH to run"
else
    echo "[windows] warning: windeployqt not found; add Qt's bin folder to PATH to run"
fi
[[ -d "${SRC}/resources" ]] && cp -r "${SRC}/resources" "${PKG}/"
printf '%s\n' "${RUN_ID:-}" > "${PKG}/RUN_ID"
ZIP_BASE="webkit-browser-windows-${RUN_ID:-local}"
if command -v zip >/dev/null 2>&1; then
    ( cd "${STAGE}" && zip -qr "${ARTIFACTS}/${ZIP_BASE}.zip" "$(basename "${PKG}")" )
elif command -v pwsh >/dev/null 2>&1; then
    # Git Bash on GitHub Windows runners has no zip. Use PowerShell's Compress-Archive
    # with Windows paths; GNU tar would read "D:\..." as a remote host.
    echo "[windows] zip not found; creating ${ZIP_BASE}.zip with PowerShell Compress-Archive"
    PKG_WIN="$(cygpath -w "${PKG}" 2>/dev/null || echo "${PKG}")"
    ZIP_WIN="$(cygpath -w "${ARTIFACTS}/${ZIP_BASE}.zip" 2>/dev/null || echo "${ARTIFACTS}/${ZIP_BASE}.zip")"
    PKG_WIN="${PKG_WIN}" ZIP_WIN="${ZIP_WIN}" pwsh -NoProfile -Command 'Compress-Archive -Path $env:PKG_WIN -DestinationPath $env:ZIP_WIN -Force'
else
    echo "[windows] zip and pwsh not found; creating ${ZIP_BASE}.tar.gz"
    ( cd "${ARTIFACTS}" && tar -czf "${ZIP_BASE}.tar.gz" -C "${STAGE}" "$(basename "${PKG}")" )
fi
( cd "${ARTIFACTS}" && sha256sum "${ZIP_BASE}".* > "${ZIP_BASE}.sha256" 2>/dev/null || true )
echo "[windows] artifacts:"
ls -la "${ARTIFACTS}"
echo "[windows] done"
