#!/bin/bash
# Copyright 2026, PSVR2-DriverKit contributors
# SPDX-License-Identifier: BSL-1.0
#
# The Metal tests (WP-16 to WP-18, WP-23), in about three minutes. SIMULATED: the real PS VR2 driver with the fake USB headset,
# drawn off-screen. No USB device is used, not even when a headset is plugged in. README.md lists the checks.
#
#   macos/tests/metal_client/run-tests.sh [--hello-xr PATH] [--frames N] [--speed] [BUILD_DIR]
#
# --frames: how many slow frames are looked at, 1000 if not given. --speed: only compares the speed of Metal with
# XRT_MACOS_METAL_CPU_WAIT=0 ("metal") and 1 ("metal-cpu-wait", the default) and Vulkan, about 6 minutes; nothing else should run beside it.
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
frames=1000 speed=no
while [ $# -gt 0 ]; do
	case "$1" in
	--speed) speed=yes; shift; continue ;;
	--hello-xr | --frames) [ $# -ge 2 ] || { echo "$1 needs a value" >&2; exit 2; } ;;
	-*) echo "unknown option: $1" >&2; exit 2 ;;
	*) break ;;
	esac
	[ "$1" = --frames ] && frames=$2 || hello=$2
	shift 2
done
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
clang "${flags[@]}" -fobjc-arc -isystem "$brew/include" -isystem "$root/monado/src/external/openxr_includes" "$here/speed_app.m" \
	-o "$out/speed_app" -L"$brew/lib" -lvulkan -framework Metal -framework Foundation ||
	{ echo "speed_app does not build" >&2; exit 2; }
clang "${flags[@]}" -I"$root/monado/src/xrt/compositor" -isystem "$root/monado/src/xrt/include" \
	-isystem "$root/monado/src/xrt/auxiliary" -isystem "$build_dir/src/xrt/include" "$here/sync_test.m" \
	"$root/monado/src/xrt/compositor/client/comp_metal_sync_macos.m" -o "$out/sync_test" -framework Metal \
	-framework Foundation || { echo "sync_test does not build" >&2; exit 2; }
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

if [ $speed = yes ]; then
	hz=89.91
	for load in 1 10; do
		for round in 1 2 3; do
			for way in metal metal-cpu-wait vulkan; do
				name="speed-$way-$load-$round" cpu_wait=0
				[ $way = metal-cpu-wait ] && cpu_wait=1
				run "$name" PSVR2_REFRESH_HZ=$hz XRT_MACOS_METAL_CPU_WAIT=$cpu_wait \
					XRT_COMPOSITOR_FRAME_LOG="$out/$name/frames.csv" -- \
					"$out/speed_app" "$runtime" "${way%%-*}" $load 10 || fail "$name, see $out/$name/app.log"
				python3 -I "$root/macos/tests/vr_picture/speed.py" $hz "$out/$name/frames.csv" "$out/$name/gpu.csv" \
					> "$out/$name/turns.log"
			done
		done
	done
	python3 -I "$here/speed_table.py" "$out" || fail "the table"
	exit $failed
fi

echo "== the hand-over alone"
"$out/sync_test" || fail "sync_test"

echo "== sign-in"
# The null compositor keeps this one headless (the environment the fake headset's fake_app
# uses): no window, no picture - the checks live in the OpenXR layer.
run sign-in XRT_COMPOSITOR_NULL=1 -- "$out/metal_client" "$runtime"
code=$?
grep -E "^(ok|FAIL|metal_client)" "$out/sign-in/app.log"
[ $code = 0 ] || fail "sign-in ended with $code, see $out/sign-in/app.log"

checks() {
picture() {
	local name=$1
	shift
	run "$name" $way XRT_MACOS_FLAT=1 XRT_MACOS_PICTURE_AT=120 -- "$out/metal_picture" "$runtime" "$@"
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
run sessions $way -- "$out/metal_picture" "$runtime" sessions 100 || fail "sessions"
grep -E "^(after session|at the end|FAIL)" "$out/sessions/app.log"
run wrong-keep $way -- "$out/metal_picture" "$runtime" sessions 3 keep && fail "a texture kept on purpose was not noticed"
grep -q "1 textures left behind (one kept on purpose)" "$out/wrong-keep/app.log" &&
	echo "ok: a texture kept on purpose is noticed" || fail "the texture kept on purpose, see $out/wrong-keep/app.log"

echo "== hello_xr: the Metal picture is the Vulkan one"
# The fake head moves for 11 s, then stays still.
hello() {
	(sleep 17; echo q) | run "hello-$1" $way PSVR2_FAKE_HEADSET=loop=0 XRT_MACOS_PICTURE_AT=1200 -- "$hello" -g "$1"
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
}

for way in XRT_MACOS_METAL_CPU_WAIT=0 XRT_MACOS_METAL_CPU_WAIT=1; do
	echo "==== $way"
	checks
	said="the driver waits for the GPU"
	[ $way = XRT_MACOS_METAL_CPU_WAIT=1 ] && said="the app's thread waits for the GPU"
	run mode $way XRT_LOG=info -- "$out/metal_picture" "$runtime" sessions 1
	grep -q "Metal: $said" "$out/mode/app.log" && echo "ok: $said" || fail "$way didn't do what it says"
done

run default XRT_LOG=info -- "$out/metal_picture" "$runtime" sessions 1
grep -q "Metal: the app's thread waits for the GPU" "$out/default/app.log" && echo "ok: that is the default" ||
	fail "the default isn't the app's thread waiting"

# The rest is about the way that isn't the default.
echo "== an app that commits its drawing late, and a session that ends while the driver waits"
run late XRT_MACOS_METAL_CPU_WAIT=0 -- "$out/metal_picture" "$runtime" late || fail "late, see $out/late/app.log"
grep -E "^(drawing|the session|at the end|FAIL)" "$out/late/app.log"

echo "== $frames slow frames"
# handover.py also looks for pictures that the app drew in while the driver still read them.
run slow XRT_MACOS_METAL_CPU_WAIT=0 XRT_COMPOSITOR_FRAME_LOG="$out/slow/frames.csv" -- "$out/metal_picture" "$runtime" slow "$frames" 25 ||
	fail "slow, see $out/slow/app.log"
grep -E "^(.* frames in|handed|FAIL)" "$out/slow/app.log"
python3 -I "$here/handover.py" "$out/slow" || fail "the driver used unfinished pictures"
# The default way: nothing of ours to look at in between, so only the driver's log tells.
run slow-default XRT_COMPOSITOR_FRAME_LOG="$out/slow-default/frames.csv" -- "$out/metal_picture" "$runtime" slow 300 100 ||
	fail "slow-default, see $out/slow-default/app.log"
echo "the default way:"
python3 -I "$here/handover.py" "$out/slow-default" || fail "the driver used unfinished pictures, the default way"
run wrong-nowait XRT_MACOS_METAL_CPU_WAIT=0 XRT_COMPOSITOR_FRAME_LOG="$out/wrong-nowait/frames.csv" -- \
	"$out/metal_picture" "$runtime" slow 300 100 nowait && fail "a wait taken out was not noticed"
grep -q "^FAIL: the driver was given unfinished pictures" "$out/wrong-nowait/app.log" &&
	! python3 -I "$here/handover.py" "$out/wrong-nowait" > "$out/wrong-nowait/handover.log" &&
	grep "^handed" "$out/wrong-nowait/app.log" && cat "$out/wrong-nowait/handover.log" &&
	echo "ok: the wait taken out on purpose is noticed, both ways" || fail "the wait taken out, see $out/wrong-nowait"

echo "== the app gets no picture back that the driver still reads (KI-22)"
for way in metal metal-driver-wait vulkan; do
	name="reuse-$way" cpu_wait=1
	[ $way = metal-driver-wait ] && cpu_wait=0
	run "$name" PSVR2_REFRESH_HZ=89.91 XRT_MACOS_METAL_CPU_WAIT=$cpu_wait XRT_COMPOSITOR_FRAME_LOG="$out/$name/frames.csv" -- \
		"$out/speed_app" "$runtime" "${way%%-*}" 1 reuse 20 "$out/$name/reuse.csv" || fail "$name, see $out/$name/app.log"
	printf '%s: ' "$way"
	python3 -I "$here/reuse.py" "$out/$name" || fail "$name"
	grep -E "^(asked|FAIL)" "$out/$name/app.log"
done

[ $failed = 0 ] && echo "metal_client: PASS (simulated)" || echo "metal_client: FAIL"
exit $failed
