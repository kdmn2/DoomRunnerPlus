#!/usr/bin/env bash
# Build and run the QtCore-only ZDoomSavePreview unit test.
# Exits 77 (automake "skip") when Qt5/Qt6 Core or the staged minizip is not available.
#
# Defaults match the DoomRunnerPlus build environment:
#   Qt6 Core pkg-config: /tmp/opencode/qt6-host/usr/lib/x86_64-linux-gnu/pkgconfig
#   minizip stage:       /var/tmp/drp-qt6-build/stage
# Override with QT_PKGCONFIG_DIR and MINIZIP_STAGE if needed.

set -euo pipefail

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_DIR="$(cd -- "$SCRIPT_DIR/../.." && pwd)"
CXX="${CXX:-g++}"

QT_PKGCONFIG_DIR="${QT_PKGCONFIG_DIR:-/tmp/opencode/qt6-host/usr/lib/x86_64-linux-gnu/pkgconfig}"
MINIZIP_STAGE="${MINIZIP_STAGE:-/var/tmp/drp-qt6-build/stage}"

if [[ -d "$QT_PKGCONFIG_DIR" ]]; then
	export PKG_CONFIG_PATH="$QT_PKGCONFIG_DIR${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
	QT_LIB_DIR="$(dirname -- "$QT_PKGCONFIG_DIR")"
	export LD_LIBRARY_PATH="$QT_LIB_DIR${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
fi

MINIZIP_INCLUDE="$MINIZIP_STAGE/usr/include"
MINIZIP_LIB_DIR="$MINIZIP_STAGE/usr/lib/x86_64-linux-gnu"
if [[ ! -f "$MINIZIP_INCLUDE/minizip/unzip.h" || ! -e "$MINIZIP_LIB_DIR/libminizip.so" ]]; then
	echo "Staged minizip not found under $MINIZIP_STAGE; skipping SavePreview test" >&2
	exit 77
fi
export LD_LIBRARY_PATH="$MINIZIP_LIB_DIR${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"

TMP_BASE="${TMPDIR:-/var/tmp/drp-qt6-build}"
mkdir -p -- "$TMP_BASE"
BUILD_DIR="$(mktemp -d -- "$TMP_BASE/doomrunnerplus-savepreview-test.XXXXXX")"

cleanup() {
	rm -rf -- "$BUILD_DIR"
}
trap cleanup EXIT

for qt_major in 6 5; do
	if ! command -v pkg-config >/dev/null 2>&1; then
		break
	fi
	if ! pkg-config --exists "Qt${qt_major}Core"; then
		continue
	fi

	read -r -a qt_cflags <<< "$(pkg-config --cflags "Qt${qt_major}Core")"
	read -r -a qt_libs <<< "$(pkg-config --libs "Qt${qt_major}Core")"

	"$CXX" -std=c++17 -fPIC -Wall -Wextra \
		-I"$PROJECT_DIR/Sources" \
		-I"$MINIZIP_INCLUDE" \
		"${qt_cflags[@]}" \
		"$SCRIPT_DIR/test_save_preview.cpp" \
		-L"$MINIZIP_LIB_DIR" -lminizip -lz \
		"${qt_libs[@]}" \
		-o "$BUILD_DIR/test_save_preview"
	"$BUILD_DIR/test_save_preview"
	exit 0
done

echo "Qt5/Qt6 Core development files not found; skipping SavePreview test" >&2
exit 77
