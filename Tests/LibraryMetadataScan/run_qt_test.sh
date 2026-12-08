#!/usr/bin/env bash
# Build and run the QtCore-only LibraryMetadataScan unit test.
# Exits 77 (automake "skip") when Qt5/Qt6 Core is not available.

set -euo pipefail

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_DIR="$(cd -- "$SCRIPT_DIR/../.." && pwd)"
CXX="${CXX:-g++}"

# Prefer the staged Qt6 host installation used by the build environment.
QT_PKGCONFIG_DIR="${QT_PKGCONFIG_DIR:-/tmp/opencode/qt6-host/usr/lib/x86_64-linux-gnu/pkgconfig}"
if [[ -d "$QT_PKGCONFIG_DIR" ]]; then
	export PKG_CONFIG_PATH="$QT_PKGCONFIG_DIR${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
fi

# minizip is optional for the application, but when the staged copy is present
# the ZIP/PK3 tests are built and run too.
STAGE_DIR="${QT_STAGE_DIR:-/var/tmp/drp-qt6-build/stage}"
MINIZIP_CFLAGS=()
MINIZIP_LIBS=()
if [[ -f "$STAGE_DIR/usr/include/minizip/unzip.h" ]]; then
	MINIZIP_CFLAGS+=( "-I$STAGE_DIR/usr/include" )
	MINIZIP_LIBS+=( "-L$STAGE_DIR/usr/lib/x86_64-linux-gnu" "-lminizip" "-lz" )
fi

TMP_BASE="${TMPDIR:-/tmp/opencode}"
mkdir -p -- "$TMP_BASE"
BUILD_DIR="$(mktemp -d -- "$TMP_BASE/doomrunnerplus-library-metadata-scan-test.XXXXXX")"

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

	"$CXX" -std=c++17 -fPIC \
		-I"$PROJECT_DIR/Sources" \
		"${qt_cflags[@]}" \
		"${MINIZIP_CFLAGS[@]}" \
		"$SCRIPT_DIR/test_library_metadata_scan.cpp" \
		"$PROJECT_DIR/Sources/LocalLibrary.cpp" \
		"${qt_libs[@]}" \
		"${MINIZIP_LIBS[@]}" \
		-o "$BUILD_DIR/test_library_metadata_scan"

	LD_LIBRARY_PATH="$STAGE_DIR/usr/lib/x86_64-linux-gnu${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" \
		"$BUILD_DIR/test_library_metadata_scan"
	exit 0
done

echo "Qt5/Qt6 Core development files not found; skipping LibraryMetadataScan test" >&2
exit 77
