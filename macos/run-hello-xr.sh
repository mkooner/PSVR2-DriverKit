#!/bin/bash
# Copyright 2026, PSVR2-DriverKit contributors
# SPDX-License-Identifier: BSL-1.0
#
# Run Khronos hello_xr against a Monado build in a desktop window, with a simulated head-mounted display,
# for a timed soak, and save the evidence (log, per-frame compositor log, screenshots, memory samples).
#
#   macos/run-hello-xr.sh [--seconds N] [--sample-secs N] [--evidence DIR] [--runtime-json PATH] [--hello-xr PATH]
#                         [--headset simulated|real] [--graphics vulkan|metal]
#
# --graphics: what hello_xr draws with, "vulkan" (the default) or "metal". With "metal" the script stops before it starts
# anything if the runtime or hello_xr was built without Metal. XRT_MACOS_METAL_CPU_WAIT=0 in front of the command tries the
# other way to hand over Metal pictures (docs/macos-port/reports/WP-18.md).
#
# --headset: "simulated" (the default) is Monado's simulated head, also when a headset is plugged in. "real" is the PS VR2
# driver: it takes the headset's USB interfaces and sends it settings (docs/macos-port/reports/WP-15.md lists every one);
# the picture stays in the window on the Mac. With no headset on USB the script starts nothing and exits with 3; if the
# runtime doesn't use the PS VR2 driver, it stops with a FAIL.
#
# Evidence level: what this proves is rendering on the Mac's own display (a window on a monitor) with a
# SIMULATED HMD. That is simulated/monitor evidence for milestone M1. It is not headset success; there is no
# headset here. Confirm on hardware with WP-11 when the cable arrives.
#
# The runtime is not registered system-wide: XR_RUNTIME_JSON is set only for this process.
#
# The runtime build must have been configured with -DXRT_MACOS_METAL_HANDLES=ON: with it OFF, macOS keeps the
# file-descriptor handle fallback, which requires VK_KHR_EXTERNAL_MEMORY_FD, and MoltenVK does not support it.
# Build one with (absolute --build-dir is required: a relative one breaks the Python 3.9 manifest wrapper):
#   macos/tools/with-build-lock.sh macos/build-macos.sh --build-dir "$PWD/build-macos-metal" \
#       -- -DBUILD_TESTING=OFF -DXRT_MACOS_METAL_HANDLES=ON
#
# hello_xr and its OpenXR loader come from macos/tools/build-hello-xr.sh (pinned Khronos release, built
# outside this tree). Nothing here is copied into the repository; the default evidence folder is the
# gitignored .refs/wp08-evidence/ next to this checkout.
#
# hello_xr shuts down when its stdin returns a character (its exit thread reads getchar). The script holds a
# fifo read-write so getchar blocks during the soak, then writes one byte for a graceful stop; if the process
# does not exit, it escalates SIGINT, SIGTERM, SIGKILL and records which one was needed.
set -euo pipefail

usage() { sed -n '5,41s/^# \{0,1\}//p' "$0"; }

here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
# This script lives in macos/, one level below the repository root (the build script in macos/tools/ uses ../..).
root=$(cd "$here/.." && pwd)
# The main checkout, not this worktree: from a worktree, "$root/.." would be .claude/worktrees/.
common=$(cd "$(git -C "$root" rev-parse --path-format=absolute --git-common-dir)" && pwd)
main_root=$(dirname "$common")

seconds=600
sample_secs=30
runtime_json=${XR_RUNTIME_JSON:-$root/build-macos-metal/openxr_monado-dev.json}
hello_xr=${HELLO_XR_BIN:-$(cd "$main_root/.." && pwd)/openxr-sdk-source/build/src/tests/hello_xr/hello_xr}
evidence=""
headset=simulated
graphics=vulkan

while [ $# -gt 0 ]; do
	case "$1" in
	--seconds | --sample-secs)
		[ $# -ge 2 ] || { echo "$1 needs a value" >&2; exit 64; }
		if [ "$1" = --seconds ]; then seconds=$2; else sample_secs=$2; fi
		shift
		;;
	--evidence | --runtime-json | --hello-xr)
		[ $# -ge 2 ] || { echo "$1 needs a value" >&2; exit 64; }
		case "$1" in
		--evidence) evidence=$2 ;;
		--runtime-json) runtime_json=$2 ;;
		--hello-xr) hello_xr=$2 ;;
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

# Warn when the runtime was built without the handle type MoltenVK can share with.
runtime_dir=$(cd "$(dirname "$runtime_json")" && pwd)
if [ -f "$runtime_dir/CMakeCache.txt" ]; then
	case $(grep "^XRT_MACOS_METAL_HANDLES:" "$runtime_dir/CMakeCache.txt" || true) in
	*":BOOL=ON"*) ;;
	*) echo "WARNING: $runtime_dir/CMakeCache.txt does not show XRT_MACOS_METAL_HANDLES=ON;" \
		"the FD fallback needs VK_KHR_EXTERNAL_MEMORY_FD, which MoltenVK does not support." >&2 ;;
	esac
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
fi

if [ -z "$evidence" ]; then
	evidence="$root/.refs/wp08-evidence/run-$(date +%Y%m%d-%H%M%S)"
fi
mkdir -p "$evidence"
log="$evidence/hello-xr.log"
frames="$evidence/compositor-frames.log"
memory="$evidence/memory.csv"
summary="$evidence/summary.txt"
fifo="$evidence/stdin.fifo"

rm -f "$fifo"
mkfifo "$fifo"
# Hold the fifo read-write so hello_xr's getchar() blocks (no EOF) while we soak; fd 7 is the write end we
# use for the graceful stop byte.
exec 7<>"$fifo"

alive() { kill -0 "$1" 2>/dev/null; }

pid=""
stop_method="none"

# Graceful stop: one byte wakes hello_xr's getchar thread, it leaves the render loop and exits 0 with its
# log flushed. Escalate only if it does not go away. Safe from the trap, and more than once.
stop_hello_xr() {
	[ -n "$pid" ] && alive "$pid" || return 0
	printf 'q' >&7 || true
	for try in none:10 INT:10 TERM:5 KILL:1; do
		if [ "$try" != none:10 ]; then
			stop_method="SIG${try%:*}"
			kill -"${try%:*}" "$pid" 2>/dev/null || true
		fi
		for _ in $(seq "${try#*:}"); do
			alive "$pid" || break 2
			sleep 1
		done
	done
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

# Ctrl-C comes here too: without it hello_xr outlived the script for a moment, and nobody waited for its end.
cleanup() {
	stop_hello_xr || true
	hide_serial || true
	exec 7>&- || true
	rm -f "$fifo"
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

# W = rendered frame, P = presented frame (comp_frame_log.c). Empty when the log does not exist yet.
frame_count() { grep -c '^W,' "$frames" 2>/dev/null || true; }
present_count() { grep -c '^P,' "$frames" 2>/dev/null || true; }

echo "hello_xr:      $hello_xr" >"$summary"
echo "runtime json:  $runtime_json" | tee -a "$summary"
echo "windowed:      XRT_MACOS_WINDOWED=1 (titled 1280x720 window on the main screen)" | tee -a "$summary"
echo "headset:       $headset (SIMULATED_ENABLE=$simulated)" | tee -a "$summary"
if [ "$graphics" = metal ]; then
	echo "graphics:      Metal (XRT_MACOS_METAL_CPU_WAIT=${XRT_MACOS_METAL_CPU_WAIT:-1})" | tee -a "$summary"
fi
echo "soak:          ${seconds}s, sampling every ${sample_secs}s" | tee -a "$summary"
echo "evidence:      $evidence" | tee -a "$summary"
echo "started:       $(date -u +%Y-%m-%dT%H:%M:%SZ)" | tee -a "$summary"

# The runtime is in-process (XRT_MODULE_IPC=OFF): libopenxr_monado.dylib is loaded into the hello_xr process,
# so hello_xr's RSS is the runtime's RSS too. Confirm the dylib is really in there once the process is up.
XR_RUNTIME_JSON="$runtime_json" \
	XRT_MACOS_WINDOWED=1 \
	SIMULATED_ENABLE="$simulated" \
	XRT_COMPOSITOR_FRAME_LOG="$frames" \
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

# Screenshot helper: this fails without Screen Recording permission for the calling process; the failure is
# recorded, never fatal. A window on a monitor is not headset success in any case.
screenshot() {
	name=$1
	err=""
	if err=$(screencapture -x "$evidence/$name.png" 2>&1) && [ -s "$evidence/$name.png" ]; then
		echo "screenshot $name: ok ($evidence/$name.png)" | tee -a "$summary"
	else
		echo "screenshot $name: FAILED (${err:-screencapture produced no image}; likely no Screen Recording permission)" | tee -a "$summary"
	fi
}

echo "t_s,rss_kb,vsz_kb,frames_rendered,frames_presented,alive" >"$memory"
rss_start=""
rss_end=""
rss_peak=0
start_ts=$(date +%s)
elapsed=0
half_done=0
shot_start=0

while :; do
	sleep "$sample_secs"
	now=$(date +%s)
	elapsed=$((now - start_ts))
	if ! alive "$pid"; then
		echo "$elapsed,,,,0" >>"$memory"
		echo "hello_xr exited on its own after ~${elapsed}s (expected ~${seconds}s); see $log" | tee -a "$summary"
		stop_method="already-exited"
		break
	fi
	ps_out=$(ps -o rss= -o vsz= -p "$pid" || true)
	if [ -n "$ps_out" ]; then
		set -- $ps_out
		rss=$1
		vsz=$2
		fc=$(frame_count)
		pc=$(present_count)
		echo "$elapsed,$rss,$vsz,$fc,$pc,1" >>"$memory"
		if [ -z "$rss_start" ]; then
			rss_start=$rss
		fi
		if [ "$rss" -gt "$rss_peak" ]; then
			rss_peak=$rss
		fi
		rss_end=$rss
		if [ "$shot_start" = 0 ] && [ "$elapsed" -ge 8 ]; then
			screenshot window-start
			shot_start=1
		fi
		if [ "$half_done" = 0 ] && [ "$elapsed" -ge $((seconds / 2)) ]; then
			screenshot window-mid
			half_done=1
		fi
	else
		echo "$elapsed,,,,0" >>"$memory"
		echo "hello_xr vanished between samples at ~${elapsed}s; see $log" | tee -a "$summary"
		stop_method="already-exited"
		break
	fi
	if [ "$elapsed" -ge "$seconds" ]; then
		break
	fi
done

stop_hello_xr

# Reap the background job so we get its exit status.
rc=0
wait "$pid" 2>/dev/null || rc=$?

screenshot window-end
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
distinct_layers=$(grep '^W,' "$frames" 2>/dev/null | cut -d, -f5 | sort -u | tr '\n' ' ' || true)
# hello_xr renders one swapchain per eye and submits both views in a single projection layer, so
# layer_count=1 with two "Creating color and depth swapchain" lines is the expected both-eyes signature.
eye_swapchains=$(grep -c "Creating color and depth swapchain" "$log" 2>/dev/null || true)
eye_swapchains=${eye_swapchains:-0}
grep -inE "error|failed|failure" "$log" >"$evidence/errors.txt" 2>/dev/null || true
error_lines=$(grep -c . "$evidence/errors.txt" 2>/dev/null || true)
error_lines=${error_lines:-0}

{
	echo "finished:      $(date -u +%Y-%m-%dT%H:%M:%SZ)"
	echo "exit code:     $rc (stop: $stop_method)"
	echo "frames:        $frames_rendered rendered (W), $frames_presented presented (P) in $frames"
	echo "frame span:    ${frame_span_s:-unknown}s of rendered frames (monotonic ns ${first_frame_ns:-none} to ${last_frame_ns:-none})"
	echo "eyes:          $eye_swapchains eye swapchains created (hello_xr log); distinct W-line layer_count values: ${distinct_layers:-none} (1 = one projection layer carrying both eye views)"
	echo "memory (kb):   start rss ${rss_start:-n/a}, end rss ${rss_end:-n/a}, peak rss ${rss_peak:-n/a}; samples in $memory"
	echo "errors:        $error_lines lines matching error|failed|failure; the lines themselves are in $evidence/errors.txt (read them for context)"
} | tee -a "$summary"
report_headset

# Done-when support: frames must exist, the process must not have died early, and it must exit cleanly
# (a crash inside the final sample interval — after the last sample, before the stop byte — would
# otherwise slip through as a pass with the stop method mislabeled; lead merge-time hardening per the
# WP-08 review). SIGKILL means it had to be forced, which also fails the soak.
status=0
if [ "$frames_rendered" -eq 0 ]; then
	echo "RESULT: FAIL, no rendered frames recorded" | tee -a "$summary"
	status=1
elif [ "$stop_method" = already-exited ] && [ "$elapsed" -lt $((seconds - sample_secs)) ]; then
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
elif [ "$headset" = real ]; then
	echo "RESULT: PASS (the PS VR2 driver ran; the picture was a window on the Mac's display, not in the headset)" | tee -a "$summary"
else
	echo "RESULT: PASS (simulated/monitor evidence: window on the Mac's display, simulated HMD; not headset success)" | tee -a "$summary"
fi
exit "$status"