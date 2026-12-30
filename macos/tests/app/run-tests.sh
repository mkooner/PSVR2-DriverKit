#!/bin/bash
# Copyright 2026, PSVR2-DriverKit contributors
# SPDX-License-Identifier: BSL-1.0
#
# The finished app (macos/package-app.sh) as another Mac would have it. SIMULATED: the fake USB headset, drawn off-screen.
# The zip is unpacked outside the project; Homebrew, the project and its neighbours are closed to all that is started from here.
# monado-service is started by macOS and not by us: what it has loaded is looked at instead.
#
#   macos/tests/app/run-tests.sh ZIP      the zip that package-app.sh made
#
# Opens no window. Exit code: 0 all passed, 1 something failed, 2 it couldn't start.
set -uo pipefail
here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
root=$(cd "$here/../../.." && pwd)
zip=${1:-}
[ -f "$zip" ] || { sed -n '9,11s/^# \{0,1\}//p' "$0"; exit 2; }
zip=$(cd "$(dirname "$zip")" && pwd)/$(basename "$zip")
deps="$root/build-macos-deps" fake="$root/macos/tests/fake_headset" metal="$root/macos/tests/metal_client"
[ "$(bash "$root/macos/service.sh" status)" = "not started" ] || { echo "a service is running; stop it first: macos/service.sh stop" >&2; exit 2; }
box=$(cd "$(mktemp -d "$(getconf DARWIN_USER_TEMP_DIR)psvr2-app-test.XXXXXX")" && pwd -P)
out="$here/build"
mkdir -p "$out"
failed=0 service="$box/PSVR2-DriverKit.app/Contents/Resources/macos/service.sh"
ok() { echo "ok: $*"; }
fail() { echo "FAIL: $*"; failed=1; }
trap '[ ! -f "$service" ] || /bin/bash "$service" stop > /dev/null; rm -rf "$out/logs"; cp -R "$box/logs" "$out/logs" 2> /dev/null; rm -rf "$box"' EXIT

bash "$fake/run-tests.sh" --list > /dev/null || { echo "the fake headset couldn't be built" >&2; exit 2; }
cp -R "$fake/build/lib" "$box/fake"
clang -std=gnu11 -O2 -fobjc-arc -isystem "$root/monado/src/external/openxr_includes" "$metal/metal_picture.m" -o "$box/metal_picture" \
	-framework Metal -framework Foundation && clang -std=gnu11 -O2 "$metal/compare.c" -o "$box/compare" || exit 2
mkdir -p "$box/logs" "$box/home"
ditto -x -k "$zip" "$box" || exit 2
app="$box/PSVR2-DriverKit.app" res="$box/PSVR2-DriverKit.app/Contents/Resources"
cat > "$box/closed.sb" <<EOF
(version 1)
(allow default)
(deny file-read* (subpath "/opt/homebrew") (subpath "/usr/local/lib") (subpath "$(dirname "$root")"))
EOF
cd "$box" || exit 2 # the folder this was started from may be closed
closed() { env -i PATH=/usr/bin:/bin:/usr/sbin:/sbin HOME="$HOME" TMPDIR="$box" USER="$(id -un)" sandbox-exec -f "$box/closed.sb" "$@"; }

# macOS lets no program in a sandbox register a service, so this one isn't in it: outside() looks at what the service loaded.
plain() { env -i PATH=/usr/bin:/bin:/usr/sbin:/sbin HOME="$HOME" TMPDIR="$box" USER="$(id -un)" "$@"; }

echo "== the parts"
closed /bin/ls /opt/homebrew/lib > /dev/null 2>&1 && { echo "Homebrew isn't closed" >&2; exit 2; }
closed /bin/cat "$root/README.md" > /dev/null 2>&1 && { echo "the project isn't closed" >&2; exit 2; }
codesign --verify --deep --strict "$app" && ok "signed, and nothing changed since" || fail "signature"
bad=0 new=0
while IFS= read -r -d '' f; do
	file -b "$f" | grep -q Mach-O || continue
	case $f in */build-pcvr-x86_64/*) arch=x86_64 ;; *) arch=arm64 ;; esac # Windows games run as Intel programs
	[ "$(lipo -archs "$f")" = "$arch" ] || { echo "$f: $(lipo -archs "$f")"; bad=1; }
	otool -L "$f" | tail -n +2 | grep -vE '^[[:space:]]+(/usr/lib/|/System/|@rpath/|@loader_path/)' && bad=1
	least=$(otool -l "$f" | awk '$1 == "minos" { print $2; exit }')
	[ "${least%%.*}" -le 15 ] || { echo "$f: needs macOS $least"; new=1; }
done < <(find "$app" -type f \( -perm +111 -o -name '*.dylib' \) -print0)
[ $bad = 0 ] && ok "all for Apple Silicon (Intel only for Windows games), no library from outside" || fail "a part needs something that isn't in the app"
[ $new = 0 ] && ok "all run from macOS 15 on ($(plutil -extract LSMinimumSystemVersion raw "$app/Contents/Info.plist"))" || fail "a part needs a newer macOS"
[ -z "$(find "$app" -name 'libcholmod*' -o -name 'libspqr*' -o -name 'grayscale_*')" ] && ok "nothing that may not be passed on" || fail "has GPL libraries or models without a licence"

echo "== the window's program"
closed "$app/Contents/MacOS/PSVR2-DriverKit" --status > "$box/logs/window.log" 2>&1 # its exit code says whether the headset is connected
grep -q "^Headset: " "$box/logs/window.log" && ok "it starts, finds its scripts and looks for the headset" || { fail "it doesn't start"; tail -5 "$box/logs/window.log"; }

echo "== the driver in an app, without the service"
settings=(HOME="$box/home" XDG_CONFIG_HOME="$box/home" DYLD_LIBRARY_PATH="$box/fake" PSVR2_FAKE_HEADSET_TEST=1 XRT_COMPOSITOR_FORCE_DEBUG_IMAGE=1 PSVR2_LOG=info)
colours() { # NAME
	"$box/compare" colours "$box/$1/picture.rgba" > "$box/logs/$1-compare.log" 2>&1 && ok "$1: the right colours in each eye" || { fail "$1: the picture"; tail -5 "$box/logs/$1-compare.log"; }
}
mkdir "$box/alone"
# Set inside: macOS takes DYLD_ settings away from its own programs, such as sandbox-exec.
cat > "$box/alone.sh" <<EOF
export $(printf '%q ' "${settings[@]}") PSVR2_FAKE_HEADSET_LOG="$box/alone/usb.log" XRT_MACOS_FLAT=1 XRT_MACOS_PICTURE_AT=120 XRT_MACOS_PICTURE_DIR="$box/alone"
export VK_DRIVER_FILES="$res/build-macos-metal/vulkan/MoltenVK_icd.json" DYLD_PRINT_LIBRARIES=1
"$box/metal_picture" "$res/build-macos-metal/src/xrt/targets/openxr/libopenxr_monado.dylib" two 71
EOF
# A library that can't start asks in a window and waits for ever.
(sleep 90; pkill -f "^$box/metal_picture") & watch=$!
closed /bin/bash "$box/alone.sh" > "$box/logs/alone.log" 2>&1 || fail "alone: the app ended with an error: $(tail -1 "$box/logs/alone.log")"
{ kill $watch && wait $watch; } 2> /dev/null
grep -q FAKESERIAL00001 "$box/logs/alone.log" || fail "alone: not the fake headset"
colours alone
grep -E "/opt/homebrew|$root" "$box/logs/alone.log" | grep dyld && fail "alone: libraries from outside" || ok "alone: no library from outside"

outside() { # NAME: what the running programs of the service have loaded
	local p
	for p in $(pgrep -f "Application Support/PSVR2-DriverKit/(monado-service|psvr2-xr-models)"); do
		vmmap "$p" 2> /dev/null | grep -oE '/[^ ].*\.(dylib|onnx|json)$' | sort -u > "$box/logs/$1-$p-loaded.log"
		[ -s "$box/logs/$1-$p-loaded.log" ] || { fail "$1: what $p loaded can't be seen"; continue; }
		if grep -E "^/opt/homebrew|^/usr/local|^$root" "$box/logs/$1-$p-loaded.log"; then fail "$1: $(ps -o comm= -p "$p") uses libraries from outside"; else ok "$1: $(basename "$(ps -o comm= -p "$p")") has only its own libraries"; fi
	done
}
start() { # NAME SETTING...
	local name=$1
	shift
	mkdir -p "$box/$name"
	plain /bin/bash "$service" start "${settings[@]}" PSVR2_FAKE_HEADSET_LOG="$box/$name/usb.log" XRT_MACOS_PICTURE_DIR="$box/$name" "$@" > "$box/logs/$name-start.log" 2>&1 ||
		{ fail "$name: the service didn't start"; tail -5 "$box/logs/$name-start.log"; return 1; }
}
finish() {
	plain /bin/bash "$service" stop > /dev/null || fail "$1: the service didn't stop"
	cp "$HOME/Library/Logs/PSVR2-DriverKit/monado-service.log" "$box/logs/$1-service.log"
	grep -q FAKESERIAL00001 "$box/logs/$1-service.log" || fail "$1: not the fake headset"
}
echo "== monado-service, started by the app's script"
if start service XRT_MACOS_FLAT=1 XRT_MACOS_PICTURE_AT=120; then
	closed /usr/bin/env HOME="$box" XR_RUNTIME_JSON="$res/build-macos-service/openxr_monado-dev.json" XRT_MACOS_PICTURE_DIR="$box/service" \
		VK_DRIVER_FILES="$res/build-macos-service/vulkan/MoltenVK_icd.json" \
		"$box/metal_picture" "$res/build-macos-service/src/xrt/targets/openxr/libopenxr_monado.dylib" two 71 > "$box/logs/service-app.log" 2>&1 || fail "service: the app ended with an error"
	outside service
	finish service
	colours service
fi

echo "== the sky, with pretend controllers"
if start sky XRT_MACOS_TEST_HANDS=controllers XRT_MACOS_PICTURE_AT=1500; then
	for _ in $(seq 60); do [ -s "$box/sky/picture.rgba" ] && break; sleep 1; done
	outside sky
	pgrep -f "Application Support/PSVR2-DriverKit/psvr2-xr-models" > /dev/null && ok "sky: the controllers' program runs" || fail "sky: the controllers' program doesn't run"
	[ -s "$box/sky/picture.rgba" ] && ok "sky: a picture" || fail "sky: no picture"
	finish sky
	mkdir -p "$out" && cp "$box/sky/picture.rgba" "$out/sky.rgba" 2> /dev/null
fi

echo "== hand tracking"
# Mercury's two from our own copy, as if downloaded: the app's script gets them from a folder here instead of the internet.
hands="$box/home/Library/Application Support/PSVR2-DriverKit"
mkdir -p "$hands"
if DRIVERKIT_MODELS_FROM="file://$deps/downloads" /bin/bash "$res/macos/get-hand-models.sh" "$box/fetched" > "$box/logs/models.log" 2>&1; then
	ok "the script fetches Mercury's two models and checks them"
else
	fail "Mercury's two models: $(tail -1 "$box/logs/models.log")"
fi
DRIVERKIT_MODELS_FROM="file://$box/home" /bin/bash "$res/macos/get-hand-models.sh" "$box/not-there" > /dev/null 2>&1 && fail "missing models aren't noticed" || ok "models that can't be fetched are noticed"
# The driver looks in its HOME, which is the test's here.
mkdir "$hands/hand-tracking-models" && cp "$box"/fetched/*.onnx "$res"/models/umetrack/*.onnx "$res"/models/mediapipe/*.onnx "$hands/hand-tracking-models/"
# As if fetched: so the start doesn't go to the internet.
real="$HOME/Library/Application Support/PSVR2-DriverKit/hand-tracking-models" had=1
[ -f "$real/grayscale_detection_160x160.onnx" ] || { had=0; mkdir -p "$real"; cp "$box"/fetched/*.onnx "$real/"; }
if start hands PSVR2_HAND_TRACKING=1 PSVR2_HAND_RATE=60 PSVR2_HAND_CAMERAS=4; then
	sleep 15
	outside hands
	finish hands
	log="$box/logs/hands-service.log"
	for said in "Hand tracking device created" "Hand tracking running" "UmeTrack started"; do
		grep -q "$said" "$log" && ok "hands: $said" || fail "hands: not said: $said"
	done
	grep -E "UmeTrack didn't start|Mercury failed|hand tracking off|models aren't all" "$log" && fail "hands: a model wasn't loaded"
fi
[ $had = 1 ] || rm -f "$real/grayscale_detection_160x160.onnx" "$real/grayscale_keypoint_jan18.onnx"

echo "== eye calibration"
eyes="$res/build-macos-service/src/xrt/targets/steamvr_hand_view/psvr2-eye-calibration"
if start eyes; then
	# The fake headset has no eye data, so it can't finish: it has to get as far as showing the dots, on its own Vulkan.
	closed /usr/bin/env HOME="$box/home" XDG_CONFIG_HOME="$box/home" VK_DRIVER_FILES="$res/build-macos-service/vulkan/MoltenVK_icd.json" \
		"$eyes" --runtime "$res/build-macos-service/openxr_monado-dev.json" > "$box/logs/eyes.log" 2>&1 &
	p=$!
	for _ in $(seq 30); do grep -q "Look at each dot" "$box/logs/eyes.log" && break; sleep 1; done
	grep -q "Look at each dot" "$box/logs/eyes.log" && ok "it shows its dots through the service" || { fail "it didn't start"; tail -3 "$box/logs/eyes.log"; }
	sleep 3
	pkill -INT -f "^$eyes" # sandbox-exec becomes the program
	wait $p
	finish eyes
fi

[ $failed = 0 ] && echo "all passed (simulated)" || echo "SOMETHING FAILED; logs: $out/logs"
exit $failed
