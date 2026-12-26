#!/bin/sh
# Builds and runs the tests for mode lists which change at run time against a
# configured and built tree:
#
#   test/run-mode-tests.sh <build directory> [compiler flags]
#
# test_drm_hotplug_modes.c defines the libdrm calls it fakes itself, so it has
# to be linked with the static library.
set -eu
src=$(cd "$(dirname "$0")/.." && pwd)
build=$(cd "$1" && pwd)
shift
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
export PKG_CONFIG_PATH="$build:${PKG_CONFIG_PATH:-}"
lib=$(find "$build" -name 'libdde-wlroots.a' | head -n1)
deps=$(sed -n 's/^Requires.*: *//p' "$(find "$build" -name dde-wlroots.pc | head -n1)" |
	tr ',' '\n' | sed 's/[<>=].*//')
xml=$src/protocol/wlr-output-management-unstable-v1.xml
wayland-scanner client-header "$xml" \
	"$out/wlr-output-management-unstable-v1-client-protocol.h"

rc=0
for name in test_output_management_modes test_drm_hotplug_modes; do
	[ -f "$src/test/$name.c" ] || continue
	# shellcheck disable=SC2046,SC2086
	${CC:-cc} "$@" -std=gnu11 -D_GNU_SOURCE -DWLR_USE_UNSTABLE -Wno-old-style-definition \
		-I"$out" -I"$src/include" $(find "$build" -type d -name include -printf '-I%p ') -I"$build" \
		$(pkg-config --cflags $deps wayland-client) \
		-o "$out/$name" "$src/test/$name.c" "$lib" \
		$(pkg-config --libs $deps wayland-client) -lm
	"$out/$name" || { echo "FAIL $name"; rc=1; }
done
exit $rc
