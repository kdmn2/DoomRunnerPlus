#!/usr/bin/env bash
# Build and run the TitleArtwork extractor unit test against the staged Qt6/minizip toolchain.
# Exits 77 (automake "skip") when the staged development files are not available.

set -euo pipefail

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_DIR="$(cd -- "$SCRIPT_DIR/../.." && pwd)"
STAGE="${DRP_QT_STAGE:-/var/tmp/drp-qt6-build/stage}"
CXX="${CXX:-g++}"
TMP_BASE="${DRP_TEST_TMP:-/var/tmp/drp-qt6-build}"

if ! command -v pkg-config >/dev/null 2>&1; then
	echo "pkg-config not found; skipping TitleArtwork test" >&2
	exit 77
fi

export PKG_CONFIG_PATH="$STAGE/usr/lib/x86_64-linux-gnu/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
export PKG_CONFIG_SYSROOT_DIR="$STAGE"
export LD_LIBRARY_PATH="$STAGE/usr/lib/x86_64-linux-gnu${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export DRP_TEST_TMP="$TMP_BASE"

if ! pkg-config --exists Qt6Gui minizip; then
	echo "staged Qt6Gui/minizip development files not found; skipping TitleArtwork test" >&2
	exit 77
fi

mkdir -p -- "$TMP_BASE"
BUILD_DIR="$(mktemp -d -- "$TMP_BASE/doomrunnerplus-titleartwork-build.XXXXXX")"

cleanup() {
	rm -rf -- "$BUILD_DIR"
}
trap cleanup EXIT

read -r -a qt_cflags <<< "$(pkg-config --cflags Qt6Gui minizip)"
read -r -a qt_libs <<< "$(pkg-config --libs Qt6Gui minizip)"

"$CXX" -std=c++17 -fPIC -Wall -Wextra \
	-I"$PROJECT_DIR/Sources" \
	-I"$STAGE/usr/include" \
	"${qt_cflags[@]}" \
	"$SCRIPT_DIR/test_title_artwork.cpp" \
	"${qt_libs[@]}" \
	-o "$BUILD_DIR/test_title_artwork"

"$BUILD_DIR/test_title_artwork"
