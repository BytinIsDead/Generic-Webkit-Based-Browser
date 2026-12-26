#!/usr/bin/env bash
# Clears the contents of a WebKit WinCairo build directory when it was configured with a
# different DEVELOPER_MODE than the requested build. Source this file and call:
#   reset_webkit_build_identity <build-dir> <build args>
#
# Upstream WebKit (Source/cmake/WebKitCommon.cmake) writes the build identity variables
# (CMAKE_BUILD_TYPE, PORT, DEVELOPER_MODE, ...) to .webkit-config-stamp and refuses to
# reconfigure an existing build directory when one of them changes:
#   DEVELOPER_MODE changed from 'ON' to 'OFF'. ... Delete the build directory and reconfigure.
# build-webkit always passes -DDEVELOPER_MODE=ON, so enabling production ThinLTO with a later
# -DDEVELOPER_MODE=OFF on a restored or cached tree that was configured with ON would stop
# there. Following upstream's error message, delete the build directory contents (CMake cache,
# CMakeFiles, ninja files, stamp, generated files and old outputs) except vcpkg_installed. The
# checkout and the expensive vcpkg packages stay; CMake then reconfigures and ninja builds
# everything with the new flags (a full WebKit rebuild).
reset_webkit_build_identity() {
    local build_dir="${1:?build directory is required}"
    local build_args="${2:-}"
    local stamp="${build_dir}/.webkit-config-stamp"
    local cache="${build_dir}/CMakeCache.txt"
    local want_dev_mode="ON"
    local had_dev_mode=""
    if [[ "${build_args}" == *"-DDEVELOPER_MODE=OFF"* ]]; then
        want_dev_mode="OFF"
    fi
    if [[ -f "${stamp}" ]]; then
        had_dev_mode="$(grep -m1 '^DEVELOPER_MODE=' "${stamp}" 2>/dev/null | cut -d= -f2- | tr -d '\r' || true)"
    fi
    if [[ -z "${had_dev_mode}" && -f "${cache}" ]]; then
        # A -D value that the project does not declare as a cache option is stored with type
        # UNINITIALIZED, so do not require :BOOL here.
        had_dev_mode="$(grep -m1 '^DEVELOPER_MODE:[^=]*=' "${cache}" 2>/dev/null | cut -d= -f2- | tr -d '\r' || true)"
    fi
    if [[ -n "${had_dev_mode}" && "${had_dev_mode}" != "${want_dev_mode}" ]]; then
        echo "[webkit] build tree ${build_dir} was configured with DEVELOPER_MODE=${had_dev_mode}; deleting its contents except vcpkg_installed to switch to DEVELOPER_MODE=${want_dev_mode} (full WebKit rebuild)"
        find "${build_dir}" -mindepth 1 -maxdepth 1 ! -name 'vcpkg_installed' -exec rm -rf {} +
    fi
}
