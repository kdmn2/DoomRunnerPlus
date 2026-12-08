#!/usr/bin/env bash
# Build and run the QtCore-only GameSession unit test.
# Exits 77 (automake "skip") when Qt5/Qt6 Core is not available.
#
# GameSession.hpp is Qt 5.15-compatible; prefer the staged Qt6 toolchain and
# fall back to Qt5 when only that is installed.

set -euo pipefail

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_DIR="$(cd -- "$SCRIPT_DIR/../.." && pwd)"
CXX="${CXX:-g++}"

# Prefer the staged Qt6 host installation used by the build environment.
QT_PKGCONFIG_DIR="${QT_PKGCONFIG_DIR:-/tmp/opencode/qt6-host/usr/lib/x86_64-linux-gnu/pkgconfig}"
if [[ -d "$QT_PKGCONFIG_DIR" ]]; then
	export PKG_CONFIG_PATH="$QT_PKGCONFIG_DIR${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
	QT_LIB_DIR="$(dirname -- "$QT_PKGCONFIG_DIR")"
	export LD_LIBRARY_PATH="$QT_LIB_DIR${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
fi

TMP_BASE="${TMPDIR:-/var/tmp/drp-qt6-build}"
mkdir -p -- "$TMP_BASE"
BUILD_DIR="$(mktemp -d -- "$TMP_BASE/doomrunnerplus-gamesession-test.XXXXXX")"

cleanup() {
	rm -rf -- "$BUILD_DIR"
}
trap cleanup EXIT

# The raw-byte fixtures emit UTF-8 and the supervisor deliberately decodes with
# QString::fromLocal8Bit (for native diagnostics), so the suite assumes a UTF-8
# locale. Pin C.UTF-8 only when the environment is not already UTF-8.
case "${LC_ALL:-${LC_CTYPE:-${LANG:-}}}" in
	*UTF-8*|*utf8*|*UTF8*) ;;
	*)
		utf8_locale="$(locale -a 2>/dev/null | grep -iE '^C\.utf-?8$' | head -n 1 || true)"
		if [[ -n "$utf8_locale" ]]; then
			export LC_ALL="$utf8_locale"
		fi
		;;
esac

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
		"${qt_cflags[@]}" \
		"$SCRIPT_DIR/test_game_session.cpp" \
		"${qt_libs[@]}" \
		-o "$BUILD_DIR/test_game_session"
	"$BUILD_DIR/test_game_session"
	exit 0
done

echo "Qt5/Qt6 Core development files not found; skipping GameSession test" >&2
exit 77
