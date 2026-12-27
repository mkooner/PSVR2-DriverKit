#!/bin/bash
# Copyright 2026, PSVR2-DriverKit contributors
# SPDX-License-Identifier: BSL-1.0
#
# The WP-16 Metal sign-in test (macos/tests/metal_client), in a few seconds. SIMULATED: the
# simulated headset (the default with no PS VR2 on USB), no picture, nothing drawn, nothing
# sent to any device.
#
#   macos/tests/metal_client/run-tests.sh [BUILD_DIR]
#
# Needs a Monado build with -DXRT_MACOS_METAL_HANDLES=ON (default: <repo>/build-macos-metal;
# it is not built here). The log goes to build/run.log beside this file.
# Exit code: 0 all checks passed, 1 a check failed, 2 it couldn't be built or run.
set -uo pipefail
here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
root=$(cd "$here/../../.." && pwd)
out="$here/build"
brew=${HOMEBREW_PREFIX:-/opt/homebrew}
export PATH="$brew/bin:$PATH"
[ "$(uname -s)" = Darwin ] || { echo "this test is for macOS" >&2; exit 2; }

build_dir=${1:-$root/build-macos-metal}
runtime="$build_dir/src/xrt/targets/openxr/libopenxr_monado.dylib"
if [ ! -f "$runtime" ]; then
	echo "no runtime at $runtime; build with -DXRT_MACOS_METAL_HANDLES=ON first (macos/build-macos.sh)" >&2
	exit 2
fi

mkdir -p "$out"
xr="$root/monado/src/external/openxr_includes"
if ! clang -std=gnu11 -O1 -g -Wall -Wextra -Werror -arch arm64 -fobjc-arc \
	-isystem "$xr" "$here/metal_client.m" -o "$out/metal_client" \
	-framework Metal -framework Foundation; then
	echo "the test does not build" >&2
	exit 2
fi

# The null compositor keeps the run headless (the environment the fake headset's fake_app
# uses): no window, no Vulkan device, and every WP-16 check still runs - the checks live
# in the OpenXR layer, and the session's native compositor is created over the null one.
XRT_COMPOSITOR_NULL=1 "$out/metal_client" "$runtime" >"$out/run.log" 2>&1
code=$?
cat "$out/run.log"
case $code in
0) echo "metal_client: PASS"; exit 0 ;;
1) echo "metal_client: FAIL"; exit 1 ;;
*) echo "metal_client: could not run (exit $code)" >&2; exit 2 ;;
esac