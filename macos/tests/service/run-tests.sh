#!/bin/bash
# Copyright 2026, PSVR2-DriverKit contributors
# SPDX-License-Identifier: BSL-1.0
#
# monado-service on the Mac (WP-26), in about three minutes. SIMULATED: the real PS VR2 driver with the fake USB headset, drawn
# off-screen; the apps are programs of their own and get everything from the service. No USB device is used and no window opens.
#
#   macos/tests/service/run-tests.sh [pictures] [late] [life] [speed]     all of them if none is named
#
#   pictures  known colours in each eye with Metal, a wrong one noticed; hello_xr with Vulkan and Metal gives the same picture
#             as without the service
#   late      a headset plugged in after the start is found by the app that asks for it (KI-25)
#   life      apps one after another, two at once, one that is killed, 100 of them started and ended, 100 sessions in one, no headset, and a service that is killed: macOS starts
#             it again when the next app comes; a second service is refused; it stops when told to
#   speed     display turns missed at 89.91 Hz, with the service and without, three rounds in turn
#
# Needs build-macos-service (macos/service.sh says how) and build-macos-metal, and hello_xr from macos/tools/build-hello-xr.sh.
# It uses the one service this user can have, so it doesn't start while that runs. Results: build/ beside this file.
# Exit code: 0 all passed, 1 something failed, 2 it couldn't start.
set -uo pipefail
here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
root=$(cd "$here/../../.." && pwd)
main=$(cd "$(git -C "$root" rev-parse --path-format=absolute --git-common-dir)/.." && pwd)
hello="$(dirname "$main")/openxr-sdk-source/build/src/tests/hello_xr/hello_xr"
out="$here/build" fake="$root/macos/tests/fake_headset" metal="$root/macos/tests/metal_client"
with="$root/build-macos-service" without="$root/build-macos-metal"
lib=src/xrt/targets/openxr/libopenxr_monado.dylib
service="$root/macos/service.sh"
parts=${*:-pictures late life speed}
# Only the builds the parts asked for: late and life need the service's; pictures and speed both of them.
missing=""
[ -f "$with/$lib" ] || missing="$missing build-macos-service"
if [[ " $parts " == *" pictures "* || " $parts " == *" speed "* ]]; then [ -f "$without/$lib" ] || missing="$missing build-macos-metal"; fi
[ -x "$hello" ] || missing="$missing hello_xr"
[ -z "$missing" ] || { echo "missing:${missing# }; see the top of macos/service.sh and macos/tools/build-hello-xr.sh" >&2; exit 2; }
[ "$(bash "$service" status)" = "not started" ] || { echo "a service is running; stop it first: macos/service.sh stop" >&2; exit 2; }

# The service can't read Documents, and what it writes has to be outside too.
box=$(mktemp -d "$(getconf DARWIN_USER_TEMP_DIR)psvr2-service-test.XXXXXX")
trap 'bash "$service" stop > /dev/null; rm -rf "$box"' EXIT
mkdir -p "$out"
bash "$fake/run-tests.sh" --list > /dev/null || { echo "the fake headset couldn't be built" >&2; exit 2; }
cp -R "$fake/build/lib" "$box/lib"
clang -std=gnu11 -O2 -fobjc-arc -isystem "$root/monado/src/external/openxr_includes" "$metal/metal_picture.m" -o "$out/metal_picture" \
	-framework Metal -framework Foundation && clang -std=gnu11 -O2 "$metal/compare.c" -o "$out/compare" || exit 2

failed=0
ok() { echo "ok: $*"; }
fail() { echo "FAIL: $*"; failed=1; }

headset() { # NAME: the settings of the driver, wherever it runs
	mkdir -p "$box/$1/home"
	echo "HOME=$box/$1/home XDG_CONFIG_HOME=$box/$1/home DYLD_LIBRARY_PATH=$box/lib PSVR2_FAKE_HEADSET_TEST=1" \
		"PSVR2_FAKE_HEADSET_LOG=$box/$1/usb.log XRT_COMPOSITOR_FORCE_DEBUG_IMAGE=1 XRT_MACOS_PICTURE_DIR=$box/$1"
}
start() { # NAME [VARIABLE=VALUE ...]
	local name=$1
	shift
	bash "$service" start --build-dir "$with" $(headset "$name") "$@" > "$box/$name/start.log" || { cat "$box/$name/start.log"; fail "the service didn't start"; return 1; }
}
finish() { # NAME: stop the service and keep what it left
	bash "$service" stop > /dev/null || fail "$1: the service didn't stop"
	cp "$HOME/Library/Logs/PSVR2-DriverKit/monado-service.log" "$box/$1/service.log"
	grep -q "FAKESERIAL00001" "$box/$1/service.log" || fail "$1: the service didn't use the fake headset"
	rm -rf "${out:?}/$1"
	cp -R "$box/$1" "$out/$1"
}
app() { # an app of the service, with nothing of the caller's environment and nothing of the headset
	env -i PATH=/usr/bin:/bin HOME="$box" XR_RUNTIME_JSON="$with/openxr_monado-dev.json" "$@"
}
runs() { [[ "$(bash "$service" status)" == running* ]]; }

if [[ " $parts " == *" pictures "* ]]; then
	echo "== known colours in each eye, drawn by another process"
	for spec in "two two 71" "array array 71" "depth depth 71" "quad quad 71" "wrong-swapped two 71 swapped"; do
		read -r -a words <<< "$spec"
		name=${words[0]}
		start "$name" XRT_MACOS_FLAT=1 XRT_MACOS_PICTURE_AT=120 || continue
		# The app only looks there for the finished picture, to know when to end.
		app XRT_MACOS_PICTURE_DIR="$box/$name" "$out/metal_picture" "$with/$lib" "${words[@]:1}" > "$box/$name/app.log" 2>&1 || fail "$name: the app ended with an error"
		finish "$name"
		"$out/compare" colours "$out/$name/picture.rgba" > "$out/$name/compare.log" 2>&1
		code=$?
		worst=$(sed -n 's/.*off by \([0-9]*\).*/\1/p' "$out/$name/compare.log" | sort -n | tail -1)
		case "$name:$code" in
		wrong-*:1) ok "$name is noticed (off by $worst of 255)" ;;
		wrong-*) fail "$name was not noticed" ;;
		*:0) ok "$name, off by $worst of 255 at most" ;;
		*) fail "$name"; cat "$out/$name/compare.log" ;;
		esac
	done

	echo "== hello_xr: the same picture with the service as without"
	# The fake head moves for 11 s, then stays still. Nothing here measures time, so all without the service run beside it.
	still="PSVR2_FAKE_HEADSET=loop=0 XRT_MACOS_PICTURE_AT=1200"
	for g in Vulkan2 Metal; do
		(sleep 17; echo q) | env -i PATH=/usr/bin:/bin $(headset "without-$g") $still \
			XR_RUNTIME_JSON="$without/openxr_monado-dev.json" "$hello" -g $g > "$box/without-$g/app.log" 2>&1 &
		alone=$!
		if start "hello-$g" $still; then
			(sleep 17; echo q) | app "$hello" -g $g > "$box/hello-$g/app.log" 2>&1 || fail "hello_xr -g $g"
			finish "hello-$g"
		fi
		wait $alone || fail "hello_xr -g $g without the service"
		"$out/compare" same "$out/hello-$g/picture.rgba" "$box/without-$g/picture.rgba" && ok "$g" || fail "$g: the pictures differ"
	done
fi

if [[ " $parts " == *" late "* ]]; then
	echo "== a headset plugged in after the start is found (KI-25)"
	# The service starts with none on the bus: it waits instead of taking the simulated one. The fake appears 6 s in;
	# the app below asks from 8 s on, so it is there by the time the app asks.
	if start late PSVR2_FAKE_HEADSET=appear_at=6000; then
		sleep 8
		(sleep 8; echo q) | app "$hello" -g Vulkan2 > "$box/late/app.log" 2>&1 || fail "the app didn't run"
		grep -q "Simulated HMD" "$box/late/app.log" && fail "the app got the simulated headset"
		grep -q "PS VR2 HMD" "$box/late/app.log" && ok "the app that asked got the headset that was plugged in later" ||
			fail "the app did not get the headset; its log ends: $(tail -1 "$box/late/app.log")"
		finish late
		grep -q "Using builder psvr2" "$out/late/service.log" && ok "the service built its system on the real driver" || fail "the service did not use the real driver"
		runs && fail "it still runs" || ok "stopped"
	fi
fi

if [[ " $parts " == *" life "* ]] && start life PSVR2_LOG=info; then
	echo "== the life of the service"
	pid() { bash "$service" status | sed -n 's/running, pid //p'; }
	first=$(pid)
	one() { (sleep "$1"; echo q) | app "$hello" -g "$2" > "$box/life/app-$3.log" 2>&1; }
	one 3 Vulkan2 1 && one 3 Metal 2 && [ "$(pid)" = "$first" ] && ok "two apps one after another, same service" || fail "two apps one after another"

	one 6 Vulkan2 3 & a=$!
	one 6 Metal 4 & b=$!
	wait $a && wait $b && [ "$(pid)" = "$first" ] && ok "two apps at once" || fail "two apps at once"

	mkfifo "$box/life/stdin"
	exec 7<> "$box/life/stdin"
	app "$hello" -g Vulkan2 < "$box/life/stdin" > "$box/life/app-5.log" 2>&1 & victim=$!
	sleep 3
	kill -9 $victim
	wait $victim 2> /dev/null
	sleep 1
	one 3 Vulkan2 6 && [ "$(pid)" = "$first" ] && ok "an app that is killed: the next one works, same service" || fail "after an app was killed"

	starts=0
	for _ in $(seq 100); do
		app "$out/metal_picture" "$with/$lib" sessions 1 > "$box/life/start.log" 2>&1 || break
		starts=$((starts + 1))
	done
	[ $starts = 100 ] && [ "$(pid)" = "$first" ] && ok "100 apps started and ended one after another" || fail "app $((starts + 1)) of 100 failed"

	before=$(footprint -p "$first" 2> /dev/null | sed -n 's/.*Footprint: \([0-9.]* [KMG]B\).*/\1/p' | head -1)
	app "$out/metal_picture" "$with/$lib" sessions 100 > "$box/life/sessions.log" 2>&1 && [ "$(pid)" = "$first" ] || fail "100 sessions"
	after=$(footprint -p "$first" 2> /dev/null | sed -n 's/.*Footprint: \([0-9.]* [KMG]B\).*/\1/p' | head -1)
	ok "100 sessions; the service's memory went from $before to $after"

	second=$(env -i PATH=/usr/bin:/bin $(headset second) XRT_NO_STDIN=1 "$with/src/xrt/targets/service/monado-service" 2>&1)
	[ $? != 0 ] && [[ "$second" == *"another service is running"* ]] && [ "$(pid)" = "$first" ] && ok "a second service is refused" || fail "a second service"

	kill -9 "$first"
	sleep 1
	one 4 Metal 7 && [ -n "$(pid)" ] && [ "$(pid)" != "$first" ] && ok "a service that was killed is started again by the next app" ||
		{ fail "the service wasn't started again"; tail -5 "$box/life/app-7.log"; }

	finish life
	runs && fail "it still runs" || ok "stopped"
	grep -q "USB shutdown: every interface released" "$out/life/service.log" && ok "the headset was shut down in order" || fail "the headset wasn't shut down in order"
	app "$hello" -g Vulkan2 < /dev/null > "$out/life/app-8.log" 2>&1 && fail "an app ran without a service" ||
		{ grep -q "Please make sure that the service process is running" "$out/life/app-8.log" && ok "an app without a service is told so"; }
fi

if [[ " $parts " == *" life "* ]] && start absent PSVR2_FAKE_HEADSET=absent=1; then
	echo "== no headset"
	app "$hello" -g Vulkan2 < /dev/null > "$box/absent/app.log" 2>&1
	code=$?
	runs && ok "the service stays; the app ended with $code: $(grep -oE 'XR_ERROR_[A-Z_]+' "$box/absent/app.log" | tail -1)" || fail "the service is gone without a headset"
	bash "$service" stop > /dev/null
	cp "$HOME/Library/Logs/PSVR2-DriverKit/monado-service.log" "$box/absent/service.log"
	rm -rf "${out:?}/absent"
	cp -R "$box/absent" "$out/absent"
fi

if [[ " $parts " == *" speed "* ]]; then
	echo "== speed at 89.91 Hz (nothing else should run now)"
	for round in 1 2 3; do
		name="speed-without-$round"
		(sleep 9; echo q) | env -i PATH=/usr/bin:/bin $(headset "$name") PSVR2_REFRESH_HZ=89.91 XRT_COMPOSITOR_FRAME_LOG="$box/$name/frames.csv" \
			XR_RUNTIME_JSON="$without/openxr_monado-dev.json" "$hello" -g Vulkan2 > "$box/$name/app.log" 2>&1 || fail "$name"
		rm -rf "${out:?}/$name"
		cp -R "$box/$name" "$out/$name"
		name="speed-with-$round"
		start "$name" PSVR2_REFRESH_HZ=89.91 "XRT_COMPOSITOR_FRAME_LOG=$box/$name/frames.csv" || continue
		(sleep 9; echo q) | app "$hello" -g Vulkan2 > "$box/$name/app.log" 2>&1 || fail "$name"
		finish "$name"
	done
	for way in without with; do
		for round in 1 2 3; do
			echo "$way the service, round $round:"
			python3 -I "$root/macos/tests/vr_picture/speed.py" 89.91 "$out/speed-$way-$round/frames.csv" "$out/speed-$way-$round/gpu.csv" ||
				{ [ $way = without ] || fail "too many turns missed"; }
		done
	done
fi

[ $failed = 0 ] && echo "all passed (simulated)" || echo "FAILED"
exit $failed
