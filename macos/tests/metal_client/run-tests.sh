#!/bin/bash
# Copyright 2026, PSVR2-DriverKit contributors
# SPDX-License-Identifier: BSL-1.0
#
# The Metal tests (WP-16 and WP-17), in about a minute. SIMULATED: the real PS VR2 driver with the fake USB headset,
# drawn off-screen. No USB device is used, not even when a headset is plugged in. README.md lists the checks.
#
#   macos/tests/metal_client/run-tests.sh [--hello-xr PATH] [BUILD_DIR]
#
# Needs a Monado build with -DXRT_MACOS_METAL_HANDLES=ON (default: <repo>/build-macos-metal; it is not built here) and
# hello_xr from macos/tools/build-hello-xr.sh. Logs and pictures go to build/ beside this file.
# Exit code: 0 all checks passed, 1 a check failed, 2 it couldn't be built or run.
set -uo pipefail
here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
root=$(cd "$here/../../.." && pwd)
main=$(cd "$(git -C "$root" rev-parse --path-format=absolute --git-common-dir)/.." && pwd)
out="$here/build"
fake="$root/macos/tests/fake_headset"
brew=${HOMEBREW_PREFIX:-/opt/homebrew}
export PATH="$brew/bin:$PATH"
[ "$(uname -s)" = Darwin ] || { echo "this test is for macOS" >&2; exit 2; }

hello="$(dirname "$main")/openxr-sdk-source/build/src/tests/hello_xr/hello_xr"
if [ "${1:-}" = --hello-xr ]; then
	[ $# -ge 2 ] || { echo "--hello-xr needs a value" >&2; exit 2; }
	hello=$2
	shift 2
fi
build_dir=$(cd "${1:-$root/build-macos-metal}" && pwd) || exit 2
runtime="$build_dir/src/xrt/targets/openxr/libopenxr_monado.dylib"
if [ ! -f "$runtime" ] || [ ! -x "$hello" ]; then
	echo "no runtime at $runtime (build with -DXRT_MACOS_METAL_HANDLES=ON first, macos/build-macos.sh)" >&2
	echo "or no hello_xr at $hello (macos/tools/build-hello-xr.sh)" >&2
	exit 2
fi

mkdir -p "$out"
flags=(-std=gnu11 -O2 -g -Wall -Wextra -Werror -arch arm64)
for app in metal_client metal_picture; do
	clang "${flags[@]}" -fobjc-arc -isystem "$root/monado/src/external/openxr_includes" "$here/$app.m" -o "$out/$app" \
		-framework Metal -framework Foundation || { echo "$app does not build" >&2; exit 2; }
done
clang "${flags[@]}" "$here/compare.c" -o "$out/compare" || { echo "compare does not build" >&2; exit 2; }
bash "$fake/run-tests.sh" --list > /dev/null || { echo "the fake headset couldn't be built" >&2; exit 2; }

failed=0
fail() { echo "FAIL: $*"; failed=1; }

# run NAME [VARIABLE=VALUE ...] -- COMMAND: with the fake headset and nothing of the caller's environment
run() {
	local dir="$out/$1"
	local vars=()
	shift
	while [ "$1" != -- ]; do
		vars+=("$1")
		shift
	done
	shift
	mkdir -p "$dir/home"
	rm -f "$dir/picture.rgba" "$dir/picture.png"
	env -i PATH=/usr/bin:/bin HOME="$dir/home" XDG_CONFIG_HOME="$dir/home" DYLD_LIBRARY_PATH="$fake/build/lib" \
		PSVR2_FAKE_HEADSET_TEST=1 PSVR2_FAKE_HEADSET_LOG="$dir/usb.log" XRT_COMPOSITOR_FORCE_DEBUG_IMAGE=1 \
		XR_RUNTIME_JSON="$build_dir/openxr_monado-dev.json" XRT_MACOS_PICTURE_DIR="$dir" ${vars[@]+"${vars[@]}"} \
		"$@" > "$dir/app.log" 2>&1
}
echo "== sign-in"
# The null compositor keeps this one headless (the environment the fake headset's fake_app
# uses): no window, no picture - the checks live in the OpenXR layer.
run sign-in XRT_COMPOSITOR_NULL=1 -- "$out/metal_client" "$runtime"
code=$?
grep -E "^(ok|FAIL|metal_client)" "$out/sign-in/app.log"
[ $code = 0 ] || fail "sign-in ended with $code, see $out/sign-in/app.log"

picture() {
	local name=$1
	shift
	run "$name" XRT_MACOS_FLAT=1 XRT_MACOS_PICTURE_AT=120 -- "$out/metal_picture" "$runtime" "$@"
}

echo "== known colours in each eye: right with any way to draw and any format, and wrong when drawn wrong on purpose"
# Nothing here measures time, so three run together; more don't fit well into 8 GB.
names=()
batch() {
	local pids=() spec pid
	for spec in "$@"; do
		read -r -a words <<< "$spec"
		names+=("${words[0]}")
		picture "${words[@]}" &
		pids+=($!)
	done
	for pid in "${pids[@]}"; do
		wait "$pid" || fail "metal_picture ended with an error"
	done
}
batch "two two 71" "array array 71" "depth depth 71"
batch "quad quad 71" "two-70 two 70" "two-80 two 80"
batch "array-81 array 81" "array-115 array 115" "wrong-swapped two 71 swapped"
batch "wrong-flipped two 71 flipped" "wrong-array-swapped array 71 swapped"
for name in "${names[@]}"; do
	grep -h "^FAIL" "$out/$name/app.log"
	"$out/compare" colours "$out/$name/picture.rgba" > "$out/$name/compare.log" 2>&1
	code=$?
	worst=$(sed -n 's/.*off by \([0-9]*\).*/\1/p' "$out/$name/compare.log" | sort -n | tail -1)
	case "$name:$code" in
	wrong-*:1) echo "ok: $name is noticed (off by $worst of 255)" ;;
	wrong-*) fail "$name was not noticed" ;;
	*:0) echo "ok: $name, off by $worst of 255 at most" ;;
	*) fail "$name"; cat "$out/$name/compare.log" ;;
	esac
done

echo "== 100 sessions one after another"
run sessions -- "$out/metal_picture" "$runtime" sessions 100 || fail "sessions"
grep -E "^(after session|at the end|FAIL)" "$out/sessions/app.log"
run wrong-keep -- "$out/metal_picture" "$runtime" sessions 3 keep && fail "a texture kept on purpose was not noticed"
grep -q "1 textures left behind (one kept on purpose)" "$out/wrong-keep/app.log" &&
	echo "ok: a texture kept on purpose is noticed" || fail "the texture kept on purpose, see $out/wrong-keep/app.log"

echo "== hello_xr: the Metal picture is the Vulkan one"
# The fake head moves for 11 s, then stays still.
hello() {
	(sleep 17; echo q) | run "hello-$1" PSVR2_FAKE_HEADSET=loop=0 XRT_MACOS_PICTURE_AT=1200 -- "$hello" -g "$1"
}
hello Metal & one=$!
hello Vulkan2 & two=$!
wait $one || fail "hello_xr -g Metal, see $out/hello-Metal/app.log"
wait $two || fail "hello_xr -g Vulkan2, see $out/hello-Vulkan2/app.log"
for g in Metal Vulkan2; do
	grep -q "head: PS VR2 HMD (FAKESERIAL00001)" "$out/hello-$g/app.log" || fail "hello_xr -g $g didn't use the PS VR2 driver"
done
"$out/compare" same "$out/hello-Metal/picture.rgba" "$out/hello-Vulkan2/picture.rgba" || fail "the pictures differ"
"$out/compare" same "$out/hello-Metal/picture.rgba" "$out/two/picture.rgba" > /dev/null &&
	fail "two different pictures were called the same" || echo "ok: another picture is noticed"

[ $failed = 0 ] && echo "metal_client: PASS (simulated)" || echo "metal_client: FAIL"
exit $failed
