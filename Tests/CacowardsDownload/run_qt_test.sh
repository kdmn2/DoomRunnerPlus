#!/usr/bin/env bash
# Build and run the QtCore-only CacowardsStaging unit test.
# Exits 77 (automake "skip") when Qt5/Qt6 Core is not available.

set -euo pipefail

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_DIR="$(cd -- "$SCRIPT_DIR/../.." && pwd)"
CXX="${CXX:-g++}"
OUT="${TMPDIR:-/tmp}/doomrunnerplus-cacowards-download-test.$$"

cleanup() {
	rm -f -- "$OUT"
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
		"$SCRIPT_DIR/test_download.cpp" \
		"${qt_libs[@]}" \
		-o "$OUT"
	"$OUT"
	exit 0
done

echo "Qt5/Qt6 Core development files not found; skipping Qt download test" >&2
exit 77