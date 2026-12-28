#!/bin/bash
# Copyright 2026, PSVR2-DriverKit contributors
# SPDX-License-Identifier: BSL-1.0
#
# The VR picture in 4000x2040, 3200x1632 and 2000x1020, on this Mac without a headset, in about two minutes: hello_xr and the real PS VR2 driver with the
# fake USB headset, drawn off-screen. SIMULATED: it says nothing about a real headset, its lenses, or the display link.
#
#   macos/tests/vr_picture/run-tests.sh [--build-dir DIR] [--hello-xr PATH]
#
#   1. A still scene with and without the lens correction; check_picture.c compares every pixel, for each eye and colour.
#      The two smaller sizes also have to be the 4000x2040 picture scaled down (tolerance: check_picture.c).
#   2. Speed at 60, 89.91 and 119.88 Hz, the smaller sizes at 89.91 Hz, while the head moves; fails if the driver misses more than 1 % of the display's turns.
#      How often the app had no new picture ready is printed but doesn't fail: KI-20 in docs/macos-port/KNOWN_ISSUES.md.
#
# Needs a build with -DXRT_MACOS_METAL_HANDLES=ON (default: build-macos-metal). Results and picture.png: build/ beside this file.
# Exit code: 0 all passed, 1 something failed, 2 it couldn't start.
set -euo pipefail

here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
root=$(cd "$here/../../.." && pwd)
main=$(cd "$(git -C "$root" rev-parse --path-format=absolute --git-common-dir)/.." && pwd)
runtime="$root/build-macos-metal"
hello="$(dirname "$main")/openxr-sdk-source/build/src/tests/hello_xr/hello_xr"
while [ $# -gt 0 ]; do
	[ $# -ge 2 ] || { echo "$1 needs a value" >&2; exit 2; }
	case "$1" in
	--build-dir) runtime=$(cd "$2" && pwd) ;;
	--hello-xr) hello=$2 ;;
	*) echo "unknown option: $1" >&2; exit 2 ;;
	esac
	shift 2
done
[ -x "$hello" ] && [ -f "$runtime/openxr_monado-dev.json" ] || { echo "hello_xr or the runtime is missing" >&2; exit 2; }

out="$here/build"
fake="$root/macos/tests/fake_headset"
mkdir -p "$out"
bash "$fake/run-tests.sh" --list > /dev/null || { echo "the fake headset couldn't be built" >&2; exit 2; }
clang -O2 -Wall -isystem "$root/monado/src/xrt/include" -isystem "$runtime/src/xrt/include" "$here/check_picture.c" \
	"$root/monado/src/xrt/drivers/psvr2/psvr2_distortion.c" -o "$out/check_picture" || exit 2

# run NAME SECONDS [VARIABLE=VALUE ...]: hello_xr with nothing of the caller's environment
run() {
	local dir="$out/$1" seconds=$2 code=0
	shift 2
	rm -rf "$dir"
	mkdir -p "$dir/home"
	(sleep "$seconds"; echo q) | env -i PATH=/usr/bin:/bin HOME="$dir/home" XDG_CONFIG_HOME="$dir/home" \
		DYLD_LIBRARY_PATH="$fake/build/lib" PSVR2_FAKE_HEADSET_TEST=1 PSVR2_FAKE_HEADSET_LOG="$dir/usb.log" \
		XR_RUNTIME_JSON="$runtime/openxr_monado-dev.json" XRT_COMPOSITOR_FORCE_DEBUG_IMAGE=1 \
		XRT_COMPOSITOR_FRAME_LOG="$dir/frames.csv" XRT_MACOS_PICTURE_DIR="$dir" "$@" \
		"$hello" -g Vulkan2 > "$dir/app.log" 2>&1 || code=$?
	[ "$code" = 0 ] && grep -q "head: PS VR2 HMD (FAKESERIAL00001)" "$dir/app.log" ||
		{ echo "FAILED: hello_xr ended with $code or without the PS VR2 driver; see $dir/app.log"; return 1; }
}

failed=0
# The fake head moves for 11 s, then stays still. The two pictures don't measure time, so they can run together.
still=(PSVR2_FAKE_HEADSET=loop=0 XRT_MACOS_PICTURE_AT=1200)
for size in 4000x2040 3200x1632 2000x1020; do
	echo "== $size: lens correction and both eyes"
	run "corrected-$size" 17 "${still[@]}" PSVR2_MACOS_PANEL_SIZE=$size & one=$!
	run "plain-$size" 17 "${still[@]}" PSVR2_MACOS_PANEL_SIZE=$size XRT_MACOS_FLAT=1 & two=$!
	wait $one || failed=1
	wait $two || failed=1
	full=("$out/corrected-4000x2040/picture.rgba")
	[ $size != 4000x2040 ] || full=()
	"$out/check_picture" $size "$out/corrected-$size/picture.rgba" "$out/plain-$size/picture.rgba" ${full[@]+"${full[@]}"} || failed=1
done

echo "== speed, one after another so that they don't slow each other"
speed() {
	echo "$1:"
	run "speed-$1-$2" 11 PSVR2_MACOS_PANEL_SIZE=$1 PSVR2_REFRESH_HZ=$2 &&
		python3 -I "$here/speed.py" $2 "$out/speed-$1-$2/frames.csv" "$out/speed-$1-$2/gpu.csv" || failed=1
}
for hz in 60 89.91 119.88; do speed 4000x2040 $hz; done
for size in 3200x1632 2000x1020; do speed $size 89.91; done
[ $failed = 0 ] && echo "all passed (simulated)" || echo "FAILED"
exit $failed
