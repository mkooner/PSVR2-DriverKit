#!/bin/bash
# Copyright 2026, PSVR2-DriverKit contributors
# SPDX-License-Identifier: BSL-1.0
#
# The display watch and hello_xr with a screen that really goes away: a virtual one (virtual_display.m), no headset, no
# other display touched. About 25 s. Needs build-macos-metal and hello_xr (macos/tools/build-hello-xr.sh).
# SIMULATED head. If the app fails the test, its window is on the Mac's own screen for up to 3 s.
#   macos/tests/display_gone/real-removal.sh          Exit code: 0 passed, 1 failed, 2 not built.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../.." && pwd)
out="$here/build"
lib="$root/build-macos-metal/src/xrt"
hello=${HELLO_XR:-$root/../openxr-sdk-source/build/src/tests/hello_xr/hello_xr}
mkdir -p "$out"
clang -fobjc-arc -Wall "$here/virtual_display.m" -framework Foundation -framework CoreGraphics -o "$out/virtual_display" || exit 2
clang -std=gnu11 -Wall -I "$root/monado/src/xrt/compositor" -I "$root/monado/src/xrt/include" -I "$lib/include" -I "$root/monado/src/xrt/auxiliary" \
	"$here/test_display_watch.c" "$root/monado/src/xrt/compositor/main/comp_macos_display.c" "$lib/auxiliary/util/libaux_util.a" \
	"$lib/auxiliary/os/libaux_os.a" -framework CoreGraphics -framework CoreFoundation -lc++ -o "$out/test_display_watch" || exit 2
[ -x "$hello" ] || { echo "no hello_xr at $hello" >&2; exit 2; }
failed=0
app=""
trap '[ -z "$app" ] || kill -9 "$app" 2>/dev/null; kill $(jobs -p) 2>/dev/null' EXIT
result() { if [ "$1" = 0 ]; then echo "ok    $2"; else echo "FAIL  $2"; failed=1; fi; }

"$out/test_display_watch" 2>/dev/null
result $? "macOS' real answers: the main display is kept, a missing one is gone"

runtime="$root/build-macos-metal/openxr_monado-dev.json"
frames="$out/frames.log"
log="$out/real-removal.log"
rm -f "$frames"
"$out/virtual_display" 7 >"$out/id" &
screen=$!
sleep 2
id=$(cat "$out/id")
[ -n "$id" ] || { echo "FAIL  no virtual screen"; exit 1; }
"$out/test_display_watch" "$id" 12 2>/dev/null &
watch=$!
# hello_xr ends at a key: its input stays open and silent.
XR_RUNTIME_JSON="$runtime" XRT_MACOS_DISPLAY_ID="$id" XRT_MACOS_WINDOWED=0 SIMULATED_ENABLE=1 XRT_COMPOSITOR_FRAME_LOG="$frames" \
	"$hello" -g Vulkan2 -v < <(sleep 14) >"$log" 2>&1 &
app=$!
sleep 3
[ "$("$out/virtual_display" --windows "$app")" -gt 0 ] && ! grep -q DISPLAY-GONE "$log"
result $? "hello_xr runs on the virtual screen"
wait "$screen"
sleep 1
grep -q "DISPLAY-GONE" "$log"
result $? "within a second the app noticed that the screen went away: $(grep -o "macOS display.*DISPLAY-GONE" "$log" | head -1)"
drawn=$(grep -c "^P" "$frames")
sleep 1
now=$(grep -c "^P" "$frames")
[ "$drawn" -gt 60 ] && [ "$now" = "$drawn" ]
result $? "it draws nothing any more ($drawn pictures, a second later $now)"
kill -9 "$app" 2>/dev/null
wait "$app" 2>/dev/null
app=""
wait "$watch"
result $? "the watch by itself noticed it"

rm -rf "$out/script"
"$out/virtual_display" 9 >"$out/id" &
screen=$!
sleep 2
bash "$root/macos/run-on-display.sh" --display-id "$(cat "$out/id")" --seconds 30 --evidence "$out/script" >"$out/script.log" 2>&1 &
script=$!
wait "$screen"
sleep 4
! pgrep -x hello_xr >/dev/null
result $? "run-on-display.sh has ended the app"
wait "$script"
[ $? = 1 ] && grep -q "RESULT: FAIL, display .* went away" "$out/script.log"
result $? "and says why"
exit $failed
