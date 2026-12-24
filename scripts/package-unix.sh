#!/usr/bin/env bash
# Packages the source tree for Unix-like systems (FreeBSD, OpenBSD, NetBSD, illumos/Solaris/
# OpenIndiana and other Unix). A source tarball is used instead of a binary built on one Linux
# runner because each BSD/illumos system links against its own WPE WebKit and X11/cairo build.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SUFFIX="${PACKAGE_SUFFIX:-$(date +%Y%m%d)}"
OUT_DIR="${ROOT}/dist"
OUT="${OUT_DIR}/webkit-browser-unix-${SUFFIX}.tar.gz"
mkdir -p "${OUT_DIR}"

if git -C "${ROOT}" rev-parse --is-inside-work-tree >/dev/null 2>&1; then
    git -C "${ROOT}" archive --format=tar.gz --prefix=webkit-browser-unix/ -o "${OUT}" HEAD
else
    tar -C "${ROOT}" \
        --exclude=build --exclude=build-* --exclude=dist --exclude=.git \
        -czf "${OUT}" .
fi

if command -v sha256sum >/dev/null 2>&1; then
    (cd "${OUT_DIR}" && sha256sum "$(basename "${OUT}")" > "$(basename "${OUT}").sha256")
elif command -v shasum >/dev/null 2>&1; then
    (cd "${OUT_DIR}" && shasum -a 256 "$(basename "${OUT}")" > "$(basename "${OUT}").sha256")
fi

ls -lh "${OUT}"
