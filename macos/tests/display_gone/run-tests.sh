#!/bin/sh
# run-tests.sh — unit tests for the WP-09 gone-display decision.
#
# Compiles test_display_gone.c against
# monado/src/xrt/compositor/main/comp_macos_display.h — the pure gone/not-gone
# decision, which needs only the Command Line Tools and the macOS SDK's
# CoreGraphics headers. No display, no headset, no runtime: the display-gone
# cases that cannot happen on this Mac (nothing to unplug) are covered here
# with synthetic reconfiguration flags.
#
# Exit code: 0 all checks passed, 1 a check failed, 2 the build failed.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../.." && pwd)
mkdir -p "$here/build"

CC=${CC:-}
if [ -z "$CC" ]; then
	if command -v xcrun >/dev/null 2>&1; then
		CC="xcrun --sdk macosx clang"
	else
		CC=cc
	fi
fi

# shellcheck disable=SC2086
$CC -std=c11 -Wall -Wextra -o "$here/build/test_display_gone" \
	-I "$root/monado/src/xrt/compositor" \
	"$here/test_display_gone.c"
"$here/build/test_display_gone"