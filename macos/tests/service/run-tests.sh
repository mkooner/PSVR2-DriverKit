#!/bin/bash
# Copyright 2026, PSVR2-DriverKit contributors
# SPDX-License-Identifier: BSL-1.0
#
# monado-service on the Mac (WP-26), in about three minutes. SIMULATED: the real PS VR2 driver with the fake USB headset, drawn
# off-screen; the apps are programs of their own and get everything from the service. No USB device is used and no window opens.
#
#   macos/tests/service/run-tests.sh [pictures] [late] [controllers] [life] [version] [sky] [models] [speed]     all of them if none is named
#
#   pictures  known colours in each eye with Metal, a wrong one noticed; hello_xr with Vulkan and Metal gives the same picture
#             as without the service
#   late      a headset plugged in after the start is found by the app that asks for it (KI-25)
#   controllers  pretend Sense controllers that are turned on 10 s after the headset: an app gets both, in the right place
#   version   a driver of another build is refused
#   life      apps one after another, two at once, one that is killed, 100 of them started and ended, 100 sessions in one, no headset, and a service that is killed: macOS starts
#             it again when the next app comes; a second service is refused; it stops when told to
#   sky       the sky with no app, off-screen (WP-27): each of the four skies and none as a saved picture; an app takes
#             the sky's place and the sky comes back; the sky's cost at both picture sizes
#   models    the controllers and the hands over the sky (WP-29), with pretend ones (XRT_MACOS_TEST_HANDS): there in each eye,
#             moving, controllers giving way to hands, gone in an app, over the room's place and when turned off; the program ends
#             with the service, also when that is killed; their cost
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
parts=${*:-pictures late controllers life version sky models speed}
# Only the builds the parts asked for: late, life and sky need the service's; pictures and speed both of them.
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
		"XRT_COMPOSITOR_SCALE_PERCENTAGE=100 PSVR2_FAKE_HEADSET_LOG=$box/$1/usb.log XRT_COMPOSITOR_FORCE_DEBUG_IMAGE=1 XRT_MACOS_PICTURE_DIR=$box/$1"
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

if [[ " $parts " == *" controllers "* ]] && start controllers XRT_LOG=info PSVR2_FAKE_SENSE=lr PSVR2_FAKE_SENSE_LOG="$box/controllers/sense.log"; then
	echo "== controllers that are turned on after the start"
	app FAKE_APP_HANDS="$box/controllers/hands.log" "$fake/build/fake_app" "$with/$lib" 45 > "$box/controllers/app.log" 2>&1 || fail "the app didn't run"
	finish controllers
	said=$(bash "$fake/run-tests.sh" --check-hands "$out/controllers/hands.log" "$out/controllers/usb.log") && ok "$said" || fail "$said"
	grep -q "output [1-9]" "$out/controllers/sense.log" && fail "a vibration before they were there" || true
fi

if [[ " $parts " == *" life "* ]] && start life PSVR2_LOG=info; then
	echo "== the life of the service"
	pid() { bash "$service" status | sed -n 's/^running, pid \([0-9]*\).*/\1/p'; }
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

if [[ " $parts " == *" version "* ]] && start version; then
	echo "== a driver of another build"
	mine=$("$root/macos/tools/driver-version.sh")
	# The same driver with another version of the same length written into it.
	LC_ALL=C perl -pe "s/\\Q$mine\\E/'0' x length(\"$mine\")/ge" "$with/$lib" > "$box/version/other.dylib"
	codesign --force --sign - "$box/version/other.dylib" 2> /dev/null
	LC_ALL=C grep -qaF "$mine" "$with/$lib" && ok "the driver has its version, $mine" || fail "the driver isn't of $mine: build it again"
	app "$out/metal_picture" "$with/$lib" sessions 1 > "$box/version/same.log" 2>&1 && ok "the service takes a driver of its own build" || fail "its own build"
	app "$out/metal_picture" "$box/version/other.dylib" sessions 1 > "$box/version/other.log" 2>&1 && fail "another build was taken" ||
		{ grep -q "does not match service version $mine" "$box/version/other.log" && ok "another build is refused, and told why" || fail "another build: no message"; }
	finish version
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

if [[ " $parts " == *" sky "* ]]; then
	echo "== the sky with no app, off-screen (WP-27)"
	# WP-27: the service has the passthrough by default and takes the button without WayVR, so with no app running
	# it draws the sky itself. The picture it saves (XRT_MACOS_PICTURE_AT) is the sky. loop=0: the head moves once
	# and rests, so two runs' pictures are the same sky. XRT_LOG=info: the passthrough's lines are in the log, read
	# after the stop, when it is complete.
	pic_id() { # PICTURE: the mean of its RGB (0-255, every 4th pixel) and a fingerprint of those pixels
		python3 - "$1" <<'EOF'
import sys, hashlib
data = open(sys.argv[1], "rb").read()
samp = bytearray()
tot = cnt = 0
for p in range(0, len(data) // 4, 4):
	r, g, b = data[4 * p], data[4 * p + 1], data[4 * p + 2]
	samp += bytes((r, g, b))
	tot += r + g + b
	cnt += 3
print("%d %s" % (tot // cnt, hashlib.md5(samp).hexdigest()))
EOF
	}
	wait_pic() { # NAME: the picture the service saved, or fail and let the caller stop the service
		local name=$1 waited=0
		while [ ! -f "$box/$name/picture.rgba" ] && [ $waited -lt 45 ]; do sleep 1; waited=$((waited + 1)); done
		if [ ! -f "$box/$name/picture.rgba" ]; then
			fail "$name: no picture after 45 s"
			bash "$service" stop > /dev/null
			return 1
		fi
	}
	no_room_mode() { # NAME: no camera mode went out but the start's 0xa and the stop's off (rule 5)
		local bad
		bad=$(grep "report=0b" "$out/$1/usb.log" | sed 's/.*data=\([^ ]*\).*/\1/' | sort -u \
			| grep -v -e '^010000000a000000$' -e '^0100000000000000$') || true
		[ -z "$bad" ] || fail "$1: a camera mode that is not the start's 0xa nor the stop's off: $bad"
	}
	: >"$box/sky-ids"
	for sky in lake ridgeline clouds giant none; do
		name="sky-$sky"
		start "$name" XRT_LOG=info PSVR2_FAKE_HEADSET=loop=0 "PSVR2_SKYBOX=$sky" XRT_MACOS_PICTURE_AT=1350 || continue
		wait_pic "$name" || continue
		finish "$name"
		grep -q "Passthrough: ready" "$out/$name/service.log" || fail "$name: the passthrough source was not set up"
		grep -q "Doing warm start, 0 active app session" "$out/$name/service.log" || fail "$name: no session with no app"
		case $sky in
		none) grep -q "Passthrough: no sky" "$out/$name/service.log" || fail "$name: it didn't say no sky" ;;
		*) grep -q "Passthrough: sky '$sky' (6144x3072)" "$out/$name/service.log" || fail "$name: the sky '$sky' was not made" ;;
		esac
		no_room_mode "$name"
		read -r mean id <<<"$(pic_id "$out/$name/picture.rgba")"
		if [ "$sky" = none ]; then
			[ "$mean" = 0 ] || fail "$name: not black, mean $mean"
		else
			[ "$mean" -gt 5 ] || fail "$name: black or nearly, mean $mean"
		fi
		echo "$sky $id" >>"$box/sky-ids"
	done
	# The four skies are four different pictures, and none is not one of them.
	n_diff=$(grep -v '^none ' "$box/sky-ids" | awk '{print $2}' | sort -u | wc -l | tr -d ' ')
	[ "$n_diff" = 4 ] && ok "the four skies and none: each drawn off-screen with no app (the pictures differ; none is black)" ||
		fail "the four skies are not four different pictures: $n_diff fingerprints"

	echo "== an app takes the sky's place, and the sky comes back"
	# The app runs 12 s; the picture at frame 450 (~6 s in) is while it runs: its picture, not the sky's.
	name=sky-app
	if start "$name" XRT_LOG=info PSVR2_FAKE_HEADSET=loop=0 XRT_MACOS_PICTURE_AT=450; then
		(sleep 12; echo q) | app "$hello" -g Vulkan2 >"$box/$name/app.log" 2>&1 &
		app_pid=$!
		if wait_pic "$name"; then
			wait $app_pid
			runs && ok "the service stays with the app gone" || fail "$name: the service went with the app"
			finish "$name"
			grep -q "PS VR2 HMD" "$box/$name/app.log" || fail "$name: the app didn't get the headset"
			read -r mean _ <<<"$(pic_id "$out/$name/picture.rgba")"
			[ "$mean" -gt 5 ] || fail "$name: the app's picture is black"
			if "$out/compare" same "$out/$name/picture.rgba" "$out/sky-lake/picture.rgba" > /dev/null 2>&1; then
				fail "$name: the app's picture is the sky's"
			else
				ok "the app took the sky's place (its picture is not the sky's)"
			fi
		else
			wait $app_pid
		fi
	fi
	# The app ran and ended; the picture at frame 1350 (~16 s in, the head at rest) is the sky again, the same sky.
	name=sky-back
	if start "$name" XRT_LOG=info PSVR2_FAKE_HEADSET=loop=0 XRT_MACOS_PICTURE_AT=1350; then
		(sleep 6; echo q) | app "$hello" -g Vulkan2 >"$box/$name/app.log" 2>&1 || fail "$name: the app didn't run"
		runs && ok "the service stays with the app gone (it keeps the headset between apps)" || fail "$name: the service went with the app"
		if wait_pic "$name"; then
			finish "$name"
			grep -q "PS VR2 HMD" "$box/$name/app.log" || fail "$name: the app didn't get the headset"
			if "$out/compare" same "$out/$name/picture.rgba" "$out/sky-lake/picture.rgba" > /dev/null 2>&1; then
				ok "the sky comes back, the same sky (within 2 of 255); no picture of the ended app stays"
			else
				fail "$name: the sky did not come back"
			fi
		fi
	fi

	echo "== the sky's cost at both picture sizes (WP-27)"
	for size in 4000x2040 3200x1632; do
		name="sky-cost-$size"
		start "$name" XRT_LOG=info PSVR2_FAKE_HEADSET=loop=0 "PSVR2_MACOS_PANEL_SIZE=$size" \
			XRT_COMPOSITOR_FRAME_LOG="$box/$name/frames.csv" || continue
		sleep 63
		finish "$name"
		echo "$name ($size), the sky with no app for a minute:"
		python3 -I "$root/macos/tests/vr_picture/speed.py" 89.91 "$out/$name/frames.csv" "$out/$name/gpu.csv" ||
			fail "$name: too many turns missed"
	done
fi

if [[ " $parts " == *" models "* ]]; then
	echo "== the controllers and hands over the sky, off-screen (WP-29)"
	drawn() { # PICTURE: for each eye how many pixels aren't black and the box around them, as parts of a thousand
		python3 -I - "$1" <<'EOF'
import sys
W, H, S = 4000, 2040, 4
d = open(sys.argv[1], "rb").read()
out = []
for eye in (0, 1):
	n, x0, y0, x1, y1 = 0, W, H, 0, 0
	for y in range(0, H, S):
		row = d[(y * W + eye * W // 2) * 4 : (y * W + (eye + 1) * W // 2) * 4]
		for x in range(0, W // 2, S):
			if max(row[4 * x : 4 * x + 3]) > 12:
				n += 1
				x0, y0, x1, y1 = min(x0, x), min(y0, y), max(x1, x), max(y1, y)
	out += [n] + ([x0 * 1000 // 2000, y0 * 1000 // H, x1 * 1000 // 2000, y1 * 1000 // H] if n else [0, 0, 0, 0])
print(*out)
EOF
	}
	saved() { # NAME
		local n=0
		while [ ! -f "$box/$1/picture.png" ] && [ $n -lt 45 ]; do sleep 1; n=$((n + 1)); done
		[ -f "$box/$1/picture.png" ] || { fail "$1: no picture after 45 s"; bash "$service" stop > /dev/null; return 1; }
	}
	# The controllers' thin bright edges aren't the same to the pixel in two runs, app or not (measured: 52 pixels off by more
	# than 2 of 255 without an app, 61 after one). Up to 1 pixel in 10000 may be; the controllers themselves are over 100000.
	nearly() { # PICTURE PICTURE
		{ "$out/compare" same "$1" "$2" 2> /dev/null || true; } | # its own answer is for pictures equal to the pixel
			sed -nE 's/.*off by more than 2: ([0-9]+) on an edge, ([0-9]+) elsewhere.*/\1 \2/p' | awk '{ n = 1; bad = $1 + $2 > 816 } END { exit !n || bad }'
	}
	model() { pgrep -f "PSVR2-DriverKit/psvr2-xr-models" > /dev/null; }
	# On black, so that everything in the picture is theirs. They move for 10 s and rest after that, as the head does.
	for spec in "moving controllers 400" "controllers controllers 1500" "hands hands 1500" "turns turns 1900" "off controllers 1500 PSVR2_CONTROLLER_MODELS=0"; do
		read -r what mode at more <<< "$spec"
		name="models-$what"
		start "$name" XRT_LOG=info PSVR2_FAKE_HEADSET=loop=0 PSVR2_SKYBOX=none "XRT_MACOS_TEST_HANDS=$mode" "XRT_MACOS_PICTURE_AT=$at" $more || continue
		saved "$name" || continue
		model && there=1 || there=0
		finish "$name"
		model && fail "$name: the program stays after the service"
		read -r n0 l0 t0 r0 b0 n1 l1 t1 r1 b1 <<< "$(drawn "$out/$name/picture.rgba")"
		echo "$name: $n0 and $n1 points drawn; left eye $l0-$r0 across, $t0-$b0 down; right eye $l1-$r1, $t1-$b1 (thousandths)"
		if [ "$what" = off ]; then
			[ "$n0$n1$there" = 000 ] && ok "turned off: no program, nothing drawn" || fail "$name: something is there"
			continue
		fi
		[ $there = 1 ] && [ "$n0" -gt 500 ] && [ "$n1" -gt 500 ] && ok "$what: there in each eye" || fail "$name: not in both eyes"
		eval "box_$what='$l0 $t0 $r0 $b0'"
	done
	[ "${box_moving:-}" != "${box_controllers:-}" ] && ok "they move" || fail "the controllers don't move"
	for side in left right; do
		grep -q "$side side: the controller" "$out/models-turns/service.log" && grep -q "$side side: the hand" "$out/models-turns/service.log" ||
			fail "the $side side didn't go from controller to hand"
	done
	nearly "$out/models-turns/picture.rgba" "$out/models-hands/picture.rgba" && ok "controllers put down: the hands take their place, the same picture as with hands from the start" ||
		fail "turns: not the picture of the hands"

	echo "== in an app they are gone, after it they are back"
	name=models-app
	if start "$name" XRT_LOG=info PSVR2_FAKE_HEADSET=loop=0 PSVR2_SKYBOX=none XRT_MACOS_TEST_HANDS=controllers XRT_MACOS_PICTURE_AT=2300; then
		sleep 3
		(sleep 8; echo q) | app "$hello" -g Vulkan2 > "$box/$name/app.log" 2>&1 || fail "$name: the app"
		saved "$name" && finish "$name" && nearly "$out/$name/picture.rgba" "$out/models-controllers/picture.rgba" &&
			ok "back after the app, the same picture" || fail "$name: not back after the app"
		grep -q "an app runs: waiting" "$out/$name/service.log" && ok "they wait while the app runs" || fail "$name: they didn't wait"
	fi
	for way in controllers off; do
		name="models-in-app-$way" more=""
		[ $way = controllers ] || more="PSVR2_CONTROLLER_MODELS=0"
		start "$name" XRT_LOG=info PSVR2_FAKE_HEADSET=loop=0 PSVR2_SKYBOX=none XRT_MACOS_TEST_HANDS=controllers XRT_MACOS_PICTURE_AT=1500 $more || continue
		(sleep 20; echo q) | app "$hello" -g Vulkan2 > "$box/$name/app.log" 2>&1 & a=$!
		saved "$name"
		wait $a
		finish "$name"
	done
	"$out/compare" same "$out/models-in-app-controllers/picture.rgba" "$out/models-in-app-off/picture.rgba" > /dev/null && ok "nothing of them in the app's picture" ||
		fail "the app's picture isn't the one without them"

	echo "== the service is killed"
	name=models-killed
	if start "$name" XRT_MACOS_TEST_HANDS=controllers; then
		sleep 3
		model && had=1 || had=0
		first=$(bash "$service" status | sed -n 's/^running, pid \([0-9]*\).*/\1/p')
		kill -9 "$first"
		sleep 3
		[ $had = 1 ] && ! model && ok "the program ends with it" || fail "$name: the program before: $had, and it's still there or never was"
		bash "$service" stop > /dev/null
	fi

	echo "== what they cost: the lake without them and with them, half a minute each, twice"
	# The sky's own turns missed are the sky part's matter (WP-27, still open). Here: they may not add more than 1 in 100.
	missed_without=0 missed_with=0 turns=0
	for round in 1 2; do
		for way in off on; do
			name="models-cost-$way-$round" more="PSVR2_CONTROLLER_MODELS=0"
			[ $way = off ] || more="PSVR2_CONTROLLER_MODELS=1"
			start "$name" XRT_LOG=info PSVR2_FAKE_HEADSET=loop=0 XRT_MACOS_TEST_HANDS=controllers $more XRT_MACOS_PICTURE_AT=1500 XRT_COMPOSITOR_FRAME_LOG="$box/$name/frames.csv" || continue
			sleep 33
			finish "$name"
			line=$(python3 -I "$root/macos/tests/vr_picture/speed.py" 89.91 "$out/$name/frames.csv" "$out/$name/gpu.csv") || true
			echo "controllers $way:$line"
			read -r missed of <<< "$(sed -nE 's/.* ([0-9]+) of ([0-9]+) display turns missed.*/\1 \2/p' <<< "$line")"
			[ -n "${of:-}" ] || { fail "$name: no numbers"; continue; }
			if [ $way = off ]; then missed_without=$((missed_without + missed)); else missed_with=$((missed_with + missed)) turns=$((turns + of)); fi
		done
	done
	[ $turns -gt 4000 ] && [ $((100 * (missed_with - missed_without))) -le $turns ] && ok "turns missed: $missed_without without them, $missed_with with them, of $turns" ||
		fail "they cost display turns: $missed_without without them, $missed_with with them, of $turns"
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
