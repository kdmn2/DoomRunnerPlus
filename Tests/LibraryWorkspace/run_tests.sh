#!/usr/bin/env bash
# Build and run the offscreen Qt Widgets test for Sources/Widgets/LibraryWorkspace.hpp.
# Generates ui_LibraryWorkspace.h and moc_LibraryWorkspace.cpp from the real form and header.
# Exits 77 (automake "skip") when the staged Qt6 Widgets development files are unavailable.

set -euo pipefail

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_DIR="$(cd -- "$SCRIPT_DIR/../.." && pwd)"
STAGE="${DRP_QT_STAGE:-/var/tmp/drp-qt6-build/stage}"
CXX="${CXX:-g++}"
TMP_BASE="${DRP_TEST_TMP:-/var/tmp/drp-qt6-build}"

if ! command -v pkg-config >/dev/null 2>&1; then
	echo "pkg-config not found; skipping LibraryWorkspace test" >&2
	exit 77
fi

export PKG_CONFIG_PATH="$STAGE/usr/lib/x86_64-linux-gnu/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
export PKG_CONFIG_SYSROOT_DIR="$STAGE"
export LD_LIBRARY_PATH="$STAGE/usr/lib/x86_64-linux-gnu${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export DRP_TEST_TMP="$TMP_BASE"
# The widget must run headless; the test itself does not need a real display.
export QT_QPA_PLATFORM="${QT_QPA_PLATFORM:-offscreen}"

if ! pkg-config --exists Qt6Widgets Qt6Gui; then
	echo "staged Qt6Widgets/Qt6Gui development files not found; skipping LibraryWorkspace test" >&2
	exit 77
fi

# Prefer explicitly overridden tools, then the staged Qt installation, then PATH.
find_qt_tool() {
	local name="$1"
	local override_var="$2"
	local override="${!override_var:-}"

	if [[ -n "$override" ]]; then
		printf '%s\n' "$override"
		return 0
	fi
	if [[ -x "$STAGE/usr/lib/qt6/libexec/$name" ]]; then
		printf '%s\n' "$STAGE/usr/lib/qt6/libexec/$name"
		return 0
	fi
	if command -v "$name" >/dev/null 2>&1; then
		command -v "$name"
		return 0
	fi
	return 1
}

if ! UIC="$(find_qt_tool uic DRP_UIC)" || ! MOC="$(find_qt_tool moc DRP_MOC)"; then
	echo "Qt6 uic/moc not found; skipping LibraryWorkspace test" >&2
	exit 77
fi

mkdir -p -- "$TMP_BASE"
BUILD_DIR="$(mktemp -d -- "$TMP_BASE/doomrunnerplus-library-workspace-build.XXXXXX")"

cleanup() {
	rm -rf -- "$BUILD_DIR"
}
trap cleanup EXIT

# Keep compiler intermediates next to the build outputs; the default /tmp may be small or quota-limited.
export TMPDIR="$BUILD_DIR"

read -r -a qt_cflags <<< "$(pkg-config --cflags Qt6Widgets Qt6Gui)"
read -r -a qt_libs <<< "$(pkg-config --libs Qt6Widgets Qt6Gui)"

"$UIC" "$PROJECT_DIR/Forms/LibraryWorkspace.ui" -o "$BUILD_DIR/ui_LibraryWorkspace.h"
"$MOC" -I"$PROJECT_DIR/Sources" -I"$PROJECT_DIR/Sources/Widgets" \
	"$PROJECT_DIR/Sources/Widgets/LibraryWorkspace.hpp" -o "$BUILD_DIR/moc_LibraryWorkspace.cpp"

"$CXX" -std=c++17 -fPIC -Wall -Wextra \
	-I"$PROJECT_DIR/Sources" \
	-I"$PROJECT_DIR/Sources/Widgets" \
	-I"$BUILD_DIR" \
	-I"$STAGE/usr/include" \
	"${qt_cflags[@]}" \
	"$SCRIPT_DIR/test_library_workspace.cpp" \
	"$PROJECT_DIR/Sources/Widgets/LibraryWorkspace.cpp" \
	"$BUILD_DIR/moc_LibraryWorkspace.cpp" \
	"${qt_libs[@]}" \
	-o "$BUILD_DIR/test_library_workspace"

"$BUILD_DIR/test_library_workspace"
