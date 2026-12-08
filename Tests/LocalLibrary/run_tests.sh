#!/usr/bin/env bash
# Build and run the QtCore-only LocalLibrary unit test.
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

TMP_BASE="${TMPDIR:-/tmp/opencode}"
mkdir -p -- "$TMP_BASE"
BUILD_DIR="$(mktemp -d -- "$TMP_BASE/doomrunnerplus-local-library-test.XXXXXX")"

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
		"$SCRIPT_DIR/test_local_library.cpp" \
		"$PROJECT_DIR/Sources/LocalLibrary.cpp" \
		"${qt_libs[@]}" \
		-o "$BUILD_DIR/test_local_library"
	"$BUILD_DIR/test_local_library"
	exit 0
done

echo "Qt5/Qt6 Core development files not found; skipping LocalLibrary test" >&2
exit 77
