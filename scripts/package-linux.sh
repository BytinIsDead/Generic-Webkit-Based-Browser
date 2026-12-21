#!/usr/bin/env bash
# Package a Linux build into a relocatable tar.gz archive.
#
# Usage: scripts/package-linux.sh [--no-build]
# Output: dist/webkit-browser-linux-<arch>.tar.gz containing:
#   bin/webkit-browser
#   share/applications/webkit-browser.desktop
#   share/icons/hicolor/scalable/apps/webkit-browser.svg
#   share/webkit-browser/resources/{content-blocker.json,js/,extensions/}
# Environment: BUILD_DIR (default: build-cmake), BUILD_TYPE (default: Release).
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${BUILD_DIR:-$ROOT/build-cmake}"
BUILD_TYPE="${BUILD_TYPE:-Release}"
NO_BUILD=0
if [ "${1:-}" = "--no-build" ]; then
    NO_BUILD=1
fi

die() { echo "package-linux: $*" >&2; exit 1; }

BINARY="$BUILD_DIR/webkit-browser"
if [ "$NO_BUILD" = "0" ] || [ ! -x "$BINARY" ]; then
    BUILD_DIR="$BUILD_DIR" BUILD_TYPE="$BUILD_TYPE" "$ROOT/scripts/build-linux.sh"
fi
[ -x "$BINARY" ] || die "webkit-browser binary not found at $BINARY."

ARCH="$(uname -m)"
DIST_DIR="$ROOT/dist"
STAGE="$(mktemp -d "${TMPDIR:-/tmp}/wb-package.XXXXXX")"
trap 'rm -rf "$STAGE"' EXIT

mkdir -p "$STAGE/bin" \
         "$STAGE/share/applications" \
         "$STAGE/share/icons/hicolor/scalable/apps" \
         "$STAGE/share/webkit-browser"
install -m 755 "$BINARY" "$STAGE/bin/webkit-browser"
install -m 644 "$ROOT/packaging/linux/webkit-browser.desktop" "$STAGE/share/applications/webkit-browser.desktop"
install -m 644 "$ROOT/packaging/linux/webkit-browser.svg" "$STAGE/share/icons/hicolor/scalable/apps/webkit-browser.svg"
cp -R "$ROOT/resources" "$STAGE/share/webkit-browser/resources"
find "$STAGE/share/webkit-browser/resources" -name '*.md' -delete

mkdir -p "$DIST_DIR"
ARCHIVE="$DIST_DIR/webkit-browser-linux-$ARCH.tar.gz"
tar -C "$STAGE" -czf "$ARCHIVE" .

echo "Packaged: $ARCHIVE"
echo "Install on a target machine with:"
echo "  sudo tar -C /usr/local -xzf $(basename "$ARCHIVE")"
echo "  # then run: webkit-browser   (resources are looked up next to the binary or via WB_RESOURCES_DIR)"
