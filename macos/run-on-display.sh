#!/bin/bash
# Copyright 2026, PSVR2-DriverKit contributors
# SPDX-License-Identifier: BSL-1.0
#
# Run Khronos hello_xr against a Monado build FULL SCREEN on one chosen display
# (borderless window at that display's mode), with the simulated HMD (or the
# real headset's driver, see --headset) and the
# "flat" setting (lens distortion off, XRT_MACOS_FLAT=1) for the headset's
# future 1080p mode, then save the evidence.
#
#   macos/run-on-display.sh [--display-id N] [--seconds N] [--sample-secs N] [--no-flat]
#                           [--set-mode WxH@Hz] [--test-display-gone] [--test-gone-sec N]
#                           [--runtime-json PATH] [--hello-xr PATH] [--evidence DIR]
#                           [--headset simulated|real] [--graphics vulkan|metal]
#                           [--refresh-hz HZ] [--panel-size WxH]
#
# --graphics: what hello_xr draws with, "vulkan" (the default) or "metal". With
# "metal" the script stops before it starts anything if the runtime or hello_xr
# was built without Metal. XRT_MACOS_METAL_CPU_WAIT=0 in front of the command
# tries the other way to hand over Metal pictures (docs/macos-port/reports/
# WP-18.md).
#
# --headset: "simulated" (the default) is Monado's simulated head, also when a
# headset is plugged in. "real" is the PS VR2 driver: it takes the headset's USB
# interfaces and sends it settings (docs/macos-port/reports/WP-15.md lists every
# one). With no headset on USB the script starts nothing and exits with 3; if the
# runtime doesn't use the PS VR2 driver, it stops with a FAIL.
#
# --refresh-hz: the display's refresh rate, for the PS VR2 driver (--headset real).
# The driver doesn't read the rate from the display: it times its frames for
# 89.91 Hz unless told otherwise. It sends nothing to the headset.
#
# --panel-size: the picture's size for both eyes, for the PS VR2 driver: 4000x2040
# (the default), 3200x1632 or 2000x1020. Use it with the same --set-mode. It sends
# nothing to the headset (WP-24).
#
# Display choice: --display-id takes the CoreGraphics ID (the same XRT_MACOS_
# DISPLAY_ID the runtime uses). Without it, the WP-05 `displays` tool picks the
# built-in display (or the first one if there is no built-in); build the tool
# first with macos/tools/displays/build.sh. The runtime re-checks the ID and
# refuses to start when the display is gone or has no readable mode.
#
# Desktop safety: every exit path (normal end, error, Ctrl-C) stops hello_xr
# and restores the display mode when this script set one (--set-mode goes
# through the WP-05 `displays` tool, which refuses the built-in screen; the
# refusal aborts the run before anything launches). A full-screen window that
# survives the script is the failure mode this trap exists to prevent.
#
# --test-display-gone simulates the display going away mid-run
# (XRT_MACOS_TEST_DISPLAY_GONE): the runtime stops output and logs the
# DISPLAY-GONE marker, and the script stops hello_xr gracefully. This Mac has
# no display to unplug, so the REAL unplug path stays "confirm on hardware"
# (WP-11); the simulated run exercises the response path only.
#
# Evidence level: full screen on the Mac's own display with a SIMULATED HMD is
# simulated/monitor evidence. It is not headset success; there is no headset
# here. Keep runs short (the owner may be using this machine): the default is
# 60 s and runs over 120 s print a warning.
#
# The runtime build must have been configured with -DXRT_MACOS_METAL_HANDLES=ON
# (WP-06 Decision 8: the FD fallback needs VK_KHR_EXTERNAL_MEMORY_FD, which
# MoltenVK lacks). Build one with (absolute --build-dir is required, WP-08):
#   macos/tools/with-build-lock.sh macos/build-macos.sh --build-dir "$PWD/build-macos-metal" \
#       -- -DBUILD_TESTING=OFF -DXRT_MACOS_METAL_HANDLES=ON
#
# hello_xr and its OpenXR loader come from macos/tools/build-hello-xr.sh
# (pinned Khronos release, built outside this tree). hello_xr shuts down on a
# stdin character; the script holds a fifo read-write so its getchar() blocks,
# then writes one byte for a graceful stop, escalating SIGINT/SIGTERM/SIGKILL
# only if needed (the WP-08 pattern).
set -euo pipefail

usage() { sed -n '5,70s/^# \{0,1\}//p' "$0"; }

here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
# This script lives in macos/, one level below the repository root.
root=$(cd "$here/.." && pwd)
# The main checkout, not this worktree: from a worktree, "$root/.." would be .claude/worktrees/.
common=$(cd "$(git -C "$root" rev-parse --path-format=absolute --git-common-dir)" && pwd)
main_root=$(dirname "$common")

seconds=60
sample_secs=5
flat=1
display_id=""
set_mode=""
test_display_gone=0
test_gone_sec=2
runtime_json=${XR_RUNTIME_JSON:-$root/build-macos-metal/openxr_monado-dev.json}
hello_xr=${HELLO_XR_BIN:-$(cd "$main_root/.." && pwd)/openxr-sdk-source/build/src/tests/hello_xr/hello_xr}
evidence=""
headset=simulated
graphics=vulkan
refresh_hz=""
panel_size=""

while [ $# -gt 0 ]; do
	case "$1" in
	--seconds | --sample-secs | --test-gone-sec)
		[ $# -ge 2 ] || { echo "$1 needs a value" >&2; exit 64; }
		case "$1" in
		--seconds) seconds=$2 ;;
		--sample-secs) sample_secs=$2 ;;
		--test-gone-sec) test_gone_sec=$2 ;;
		esac
		shift
		;;
	--display-id | --set-mode | --runtime-json | --hello-xr | --evidence)
		[ $# -ge 2 ] || { echo "$1 needs a value" >&2; exit 64; }
		case "$1" in
		--display-id) display_id=$2 ;;
		--set-mode) set_mode=$2 ;;
		--runtime-json) runtime_json=$2 ;;
		--hello-xr) hello_xr=$2 ;;
		--evidence) evidence=$2 ;;
		esac
		shift
		;;
	--headset)
		[ $# -ge 2 ] || { echo "$1 needs a value" >&2; exit 64; }
		headset=$2
		shift
		;;
	--graphics)
		[ $# -ge 2 ] || { echo "$1 needs a value" >&2; exit 64; }
		graphics=$2
		shift
		;;
	--refresh-hz)
		[ $# -ge 2 ] || { echo "$1 needs a value" >&2; exit 64; }
		refresh_hz=$2
		shift
		;;
	--panel-size)
		[ $# -ge 2 ] || { echo "$1 needs a value" >&2; exit 64; }
		panel_size=$2
		shift
		;;
	--no-flat) flat=0 ;;
	--test-display-gone) test_display_gone=1 ;;
	-h | --help) usage; exit 0 ;;
	*) echo "unknown option: $1" >&2; usage >&2; exit 64 ;;
	esac
	shift
done

case "$headset" in
simulated | real) ;;
*) echo "--headset takes simulated or real, not '$headset'" >&2; exit 64 ;;
esac
case "$graphics" in
vulkan) graphics_plugin=Vulkan2 ;;
metal) graphics_plugin=Metal ;;
*) echo "--graphics takes vulkan or metal, not '$graphics'" >&2; exit 64 ;;
esac
case "$refresh_hz" in
*[!0-9.]* | *.*.* | . | 0*) echo "--refresh-hz wants a number, not '$refresh_hz'" >&2; exit 64 ;;
esac
case "$panel_size" in
'' | 4000x2040 | 3200x1632 | 2000x1020) ;;
*) echo "--panel-size takes 4000x2040, 3200x1632 or 2000x1020, not '$panel_size'" >&2; exit 64 ;;
esac
[ "$(uname -s)" = Darwin ] || { echo "this script is for macOS" >&2; exit 1; }
[ -x "$hello_xr" ] || { echo "hello_xr not found or not executable: $hello_xr (run macos/tools/build-hello-xr.sh)" >&2; exit 1; }
[ -f "$runtime_json" ] || { echo "runtime manifest not found: $runtime_json (build Monado first; see this script's header)" >&2; exit 1; }

# --graphics metal needs a runtime and a hello_xr that were both built with Metal; hello_xr's help text lists Metal either way.
if [ "$graphics" = metal ]; then
	runtime_lib=$(plutil -extract runtime.library_path raw -o - "$runtime_json" 2>/dev/null) || runtime_lib=""
	case "$runtime_lib" in /*) ;; *) runtime_lib="$(dirname "$runtime_json")/$runtime_lib" ;; esac
	if ! grep -q XR_KHR_metal_enable "$runtime_lib" 2>/dev/null; then
		echo "NO METAL IN THE RUNTIME: --graphics metal was asked for, but this runtime was built without it:" >&2
		echo "  $runtime_lib" >&2
		echo "Nothing was started. Build it with Metal:" >&2
		echo "  macos/tools/with-build-lock.sh macos/build-macos.sh --build-dir \"\$PWD/build-macos-metal\" -- -DBUILD_TESTING=OFF -DXRT_MACOS_METAL_HANDLES=ON" >&2
		echo "or use --graphics vulkan." >&2
		exit 1
	fi
	if ! grep -q XR_KHR_metal_enable "$hello_xr"; then
		echo "NO METAL IN HELLO_XR: --graphics metal was asked for, but this hello_xr was built without it:" >&2
		echo "  $hello_xr" >&2
		echo "Nothing was started. Build it again with macos/tools/build-hello-xr.sh, or use --graphics vulkan." >&2
		exit 1
	fi
fi

# Warn when the runtime was built without the handle type MoltenVK can share with (WP-08's check).
runtime_dir=$(cd "$(dirname "$runtime_json")" && pwd)
if [ -f "$runtime_dir/CMakeCache.txt" ]; then
	case $(grep "^XRT_MACOS_METAL_HANDLES:" "$runtime_dir/CMakeCache.txt" || true) in
	*":BOOL=ON"*) ;;
	*) echo "WARNING: $runtime_dir/CMakeCache.txt does not show XRT_MACOS_METAL_HANDLES=ON;" \
		"the FD fallback needs VK_KHR_EXTERNAL_MEMORY_FD, which MoltenVK does not support." >&2 ;;
	esac
fi

# The WP-05 displays tool: used for the display pre-check, the default display
# choice and --set-mode/--restore. Optional for plain runs (the runtime re-checks
# the ID itself), required for --set-mode and for choosing without --display-id.
displays_tool="$root/macos/tools/displays/build/displays"
if [ ! -x "$displays_tool" ]; then
	if [ -n "$set_mode" ] || [ -z "$display_id" ]; then
		echo "the displays tool is not built: $displays_tool" >&2
		echo "run macos/tools/displays/build.sh (or pass --display-id explicitly)" >&2
		exit 1
	fi
	echo "note: displays tool not built; skipping the display pre-check (the runtime verifies the ID)" >&2
fi

# Choose the display: the given ID, or the built-in one (else the first) from `displays list`.
display_source="given"
if [ -z "$display_id" ]; then
	display_source="auto (built-in preferred)"
	list=$("$displays_tool" list 2>/dev/null || true)
	display_id=$(printf '%s\n' "$list" | sed -n 's/^Display \([0-9]*\) (built-in).*/\1/p' | head -1)
	if [ -z "$display_id" ]; then
		display_id=$(printf '%s\n' "$list" | sed -n 's/^Display \([0-9]*\).*/\1/p' | head -1)
	fi
	[ -n "$display_id" ] || { echo "no displays found by '$displays_tool list'" >&2; exit 1; }
fi

# Pre-check the display exists (when the tool is available); the runtime's own
# check remains the authority.
if [ -x "$displays_tool" ]; then
	# Not grep -q: it stops reading at the match, a long list then ends in SIGPIPE, and with pipefail that means "not found".
	if ! "$displays_tool" list 2>/dev/null | grep "^Display $display_id " >/dev/null; then
		echo "display $display_id is not in the current display list; refusing to start." >&2
		"$displays_tool" list >&2 || true
		exit 1
	fi
fi

# --headset real: the PS VR2 driver or nothing. Is the headset on USB (read-only)? Never on to the simulated one instead.
simulated=1
if [ "$headset" = real ]; then
	simulated=0
	if ! ioreg -p IOUSB -r -c IOUSBHostDevice -l -w0 2>/dev/null | awk '
		/\+-o / { v = p = 0 } # a device starts; ioreg lists its two numbers in either order
		/"idVendor" = / { sub(/.*= /, ""); v = $0 + 0 }
		/"idProduct" = / { sub(/.*= /, ""); p = $0 + 0 }
		v == 1356 && p == 3294 { found = 1 }
		END { exit !found }'; then
		echo "NO HEADSET: --headset real was asked for, but no PS VR2 (054c:0cde) is on USB. Nothing was started," >&2
		echo "and the simulated headset is not used instead. Check the cable and the adapter's power" >&2
		echo "(macos/tools/port-state.sh shows what is there), or run with --headset simulated." >&2
		exit 3
	fi
	# The driver sends only what docs/macos-port/reports/WP-15.md lists, with its own defaults.
	for name in $(compgen -e); do
		case "$name" in
		PSVR2_* | QWERTY_ENABLE | P_OVERRIDE_ACTIVE_CONFIG | XRT_COMPOSITOR_NULL)
			echo "note: $name is ignored with --headset real" >&2
			unset "$name"
			;;
		esac
	done
	export PSVR2_LOG=info PROBER_LOG=info
	if [ -n "$refresh_hz" ]; then
		export PSVR2_REFRESH_HZ="$refresh_hz"
	fi
	if [ -n "$panel_size" ]; then
		export PSVR2_MACOS_PANEL_SIZE="$panel_size"
	fi
fi

if [ "$seconds" -gt 120 ]; then
	echo "WARNING: ${seconds}s is a long full-screen run; the owner may be using this machine (keep it 60-120 s)." >&2
fi

if [ -z "$evidence" ]; then
	evidence="$root/.refs/wp09-evidence/run-$(date +%Y%m%d-%H%M%S)"
fi
mkdir -p "$evidence"
log="$evidence/hello-xr.log"
frames="$evidence/compositor-frames.log"
summary="$evidence/summary.txt"
fifo="$evidence/stdin.fifo"

rm -f "$fifo"
mkfifo "$fifo"
# Hold the fifo read-write so hello_xr's getchar() blocks (no EOF) while we run;
# fd 7 is the write end used for the graceful stop byte (WP-08's pattern).
exec 7<>"$fifo"

mode_set_by_script=0
pid=""
stop_method="none"

alive() { kill -0 "$1" 2>/dev/null; }

# W = rendered frame, P = presented frame (comp_frame_log.c). Empty when the log does not exist yet.
frame_count() { grep -c '^W,' "$frames" 2>/dev/null || true; }
present_count() { grep -c '^P,' "$frames" 2>/dev/null || true; }

# Stop hello_xr: one graceful byte, then escalate. Idempotent; safe from the trap.
stop_hello_xr() {
	[ -n "$pid" ] || return 0
	alive "$pid" || return 0
	printf 'q' >&7 || true
	for _ in 1 2 3 4 5 6 7 8 9 10; do
		alive "$pid" || break
		sleep 1
	done
	if alive "$pid"; then
		stop_method="SIGINT"
		kill -INT "$pid" || true
		for _ in 1 2 3 4 5 6 7 8 9 10; do
			alive "$pid" || break
			sleep 1
		done
	fi
	if alive "$pid"; then
		stop_method="SIGTERM"
		kill -TERM "$pid" || true
		for _ in 1 2 3 4 5; do
			alive "$pid" || break
			sleep 1
		done
	fi
	if alive "$pid"; then
		stop_method="SIGKILL"
		kill -9 "$pid" || true
		sleep 1
	fi
	if [ "$stop_method" = none ]; then
		stop_method="graceful (stdin byte)"
	fi
}

# The runtime logs the headset's serial number; it doesn't belong in evidence (CLAUDE.md rule 7).
hide_serial() {
	[ "$headset" = real ] && [ -f "$log" ] || return 0
	serial=$(sed -nE 's/.*head: PS VR2 HMD \(([^)]+)\).*/\1/p' "$log" | head -1)
	[ -n "$serial" ] || return 0
	SERIAL=$serial perl -pi -e 's/\Q$ENV{SERIAL}\E/SERIAL-HIDDEN/g' "$log"
}

# With --headset real: which driver did the runtime take? Waits for its answer, at most 20 s; false if it isn't ours.
check_driver() {
	[ "$headset" = real ] || return 0
	for _ in $(seq 100); do
		used=$(sed -n 's/.*Using builder \([a-z0-9_]*\):.*/\1/p' "$log" | head -1)
		if [ -n "$used" ] || ! alive "$pid"; then
			break
		fi
		sleep 0.2
	done
	if [ "$used" = psvr2 ] && grep -q "head: PS VR2 HMD" "$log"; then
		echo "driver:        PS VR2 (log: Using builder psvr2, head: PS VR2 HMD)" | tee -a "$summary"
		return 0
	fi
	{
		echo "driver:        NOT the PS VR2 driver (the runtime used: ${used:-nothing})"
		grep -m3 -E "No PS VR2 headset on USB|Failed to (open|claim|set|submit)" "$log" || true
		echo "RESULT: FAIL, the real headset was asked for and its driver did not start; see $log"
		echo "        Another program may have the headset, or it left USB. The simulated headset does not count."
	} | tee -a "$summary"
	return 1
}

# With --headset real: what became of the headset, from the driver's log. Sets real_problem.
real_problem=""
report_headset() {
	[ "$headset" = real ] || return 0
	tracked="no"
	grep -q "first head-tracking (SLAM) pose" "$log" && tracked="yes"
	stopped="NO"
	grep -q "USB shutdown: every interface released" "$log" && stopped="yes"
	echo "head tracking: $tracked (did the headset send a position at all?)" | tee -a "$summary"
	echo "headset off:   $stopped (streams stopped, interfaces released)" | tee -a "$summary"
	if grep -q "The headset still sends nothing" "$log"; then
		real_problem="the headset sent nothing: turn it off and on, then start again"
	elif [ "$tracked" = no ] && grep -q "the picture has a fixed view" "$log"; then
		real_problem="the headset sent no head position, so the picture was drawn with a fixed view that does not follow the head"
	elif [ "$tracked" = no ]; then
		real_problem="the headset sent no head position, so the app drew nothing: the picture is one grey or black area. Wear the headset, in a lit room"
	elif grep -q "USB stream stopped" "$log"; then
		real_problem="the headset left USB during the run, and the picture stood still from then on"
	elif [ "$stopped" = NO ]; then
		real_problem="the driver did not shut the headset down in order; if its screen stays grey, turn it off and on"
	fi
}

# The one cleanup path: stops hello_xr (the window dies with the process),
# restores the display mode when this script set one, removes the fifo.
cleanup() {
	stop_hello_xr || true
	hide_serial || true
	if [ "$mode_set_by_script" = 1 ] && [ -x "$displays_tool" ]; then
		echo "restoring the display mode (displays restore)..."
		"$displays_tool" restore || echo "WARNING: displays restore failed; check System Settings > Displays" >&2
	fi
	exec 7>&- || true
	rm -f "$fifo" || true
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

# Set the display mode through the WP-05 tool BEFORE anything launches: it
# refuses the built-in screen (exit 3), which aborts the run here — the safety
# interlock. A failure at any later point still restores via the trap.
if [ -n "$set_mode" ]; then
	[ -x "$displays_tool" ] || { echo "--set-mode needs the displays tool (macos/tools/displays/build.sh)" >&2; exit 1; }
	echo "setting display $display_id mode to $set_mode (this login only)..."
	set_mode_rc=0
	"$displays_tool" set "$display_id" "$set_mode" || set_mode_rc=$?
	if [ "$set_mode_rc" -ne 0 ]; then
		if [ "$set_mode_rc" -eq 7 ]; then mode_set_by_script=1; fi # another mode than asked for: the trap puts the old one back
		echo "displays set failed (exit $set_mode_rc); refusing to launch. The built-in screen is refused by design (WP-05)." >&2
		exit 1
	fi
	mode_set_by_script=1
fi

{
	echo "hello_xr:      $hello_xr"
	echo "runtime json:  $runtime_json"
	echo "display:       id=$display_id ($display_source), borderless full screen (XRT_MACOS_DISPLAY_ID)"
	echo "flat:          $([ "$flat" = 1 ] && echo 'XRT_MACOS_FLAT=1 (lens distortion off — headset 1080p mode)' || echo 'off (XRT_MACOS_FLAT=0)')"
	echo "headset:       $headset (SIMULATED_ENABLE=$simulated)"
	if [ -n "$refresh_hz" ] && [ "$headset" = real ]; then
		echo "refresh:       ${refresh_hz} Hz, what the PS VR2 driver times its frames for"
	fi
	if [ -n "$panel_size" ] && [ "$headset" = real ]; then
		echo "picture size:  $panel_size for both eyes, from the PS VR2 driver"
	fi
	if [ "$graphics" = metal ]; then
		echo "graphics:      Metal (XRT_MACOS_METAL_CPU_WAIT=${XRT_MACOS_METAL_CPU_WAIT:-1})"
	fi
	echo "mode change:   $([ -n "$set_mode" ] && echo "displays set $display_id $set_mode (restored on exit)" || echo 'none (display keeps its current mode)')"
	echo "gone test:     $([ "$test_display_gone" = 1 ] && echo "SIMULATED (XRT_MACOS_TEST_DISPLAY_GONE=1, ${test_gone_sec}s)" || echo 'no')"
	echo "run:           ${seconds}s, sampling every ${sample_secs}s"
	echo "evidence:      $evidence"
	echo "started:       $(date -u +%Y-%m-%dT%H:%M:%SZ)"
} | tee "$summary"

# Launch. XRT_MACOS_WINDOWED=0 pins the borderless full-screen path even if the
# caller's environment sets it; the runtime picks the display by ID and refuses
# a display that is gone or has no readable mode. The test-hook variables are
# always set (0 = off) so there is a single launch line. XRT_LOG=info keeps the
# display-watch registration line in the evidence (the global default is warn).
XR_RUNTIME_JSON="$runtime_json" \
	XRT_MACOS_DISPLAY_ID="$display_id" \
	XRT_MACOS_WINDOWED=0 \
	XRT_MACOS_FLAT="$flat" \
	SIMULATED_ENABLE="$simulated" \
	XRT_COMPOSITOR_FRAME_LOG="$frames" \
	XRT_MACOS_TEST_DISPLAY_GONE="$test_display_gone" \
	XRT_MACOS_TEST_DISPLAY_GONE_SEC="$test_gone_sec" \
	XRT_LOG="${XRT_LOG:-info}" \
	"$hello_xr" -g "$graphics_plugin" -v <"$fifo" >"$log" 2>&1 &
pid=$!
echo "hello_xr pid:  $pid" | tee -a "$summary"
sleep 1
check_driver || exit 1
if ! alive "$pid"; then
	echo "hello_xr exited immediately; see $log" | tee -a "$summary"
	exit 1
fi
if command -v lsof >/dev/null && lsof -p "$pid" 2>/dev/null | grep -q "libopenxr_monado"; then
	echo "runtime:       libopenxr_monado.dylib loaded in-process (pid $pid)" | tee -a "$summary"
else
	echo "runtime:       WARNING, libopenxr_monado.dylib not seen in pid $pid's mappings" | tee -a "$summary"
fi

# Screenshot helper: fails without Screen Recording permission for the calling
# process (WP-08); the failure is recorded, never fatal. A window on a monitor
# is not headset success in any case.
screenshot() {
	name=$1
	err=""
	if err=$(screencapture -x "$evidence/$name.png" 2>&1) && [ -s "$evidence/$name.png" ]; then
		echo "screenshot $name: ok ($evidence/$name.png)" | tee -a "$summary"
	else
		echo "screenshot $name: FAILED (${err:-screencapture produced no image}; likely no Screen Recording permission)" | tee -a "$summary"
	fi
}

marker_seen=0
frames_at_marker=""
stop_reason="timeout"
start_ts=$(date +%s)
elapsed=0
shot_start=0

while :; do
	# Look for the marker every second: hello_xr can't close its window by itself then, and macOS has moved it to another screen.
	for ((i = 0; i < sample_secs; i++)); do
		sleep 1
		if ! alive "$pid" || grep -q "DISPLAY-GONE" "$log" 2>/dev/null; then break; fi
	done
	now=$(date +%s)
	elapsed=$((now - start_ts))
	if ! alive "$pid"; then
		echo "hello_xr exited on its own after ~${elapsed}s; see $log" | tee -a "$summary"
		stop_method="already-exited"
		stop_reason="exited"
		break
	fi
	# The runtime's gone-display marker (comp_macos_display.c): stop the run,
	# then confirm rendering actually stopped.
	if [ "$marker_seen" = 0 ] && grep -q "DISPLAY-GONE" "$log" 2>/dev/null; then
		marker_seen=1
		if [ "$test_display_gone" = 0 ]; then
			echo "display $display_id went away at ~${elapsed}s; stopping hello_xr" | tee -a "$summary"
			stop_reason="display-lost"
			break
		fi
		frames_at_marker=$(frame_count)
		echo "DISPLAY-GONE marker seen at ~${elapsed}s; confirming output stopped..." | tee -a "$summary"
		sleep 2
		frames_after=$(frame_count)
		if [ "$frames_at_marker" = "$frames_after" ]; then
			echo "frame count held at $frames_after two seconds after the marker (line counts can lag by stdio buffering; the RESULT span check below is the decisive one)" | tee -a "$summary"
		else
			echo "WARNING: frame count kept growing after the marker ($frames_at_marker -> $frames_after); the RESULT span check below decides" | tee -a "$summary"
		fi
		stop_reason="display-gone"
		break
	fi
	if [ "$shot_start" = 0 ] && [ "$elapsed" -ge 8 ]; then
		screenshot fullscreen-start
		shot_start=1
	fi
	if [ "$elapsed" -ge "$seconds" ]; then
		break
	fi
done

stop_hello_xr

# Reap the background job so we get its exit status.
rc=0
wait "$pid" 2>/dev/null || rc=$?

screenshot fullscreen-end
hide_serial

frames_rendered=$(frame_count)
frames_rendered=${frames_rendered:-0}
frames_presented=$(present_count)
frames_presented=${frames_presented:-0}
first_frame_ns=$(grep '^W,' "$frames" 2>/dev/null | head -1 | cut -d, -f2 || true)
last_frame_ns=$(grep '^W,' "$frames" 2>/dev/null | tail -1 | cut -d, -f2 || true)
frame_span_s=""
if [ -n "$first_frame_ns" ] && [ -n "$last_frame_ns" ]; then
	frame_span_s=$(awk -v a="$first_frame_ns" -v b="$last_frame_ns" 'BEGIN { printf "%.1f", (b - a) / 1000000000 }')
fi
# The runtime's own mode line (comp_window_macos_wsi.m): display mode vs window extent.
mode_line=$(grep "macOS display $display_id mode:" "$log" 2>/dev/null | head -1 | sed 's/^.*macOS/macOS/' || true)
wsi_line=$(grep "macOS Vulkan WSI display=$display_id" "$log" 2>/dev/null | head -1 | sed 's/^.*macOS/macOS/' || true)
eye_swapchains=$(grep -c "Creating color and depth swapchain" "$log" 2>/dev/null || true)
eye_swapchains=${eye_swapchains:-0}
grep -inE "error|failed|failure" "$log" >"$evidence/errors.txt" 2>/dev/null || true
error_lines=$(grep -c . "$evidence/errors.txt" 2>/dev/null || true)
error_lines=${error_lines:-0}

{
	echo "finished:      $(date -u +%Y-%m-%dT%H:%M:%SZ)"
	echo "exit code:     $rc (stop: $stop_method, reason: $stop_reason)"
	echo "runtime line:  ${wsi_line:-not found in log}"
	echo "mode line:     ${mode_line:-not found in log}"
	echo "frames:        $frames_rendered rendered (W), $frames_presented presented (P) in $frames"
	echo "frame span:    ${frame_span_s:-unknown}s of rendered frames (monotonic ns ${first_frame_ns:-none} to ${last_frame_ns:-none})"
	if [ -n "$frame_span_s" ]; then
		echo "frame rate:    $(awk -v n="$frames_rendered" -v s="$frame_span_s" 'BEGIN { if (s > 0) printf "%.1f", (n - 1) / s; else printf "?" }') rendered frames per second"
	fi
	echo "eyes:          $eye_swapchains eye swapchains created (hello_xr log)"
	echo "errors:        $error_lines lines matching error|failed|failure; the lines are in $evidence/errors.txt"
} | tee -a "$summary"
report_headset

# Done-when support: frames must exist, the process must exit cleanly (WP-08's
# hardening), an early exit is a failure, and the gone-run must show the marker
# and stopped output.
status=0
if [ "$frames_rendered" -eq 0 ]; then
	echo "RESULT: FAIL, no rendered frames recorded" | tee -a "$summary"
	status=1
elif [ "$stop_reason" = display-lost ]; then
	echo "RESULT: FAIL, display $display_id went away during the run (~${elapsed}s); the app was stopped" | tee -a "$summary"
	status=1
elif [ "$stop_reason" = exited ] && [ "$elapsed" -lt $((seconds - sample_secs)) ]; then
	echo "RESULT: FAIL, hello_xr exited early (~${elapsed}s of ~${seconds}s)" | tee -a "$summary"
	status=1
elif [ "$stop_method" = SIGKILL ]; then
	echo "RESULT: FAIL, hello_xr had to be killed with SIGKILL" | tee -a "$summary"
	status=1
elif [ "$rc" -ne 0 ]; then
	echo "RESULT: FAIL, hello_xr exited with code $rc" | tee -a "$summary"
	status=1
elif [ -n "$real_problem" ]; then
	echo "RESULT: FAIL, $real_problem" | tee -a "$summary"
	status=1
elif [ "$test_display_gone" = 1 ] && [ "$marker_seen" != 1 ]; then
	echo "RESULT: FAIL, the simulated display-gone marker never appeared" | tee -a "$summary"
	status=1
elif [ "$test_display_gone" = 1 ]; then
	# The marker was seen; also require the rendered frames to span well under
	# the run time — proof the output actually stopped. (Frame-log lines can
	# flush late, so the count comparison above is supporting evidence only;
	# the span comes from the frame timestamps.)
	span_ok=$(awk -v s="${frame_span_s:-0}" -v e="$elapsed" 'BEGIN { print (s + 0 < e - 1) ? 1 : 0 }')
	if [ "$span_ok" != 1 ]; then
		echo "RESULT: FAIL, rendered frames span ${frame_span_s:-?}s of a ~${elapsed}s run: output did not stop at the marker" | tee -a "$summary"
		status=1
	else
		echo "RESULT: PASS (SIMULATED display-gone: marker seen and output stopped at ${frame_span_s:-?}s of a ~${elapsed}s run; simulated/monitor evidence, not headset success)" | tee -a "$summary"
	fi
elif [ "$headset" = real ]; then
	echo "RESULT: PASS (the PS VR2 driver ran, full screen on display $display_id; whether there was a picture in the headset, only its wearer can say)" | tee -a "$summary"
else
	echo "RESULT: PASS (simulated/monitor evidence: full screen on display $display_id of this Mac, simulated HMD; not headset success)" | tee -a "$summary"
fi
exit "$status"