#!/usr/bin/env bash
# Windows build script (Git Bash / MSYS2 on a Windows host, including GitHub-hosted
# windows-2022 runners with Visual Studio 2022 + LLVM 20). It builds the WebKit Windows port (WinCairo) from the
# upstream WebKit repository and then builds WebKit Browser against it.
#
# The WebKit checkout and WebKitBuild/Release are meant to be kept between runs (the CI
# workflow caches them). Each run fetches the requested upstream revision into that checkout
# with git and rebuilds incrementally; build-webkit is skipped when the checkout, flags and
# local upstream patches are unchanged since the last successful build.
#
# Environment: SRC, WORKDIR, ARTIFACTS, RUN_ID, BUILD_TYPE, BUILD_CMD.
# Optional:
#   WEBKIT_SRC        path to the WebKit checkout (default: ${WORKDIR}/webkit)
#   WEBKIT_BUILD_DIR  path to the WebKit WinCairo build output (default: ${WEBKIT_SRC}/WebKitBuild/Release)
#   WEBKIT_LIBRARIES  path for WebKit's library variable (default: ${WEBKIT_SRC}/WebKitLibraries/win)
#   WEBKIT_REPO_URL   upstream WebKit repository (default: https://github.com/WebKit/WebKit.git)
#   WEBKIT_REF        upstream WebKit ref to build (default: main)
#   WEBKIT_SHA        exact upstream commit to check out (optional; overrides WEBKIT_REF)
#   SKIP_WEBKIT_BUILD 1 to reuse an existing WinCairo build without updating WebKit
#   WEBKIT_ARGS       extra arguments for build-webkit (default: --release with content extensions, Skia, JIT and production ThinLTO)
#   CMAKE_GENERATOR   CMake generator for the browser build (CI sets Ninja so CMake uses sccache;
#                     the default lets CMake pick Visual Studio)

set -euo pipefail

SRC="${SRC:?SRC is required}"
# Shared with the standalone WebKit workflow: reset a cached build tree whose DEVELOPER_MODE
# differs from the requested one (upstream WebKitCommon.cmake refuses to change identity
# variables in an existing build directory).
source "${SRC}/ci/reset-webkit-build-cache.sh"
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

# Load the MSVC environment (cl.exe, Windows SDK headers/libraries) from vcvars64.bat. Needed
# for clang-cl/WebKit and for CMake's Ninja generator with MSVC; the Visual Studio generator
# locates the toolchain itself. Safe to call more than once.
load_msvc_env() {
    [[ -n "${MSVC_ENV_LOADED:-}" ]] && return 0
    local VSW="" cand
    for cand in "/c/Program Files (x86)/Microsoft Visual Studio/Installer/vswhere.exe" "/c/Program Files/Microsoft Visual Studio/Installer/vswhere.exe"; do
        [[ -f "$cand" ]] && VSW="$cand" && break
    done
    [[ -n "${VSW}" ]] || return 0
    local VSPATH VSPATH_POSIX VCVARS VCVARS_W _win_path entry posix_entry
    local -a _entries
    VSPATH="$("${VSW}" -latest -property installationPath 2>/dev/null | tr -d '\r')"
    [[ -n "${VSPATH}" ]] || return 0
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
        MSVC_ENV_LOADED=1
    else
        echo "[windows] warning: vcvars64.bat not found at ${VCVARS_W}" >&2
    fi
}

# Directory with the Microsoft VC++ runtime DLLs (app-local deployment). The WinCairo DLLs
# import MSVCP140/MSVCP140_2/VCRUNTIME140/VCRUNTIME140_1, so the package ships these DLLs next
# to the exe and runs on Windows without the VC++ redistributable installed.
vcRuntimeDllDir() {
    local VSW="" VSPATH redist best cand
    for cand in "/c/Program Files (x86)/Microsoft Visual Studio/Installer/vswhere.exe" "/c/Program Files/Microsoft Visual Studio/Installer/vswhere.exe"; do
        [[ -f "$cand" ]] && VSW="$cand" && break
    done
    [[ -n "${VSW}" ]] || return 1
    VSPATH="$("${VSW}" -latest -property installationPath 2>/dev/null | tr -d '\r')"
    [[ -n "${VSPATH}" ]] || return 1
    VSPATH="$(cygpath -u "${VSPATH}" 2>/dev/null || echo "${VSPATH}")"
    redist="${VSPATH}/VC/Redist/MSVC"
    [[ -d "${redist}" ]] || return 1
    best="$(ls -1d "${redist}"/*/x64/Microsoft.VC*.CRT 2>/dev/null | sort -V | tail -n1 || true)"
    [[ -n "${best}" && -d "${best}" ]] || return 1
    printf '%s\n' "${best}"
}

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

# One-line compatibility fixes for the upstream WebKit checkout, applied after every
# update. Each replacement only runs while the old upstream text is present, so it is safe
# with newer upstream revisions (and skips itself once upstream has the fix).
applyUpstreamPatches() {
    local contentRuleList="${WEBKIT_SRC}/Source/WebKit/UIProcess/API/APIContentRuleListStore.cpp"
    [[ -f "${contentRuleList}" ]] || return 0
    if grep -qF 'WebKit::NetworkCache::Data(sourceJSON.span8())' "${contentRuleList}"; then
        # Upstream WebKit main (Dec 2026) does not compile with ENABLE_CONTENT_EXTENSIONS on
        # WinCairo: Data(std::span<const Latin1Character>) is an ambiguous conversion for the
        # NetworkCache::Data constructors used with USE(CURL) under clang-cl. Pass the 8-bit
        # span through asBytes() like the 16-bit branch next to it already does.
        echo "[windows] applying upstream compile fix: APIContentRuleListStore.cpp (asBytes for span8)"
        sed -i 's/WebKit::NetworkCache::Data(sourceJSON\.span8())/WebKit::NetworkCache::Data(asBytes(sourceJSON.span8()))/g' "${contentRuleList}"
    fi
    # Upstream WebKit main (Dec 2026) does not link with ENABLE_CONTENT_EXTENSIONS on WinCairo:
    # API::ContentRuleListStore's default constructor calls defaultStorePath(), but that member
    # is defined only in Cocoa/APIContentRuleListStoreCocoa.mm. Add a Windows definition that
    # uses the local user storage directory (as WKWebsiteDataStore does). This only runs while
    # the .cpp has no definition yet, so it is idempotent and skips itself once upstream adds one.
    if ! grep -qF 'ContentRuleListStore::defaultStorePath()' "${contentRuleList}" \
        && grep -qF 'using namespace FileSystem;' "${contentRuleList}"; then
        echo "[windows] applying upstream link fix: APIContentRuleListStore.cpp (WinCairo defaultStorePath)"
        local tmp="${contentRuleList}.gwb-tmp"
        awk '
            { print }
            !inserted && $0 == "using namespace FileSystem;" {
                print ""
                print "#if OS(WINDOWS)"
                print "WTF::String ContentRuleListStore::defaultStorePath()"
                print "{"
                print "    return pathByAppendingComponent(localUserSpecificStorageDirectory(), \"ContentRuleListStore\"_s);"
                print "}"
                print "#endif"
                inserted = 1
            }
        ' "${contentRuleList}" > "${tmp}" && mv "${tmp}" "${contentRuleList}"
    fi
}

# Pull the requested upstream revision into the (possibly cached) checkout with git.
# Fetch + reset --hard is used instead of "git pull --ff-only" because a depth-1 clone has
# no connected history to fast-forward. reset --hard only rewrites files that changed
# upstream, so ninja/make rebuild just those files on the next build-webkit run.
updateWebKitCheckout() {
    if [[ ! -d "${WEBKIT_SRC}/.git" ]]; then
        echo "[windows] cloning upstream WebKit into ${WEBKIT_SRC} (shallow, this is large)"
        mkdir -p "$(dirname "${WEBKIT_SRC}")"
        git clone --depth 1 --branch "${WEBKIT_REF}" "${WEBKIT_REPO_URL}" "${WEBKIT_SRC}"
    fi
    local current want
    current="$(git -C "${WEBKIT_SRC}" rev-parse HEAD 2>/dev/null || true)"
    want="${WEBKIT_SHA:-}"
    if [[ -n "${want}" && "${current}" == "${want}" ]]; then
        echo "[windows] upstream WebKit checkout is current (${current:0:12})"
        return 0
    fi
    echo "[windows] pulling upstream WebKit updates (${current:0:12} -> ${want:-${WEBKIT_REF}})"
    if [[ -n "${want}" ]]; then
        if ! git -C "${WEBKIT_SRC}" fetch --depth 1 origin "${want}"; then
            echo "[windows] commit fetch failed; fetching ${WEBKIT_REF}"
            git -C "${WEBKIT_SRC}" fetch --depth 1 origin "${WEBKIT_REF}"
        fi
    else
        git -C "${WEBKIT_SRC}" fetch --depth 1 origin "${WEBKIT_REF}"
    fi
    git -C "${WEBKIT_SRC}" reset --hard FETCH_HEAD
    echo "[windows] upstream WebKit is now $(git -C "${WEBKIT_SRC}" rev-parse --short HEAD)"
}

# ---------------------------------------------------------------------------
# Step 1: upstream WebKit Windows port (WinCairo), built from source.
# The checkout and build tree are reusable between runs: update the checkout with git,
# apply compatibility patches and let build-webkit rebuild incrementally. The build is
# skipped when SKIP_WEBKIT_BUILD=1, or when WebKit2.dll exists and the marker matches
# (same revision, flags and patches). A cold build can take hours.
# ---------------------------------------------------------------------------
if [[ "${SKIP_WEBKIT_BUILD:-0}" == "1" ]]; then
    echo "[windows] SKIP_WEBKIT_BUILD=1: using existing WinCairo build in ${WEBKIT_BUILD_DIR}"
else
    command -v git >/dev/null || { echo "git is required to fetch WebKit" >&2; exit 20; }
    updateWebKitCheckout
    applyUpstreamPatches

    BUILD_ARGS="${WEBKIT_ARGS}"
    if [[ -z "${BUILD_ARGS}" ]]; then
        # Current upstream build-webkit selects the Windows port automatically on Windows
        # (--wincairo was removed; --win is the port flag). --release builds Release (never
        # Debug). Skip WebKit's own test tools (TestWebKitAPI, WebKitTestRunner): they are not
        # needed for the browser, and BitVector.cpp in TestWebKitAPI does not compile with the
        # current Windows SDK, which defines "small" as a macro in rpcndr.h.
        # ENABLE_CONTENT_EXTENSIONS compiles WebKit content blockers for the browser's ad blocker.
        TEST_ARGS="--cmakeargs=-DENABLE_API_TESTS=OFF --cmakeargs=-DENABLE_LAYOUT_TESTS=OFF --cmakeargs=-DENABLE_CONTENT_EXTENSIONS=ON"
        # Force every JavaScriptCore JIT tier on in the Release build: Baseline/DFG/FTL for
        # JavaScript and BBQ/OMG for WebAssembly. Current upstream x86_64 Windows defaults are
        # already ON; passing them explicitly keeps the rolling cached build tree on JIT even if
        # an upstream default changes.
        JIT_ARGS="--cmakeargs=-DENABLE_JIT=ON --cmakeargs=-DENABLE_DFG_JIT=ON --cmakeargs=-DENABLE_FTL_JIT=ON --cmakeargs=-DENABLE_WEBASSEMBLY=ON --cmakeargs=-DENABLE_WEBASSEMBLY_BBQJIT=ON --cmakeargs=-DENABLE_WEBASSEMBLY_OMGJIT=ON"
        # Render with Skia (the Windows port's default) and build the engine in production mode
        # with clang-cl ThinLTO. build-webkit always passes -DDEVELOPER_MODE=ON, which adds
        # developer-only flags and skips WebKit's clang-cl LTO branch (WebKitCompilerFlags.cmake
        # only adds -flto=${LTO_MODE} and /opt:lldlto=2 when DEVELOPER_MODE is OFF). The
        # --cmakeargs come after build-webkit's own flags, so this -DDEVELOPER_MODE=OFF wins
        # (CMake keeps the last -D value). ThinLTO optimizes across translation units in
        # JavaScriptCore, WebCore and WebKit2 with lld-link, which is expected to speed up
        # JavaScript and WebAssembly execution and page rendering. /opt:lldltojobs=2 caps the
        # parallel ThinLTO codegen threads per link so the links fit in a 16 GB CI runner; the
        # CI build steps also set WEBKIT_NINJA_LINK_MAX=1 to link one target at a time.
        # Changing these flags changes BUILD_ID, so the cached build tree is reconfigured and
        # rebuilt (a full WebKit rebuild). reset_webkit_build_identity (ci/reset-webkit-build-cache.sh,
        # called below) deletes the contents of a reused tree that was configured with a
        # different DEVELOPER_MODE (keeping vcpkg_installed), because upstream
        # WebKitCommon.cmake refuses to change identity variables in place.
        LTO_LIMIT_ARGS="--cmakeargs=-DCMAKE_EXE_LINKER_FLAGS=/opt:lldltojobs=2 --cmakeargs=-DCMAKE_SHARED_LINKER_FLAGS=/opt:lldltojobs=2 --cmakeargs=-DCMAKE_MODULE_LINKER_FLAGS=/opt:lldltojobs=2"
        PERF_ARGS="--cmakeargs=-DUSE_SKIA=ON --cmakeargs=-DDEVELOPER_MODE=OFF --cmakeargs=-DLTO_MODE=thin ${LTO_LIMIT_ARGS}"
        if grep -q -- "--wincairo" "${WEBKIT_SRC}/Tools/Scripts/build-webkit" 2>/dev/null; then
            BUILD_ARGS="--wincairo --release ${TEST_ARGS} ${JIT_ARGS} ${PERF_ARGS}"
        else
            BUILD_ARGS="--release ${TEST_ARGS} ${JIT_ARGS} ${PERF_ARGS}"
        fi
    fi

    CONTENT_RULE_LIST="${WEBKIT_SRC}/Source/WebKit/UIProcess/API/APIContentRuleListStore.cpp"
    PATCH_ID="none"
    if [[ -f "${CONTENT_RULE_LIST}" ]]; then
        PATCH_ID="$(cksum "${CONTENT_RULE_LIST}" 2>/dev/null | awk '{print $1 "-" $2}')"
    fi
    BUILD_ID="$(git -C "${WEBKIT_SRC}" rev-parse HEAD)|${BUILD_ARGS}|${PATCH_ID}"
    BUILD_MARKER="${WEBKIT_BUILD_DIR}/.gwb-webkit-build-id"

    if [[ -n "$(winCairoDll || true)" && -f "${BUILD_MARKER}" && "$(cat "${BUILD_MARKER}" 2>/dev/null || true)" == "${BUILD_ID}" ]]; then
        echo "[windows] WinCairo build is up to date (${BUILD_ID%%|*}); skipping build-webkit"
    else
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
                load_msvc_env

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

        echo "[windows] building upstream WebKit Windows port (perl Tools/Scripts/build-webkit ${BUILD_ARGS}) -- incremental when a previous build tree exists, a cold build can take hours"
        reset_webkit_build_identity "${WEBKIT_BUILD_DIR}" "${BUILD_ARGS}"
        (cd "${WEBKIT_SRC}" && WEBKIT_LIBRARIES="${WEBKIT_LIBRARIES}" perl Tools/Scripts/build-webkit ${BUILD_ARGS})
        # The browser is built with CMake; let CMake pick the default MSVC compiler.
        unset CC CXX
        mkdir -p "${WEBKIT_BUILD_DIR}" 2>/dev/null || true
        printf '%s\n' "${BUILD_ID}" > "${BUILD_MARKER}" 2>/dev/null || true
    fi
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

# Ninja is needed for the Ninja generator (used with sccache). If it is missing, fall back to
# the default generator so the browser build still works without a compiler cache.
if [[ "${CMAKE_GENERATOR:-}" == "Ninja" ]] && ! command -v ninja >/dev/null 2>&1; then
    echo "[windows] warning: ninja not found; using the default CMake generator without sccache" >&2
    unset CMAKE_GENERATOR
fi

# CMake's Ninja generator with MSVC needs cl.exe and the SDK variables in the environment.
# When the WebKit step was skipped (up-to-date cache) vcvars has not been loaded yet.
if [[ "${CMAKE_GENERATOR:-}" == "Ninja" ]] && ! command -v cl.exe >/dev/null 2>&1; then
    case "$(uname -s 2>/dev/null || echo unknown)" in
        MINGW*|MSYS*|CYGWIN*) load_msvc_env ;;
    esac
fi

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
# Strip debug symbols, import libraries and WebKit's own test/developer tools: the package only
# needs the browser exe, the WinCairo runtime DLLs/helper processes and ICU data.
find "${PKG}/bin" -type f \( -name '*.pdb' -o -name '*.lib' -o -name '*.exp' -o -name '*.ilk' \) -delete
find "${PKG}/bin" -maxdepth 1 -type f \( -iname 'MiniBrowser*' -o -iname 'TestWebKitAPI*' -o -iname 'WebKitTestRunner*' \
    -o -iname 'DumpRenderTree*' -o -iname 'WebKitWebDriver*' -o -iname 'jsc*' \) -delete
# Ship the Microsoft VC++ runtime DLLs next to the exe (app-local deployment): the WinCairo
# DLLs import MSVCP140/MSVCP140_2/VCRUNTIME140/VCRUNTIME140_1, so the package runs on Windows
# without the VC++ redistributable installed.
VC_CRT_DIR="$(vcRuntimeDllDir || true)"
if [[ -n "${VC_CRT_DIR}" ]]; then
    cp -f "${VC_CRT_DIR}"/*.dll "${PKG}/bin/" 2>/dev/null || true
    echo "[windows] bundled VC++ runtime DLLs from ${VC_CRT_DIR}"
fi
# Fail instead of shipping a package that cannot start on a clean Windows install.
for dll in msvcp140.dll msvcp140_2.dll vcruntime140.dll vcruntime140_1.dll; do
    if [[ ! -f "${PKG}/bin/${dll}" ]]; then
        echo "[windows] Microsoft VC++ runtime DLL ${dll} is missing from the package (looked in ${VC_CRT_DIR:-the Visual Studio redistributable folder})" >&2
        exit 23
    fi
done
# Only the runtime resources the native frontend reads: the built-in content blocker rules and
# the bundled filter lists. Extension samples and test data are not shipped.
if [[ -f "${SRC}/resources/content-blocker.json" ]]; then
    mkdir -p "${PKG}/resources/filters"
    cp -f "${SRC}/resources/content-blocker.json" "${PKG}/resources/"
    if [[ -d "${SRC}/resources/filters" ]]; then
        cp -a "${SRC}/resources/filters/." "${PKG}/resources/filters/"
        find "${PKG}/resources/filters" -type f -name '*.md' -delete
    fi
fi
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
