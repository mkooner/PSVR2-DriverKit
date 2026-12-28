#!/bin/bash
# Copyright 2026, PSVR2-DriverKit contributors
# SPDX-License-Identifier: BSL-1.0
#
# headset-day.sh — the one guided run for the day the cable arrives (WP-11).
#
# Seven steps, in the order the hardware comes up, and an optional eighth:
#   1  port state      WP-05 port-state.sh — is the headset on a port, on the USB bus, is the DP link up?
#   2  display list    WP-05 displays list — does the headset show up as an external display?
#   VR 90, VR 60       the rungs above flat 1080p, tried in this order right after step 2 and only with --real-driver:
#                      4000x2040, both eyes, lens correction on, the PS VR2 driver. The kit goes down one rung only when
#                      macOS doesn't offer the mode, can't set it, the run fails or you say you saw no picture. When a VR
#                      rung works, steps 3, 4, 6 and 7 (the flat 1080p rung) are left out; steps 5 and 8 still run.
#   VR 3200, VR 2000   the same picture in a smaller size, 3200x1632 and 2000x1020 at about 90 Hz, for a Mac whose port can't
#                      send 4000x2040. Tried after VR 60. macOS lists them only if somebody gave it those modes.
#   3  1080p60         WP-05 displays set <id> 1920x1080@60 — the H-03 mode (built-in refused by design)
#   4  desktop picture checks + what you should see: the Mac desktop in the headset (M2-04, the first picture)
#   5  probe           WP-04 psvr2_probe — what does the headset send over USB?
#   6  hello_xr        WP-09 run-on-display.sh — full screen on the headset display, flat, simulated HMD
#   7  real driver     the same with the PS VR2 driver (--headset real): the picture follows the head
#   8  Metal           the last of steps 6 and 7 again, hello_xr drawing with Metal (only with --graphics metal)
# Each step says what the owner should see, saves its log under .refs/headset-day/run-<ts>/, and can
# be repeated: fix a missing piece, re-run the same command — every run gets a fresh log folder and
# every step is idempotent (the only state the kit changes is the headset display's mode: in step 3,
# which `displays restore` puts back (HEADSET_DAY.md explains the save chain), and in a VR rung, which
# puts the earlier mode back itself).
#
# Safety (CLAUDE.md rule 5 and rule 7 — binding, restated in every run):
# - NEVER scans USB GET reports: report 0x80 hangs the headset. The kit only runs tools that are
#   allow-listed themselves: the probe asks for report 0x81 only and refuses 0x80; the PS VR2 driver
#   (the VR rungs, steps 7 and 8) asks for 0x81 and 0x8f only, which its tests check; port-state.sh
#   only reads the IORegistry; the displays tool changes external display modes and refuses the
#   built-in screen (WP-05 interlock, which the kit also enforces on --display-id).
# - The VR rungs, step 7, and step 8 when --real-driver is given too, are the ONLY steps that send the headset settings (brightness, LED detector, camera mode, eye
#   tracking off, room pictures): docs/macos-port/reports/WP-15.md lists every one with its source line.
#   Without --real-driver none of them runs. Steps 1-6 send none, and step 8 without --real-driver sends none.
# - NEVER writes 12 V to a Mac port controller: the kit makes no port-controller writes of any kind.
# - NEVER hand-wires 12 V.
# - Opens no device beyond what the existing tools already do: the kit orchestrates and adds no
#   device access of its own. system_profiler / ioreg / pgrep are system-information reads.
# - No serial numbers or personal data in any file or log: port-state.sh and displays are
#   whitelisted; system_profiler output is filtered for serial lines; probe recordings hold raw
#   bytes of partly unknown meaning and stay in the gitignored .refs/ folder — do not publish them.
#
# Usage:
#   macos/headset-day.sh [--diagnose] [--real-driver] [--graphics vulkan|metal] [--probe-seconds N]
#                        [--hello-seconds N] [--display-id N] [--start-at RUNG] [--only RUNG]
#
#   --real-driver    also run the VR rungs and step 7, which send the headset settings (the list is in reports/WP-15.md).
#                    Without it the kit leaves them out. Use it only once you have agreed to that list.
#   --start-at       the rung to begin with: 90 (the default), 60, 3200, 2000 or 1080 (flat, as steps 3 to 7).
#   --only           this rung and no other; a VR rung that doesn't work then ends the run with 19.
#   --graphics       what hello_xr draws with. vulkan (the default): steps 6 and 7. metal: the same steps with
#                    Vulkan first, then also step 8 with Metal: with the PS VR2 driver if --real-driver is
#                    given, else with the simulated head. If the runtime or hello_xr was built without
#                    Metal, the kit says so and starts nothing.
#   --diagnose       run every step even after one stops at a missing piece, then print a summary.
#                    This is the dry-run proof mode: on a Mac with no headset, every step stops at
#                    its own missing piece with its own message, and the summary lists them all.
#   --probe-seconds  probe listen time, 1-3600 (default 60).
#   --hello-seconds  full-screen hello_xr run length, 1-3600 (default 60; M2-05's evidence wants 600).
#   --display-id     the headset's display ID (step 2's list). Without it the kit picks the single
#                    external display. The built-in screen is refused (headset-day rule).
#
# Exit codes: 0 = all steps OK. 1 = the kit itself failed (a tool would not build, unexpected).
#   Also 1: --graphics metal, but the runtime or hello_xr was built without Metal (nothing was started).
#   2 = usage. 11-17 = the guided run stopped at the missing piece (or failure) of step 1-7.
#   18 = only step 8 (Metal) stopped or failed; every step before it was OK and its result stands.
#   19 = --only named a VR rung and it was not shown (skipped, not offered, failed, or no picture).
#   A VR rung that doesn't work is not an error otherwise: the kit goes on to the next.
#   Step 7 stops at a headset that is not on USB; it never goes on with the simulated one.
#   In --diagnose mode: 0 if every step was OK, else 1 with the summary.
#
# Evidence levels (rule 4): a dry run on a headset-less Mac is SOFTWARE-ONLY proof — it proves the
# kit detects each missing piece and says so clearly; it proves nothing about the headset. The live
# steps are headset day; the aggregated "confirm on hardware" checklist they feed lives in
# docs/macos-port/HEADSET_DAY.md. A window on a Mac monitor is not headset success.
#
# The hello_xr steps (6 to 8) need a runtime built with -DXRT_MACOS_METAL_HANDLES=ON (WP-06 Decision 8:
# the FD fallback needs VK_KHR_EXTERNAL_MEMORY_FD, which MoltenVK lacks). The kit NEVER builds it
# itself — that is a 15-20 minute build under the build lock, the owner's/lead's call (HEADSET_DAY.md
# "Before you start" has the exact command). If the build is missing, they stop with the command.
set -euo pipefail

usage() { sed -n '5,83s/^# \{0,1\}//p' "$0"; }

here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
# This script lives in macos/, one level below the repository root.
root=$(cd "$here/.." && pwd)
# The main checkout, not this worktree: from a worktree, "$root/.." would be .claude/worktrees/.
common=$(cd "$(git -C "$root" rev-parse --path-format=absolute --git-common-dir)" && pwd)
main_root=$(dirname "$common")
sdk_root=$(cd "$main_root/.." && pwd)

diagnose=0
real_driver=0
graphics=vulkan
probe_seconds=60
hello_seconds=60
display_id=""
start_at=90
only=""

while [ $# -gt 0 ]; do
	case "$1" in
	--diagnose) diagnose=1 ;;
	--real-driver) real_driver=1 ;;
	--probe-seconds | --hello-seconds | --display-id | --graphics | --start-at | --only)
		[ $# -ge 2 ] || { echo "$1 needs a value" >&2; exit 2; }
		case "$1" in
		--probe-seconds) probe_seconds=$2 ;;
		--hello-seconds) hello_seconds=$2 ;;
		--display-id) display_id=$2 ;;
		--graphics) graphics=$2 ;;
		--start-at) start_at=$2 ;;
		--only) only=$2 ;;
		esac
		shift
		;;
	-h | --help) usage; exit 0 ;;
	*) echo "unknown option: $1" >&2; usage >&2; exit 2 ;;
	esac
	shift
done

case "$graphics" in
vulkan) metal=0 ;;
metal) metal=1 ;;
*) echo "--graphics takes vulkan or metal, not '$graphics'" >&2; exit 2 ;;
esac
case "$start_at" in 90 | 60 | 3200 | 2000 | 1080) ;; *) echo "--start-at takes 90, 60, 3200, 2000 or 1080, not '$start_at'" >&2; exit 2 ;; esac
case "$only" in '' | 90 | 60 | 3200 | 2000 | 1080) ;; *) echo "--only takes 90, 60, 3200, 2000 or 1080, not '$only'" >&2; exit 2 ;; esac
[ -z "$only" ] || start_at=$only
case "$probe_seconds" in '' | *[!0-9]*) echo "--probe-seconds wants an integer" >&2; exit 2 ;; esac
case "$hello_seconds" in '' | *[!0-9]*) echo "--hello-seconds wants an integer" >&2; exit 2 ;; esac
if [ -n "$display_id" ]; then
	case "$display_id" in *[!0-9]*) echo "--display-id wants an integer" >&2; exit 2 ;; esac
fi
[ "$probe_seconds" -ge 1 ] && [ "$probe_seconds" -le 3600 ] || { echo "--probe-seconds: 1-3600" >&2; exit 2; }
[ "$hello_seconds" -ge 1 ] && [ "$hello_seconds" -le 3600 ] || { echo "--hello-seconds: 1-3600" >&2; exit 2; }

[ "$(uname -s)" = Darwin ] || { echo "headset-day.sh is for macOS" >&2; exit 1; }

# --- tooling ------------------------------------------------------------------------------------
displays_tool="$root/macos/tools/displays/build/displays"
probe_bin="$root/macos/tools/psvr2_probe/build/psvr2_probe"
runtime_json=${XR_RUNTIME_JSON:-$root/build-macos-metal/openxr_monado-dev.json}
hello_xr=${HELLO_XR_BIN:-$sdk_root/openxr-sdk-source/build/src/tests/hello_xr/hello_xr}

# --graphics metal needs a runtime and a hello_xr that were both built with Metal; hello_xr's help text lists Metal either
# way. One that isn't there at all is left to step 6, which says how to build it.
if [ "$metal" = 1 ] && [ -f "$runtime_json" ]; then
	runtime_lib=$(plutil -extract runtime.library_path raw -o - "$runtime_json" 2>/dev/null) || runtime_lib=""
	case "$runtime_lib" in /*) ;; *) runtime_lib="$(dirname "$runtime_json")/$runtime_lib" ;; esac
	if ! grep -q XR_KHR_metal_enable "$runtime_lib" 2>/dev/null; then
		echo "NO METAL IN THE RUNTIME: --graphics metal was asked for, but this runtime was built without it:" >&2
		echo "  $runtime_lib" >&2
		echo "Nothing was started. Build it with Metal:" >&2
		echo "  macos/tools/with-build-lock.sh macos/build-macos.sh --build-dir \"\$PWD/build-macos-metal\" -- -DBUILD_TESTING=OFF -DXRT_MACOS_METAL_HANDLES=ON" >&2
		echo "or run the kit without --graphics metal." >&2
		exit 1
	fi
fi
if [ "$metal" = 1 ] && [ -x "$hello_xr" ] && ! grep -q XR_KHR_metal_enable "$hello_xr"; then
	echo "NO METAL IN HELLO_XR: --graphics metal was asked for, but this hello_xr was built without it:" >&2
	echo "  $hello_xr" >&2
	echo "Nothing was started. Build it again with macos/tools/build-hello-xr.sh, or run the kit without --graphics metal." >&2
	exit 1
fi

# --- the run folder: fresh per invocation, gitignored (.refs/ in .git/info/exclude) --------------
run_dir="$root/.refs/headset-day/run-$(date +%Y%m%d-%H%M%S)"
mkdir -p "$run_dir"
status_file="$run_dir/status.txt"
: >"$status_file"

# --- step state (scalars only: this must run on the system bash 3.2) ----------------------------
headset_display_id=""
mode_set_ok=0
metal_rc=0
list_log="$run_dir/02-displays-list.log" # the newest list of displays
vr_rung=""     # 90, 60, 3200 or 2000 once that rung has worked
vr_seen=""     # what its wearer answered: yes, or nothing when nobody answered
mode_back=1    # 0 when the display was left in another mode than before a VR rung
vr_mode=""     # the mode of the rung, as macOS offers it: 4000x2040@89.91
step_msg=""
child_pid=""

cleanup() {
	# Belt and braces: the long-running children (probe, run-on-display.sh) handle signals and
	# traps themselves — run-on-display.sh restores the display mode on every exit path. If the
	# kit is killed by something that is not the terminal, stop the child so nothing is left
	# running (a full-screen window that outlives its script is the failure mode WP-09 forbids).
	if [ -n "$child_pid" ] && kill -0 "$child_pid" 2>/dev/null; then
		echo "stopping the running step (pid $child_pid)..."
		kill -TERM "$child_pid" 2>/dev/null || true
		# The runner notices after its current sample (5 s) and then gives hello_xr time to shut the headset
		# down; killing the runner sooner would leave hello_xr running.
		for _ in $(seq 40); do
			kill -0 "$child_pid" 2>/dev/null || break
			sleep 1
		done
		if kill -0 "$child_pid" 2>/dev/null; then
			kill -KILL "$child_pid" 2>/dev/null || true
		fi
	fi
}
trap cleanup EXIT
# Stopped after step 4 set the headset's mode: nothing else says how to get the old one back.
interrupted() {
	if [ "$mode_set_ok" = 1 ]; then echo "Stopped. To put the display's mode back: $displays_tool restore"; fi
	exit "$1"
}
trap 'interrupted 130' INT
trap 'interrupted 143' TERM

usb2=0 # step 1 found the headset on a USB 2 link

note() { printf 'step %s: %s\n' "$1" "$2" >>"$status_file"; }

# --- step 0: pre-flight (not numbered; a failure here is a kit failure, exit 1) ------------------
preflight() {
	echo "With the video cable and the headset's USB both ports of this Mac are taken: it runs on battery. Charge it first."
	{
		echo "headset-day run: $(date -u +%Y-%m-%dT%H:%M:%SZ)"
		echo "macOS: $(sw_vers -productVersion 2>/dev/null || echo unknown)"
		echo "tree: $root ($(git -C "$root" describe --always --dirty 2>/dev/null || echo unknown))"
		echo "mode: $([ "$diagnose" = 1 ] && echo diagnose || echo guided)"
		echo "options: --probe-seconds $probe_seconds --hello-seconds $hello_seconds${display_id:+ --display-id $display_id} --start-at $start_at${only:+ --only $only}$([ "$real_driver" = 1 ] && echo " --real-driver")"
		echo "headset present: unknown until step 1 (this file records no hardware state by itself)"
	} >"$run_dir/00-run-info.txt"

	# Build the two light tools if missing, the displays tool also when its source is newer (WP-21 changed how it sets a mode). These are seconds-long compiles of single programs,
	# not heavy Monado builds: CLAUDE.md rule 8 scopes the build lock to heavy builds, so no lock.
	if [ ! -x "$displays_tool" ] || [ -n "$(find "$root/macos/tools/displays/Sources" -newer "$displays_tool" 2>/dev/null)" ]; then
		echo "building the displays tool (seconds)..."
		if ! sh "$root/macos/tools/displays/build.sh" >"$run_dir/00-build-displays.log" 2>&1; then
			echo "the displays tool failed to build; see $run_dir/00-build-displays.log" >&2
			exit 1
		fi
	fi
	if [ ! -x "$probe_bin" ]; then
		echo "building the USB probe (seconds)..."
		if ! make -C "$root/macos/tools/psvr2_probe" >"$run_dir/00-build-probe.log" 2>&1; then
			echo "the probe failed to build; see $run_dir/00-build-probe.log" >&2
			exit 1
		fi
	fi

	# GAV rec 9 (audit/gav-learnings.md): only one process can claim the headset. Informational —
	# the list of app names is a heuristic, not a guarantee.
	holders=$(pgrep -fl 'steamvr|SteamVR|gav-psvr2|psvr2-player|monado-service' 2>/dev/null || true)
	if [ -n "$holders" ]; then
		echo "NOTE: processes that could hold the headset are running (only one process can claim"
		echo "it — GAV rec 4; close other PS VR2 apps before the probe step):"
		echo "$holders"
	fi
}

# --- step 1: port state -------------------------------------------------------------------------
step1_port_state() {
	local log="$run_dir/01-port-state.log"
	echo "Runs macos/tools/port-state.sh (read-only IORegistry report; no writes, no sudo)."
	echo "Should see with the headset connected and powered: 'Identity over USB-PD' with vendor"
	echo "0x054C / product 0x0CDE, HPDAsserted=Yes with a link, and"
	echo "'Headset (054c:0cde) on USB: present'."
	local rc=0
	bash "$root/macos/tools/port-state.sh" >"$log" 2>&1 || rc=$?
	if [ "$rc" -ne 0 ]; then
		step_msg="port-state.sh exited $rc (ioreg missing?)"
		echo "STEP 1 FAILED: port-state.sh exited $rc; see $log" >&2
		return 3
	fi

	local usb_state identity_headset
	usb_state=$(grep -m1 "Headset (054c:0cde) on USB:" "$log" | awk '{print $NF}' || true)
	identity_headset=$(grep -c 'VendorID" = 1356' "$log" || true)

	if [ "$usb_state" = present ]; then
		echo "PASS: the headset is on the USB bus (054c:0cde). Log: $log"
		# GAV pre-claim check 1 (rec 9): the Link Speed, before anything claims the device.
		# Serial lines are filtered out (rule 7); only the headset's block is kept.
		local sp="$run_dir/01-link-speed.log" speed=""
		{ system_profiler SPUSBHostDataType; system_profiler SPUSBDataType; } 2>/dev/null | grep -vi serial | grep -B2 -A14 -i "0x054c" >"$sp" 2>/dev/null || true
		speed=$(grep -oE "(Up to )?[0-9.]+ (Mb|Gb)/s" "$sp" | head -1 || true)
		if [ -n "$speed" ]; then
			echo "Link Speed (system_profiler, headset block): $speed — log: $sp"
			case "$speed" in
			*"12 Mb/s"*)
				usb2=1
				echo "NOTE: 12 Mbit/s, a USB 2 link. EXPECTED on this Mac when the video cable is in port 1 and the"
				echo "headset's USB in port 2, which is USB 2 only: NOT a reason to stop. The picture doesn't depend"
				echo "on it. The view follows your head by the headset's own position, a little less smoothly."
				echo "Missing: motion sensor, wear sensor, function button, lens dial, cameras, eyes."
				echo "Only if the headset's USB is in a USB 3 port is this a bad plug-in: then plug it in again."
				;;
			esac
		else
			echo "NOTE: no Link Speed line found for the headset in system_profiler; see $sp."
			echo "The probe (step 5) reports the USB speed independently (libusb_get_device_speed)."
		fi
		step_msg="headset on the USB bus${speed:+, Link Speed $speed}"
		return 0
	fi

	if [ "$identity_headset" != 0 ]; then
		step_msg="H-01 state: the headset answers USB-PD but stays off (no 12 V)"
		echo
		echo "STEP 1 MISSING PIECE: the headset answers over USB-PD (vendor 0x054C) but is NOT on"
		echo "the USB bus and no DisplayPort hot-plug is asserted. That is the H-01 state, measured"
		echo "2026-12-25 (audit/hardware-12v.md): the video/data agreement works but the headset"
		echo "stays off — very likely missing 12 V. That is what the 12 V board (H-05…H-07,"
		echo "docs/macos-port/hardware/) is for. With the Sony adapter and its power supply the"
		echo "headset should enumerate; if it still does not, the power path is the blocker, not"
		echo "the cable. Log: $log"
		return 2
	fi

	step_msg="no sign of the headset on any port (no identity, no USB device, no hot-plug)"
	echo
	echo "STEP 1 MISSING PIECE: no sign of the headset on any port — nothing answered USB-PD, the"
	echo "bus shows no headset, no hot-plug is asserted. Missing piece: the cable path (Mac →"
	echo "USB-C→DisplayPort cable → Sony adapter → headset) or the adapter's power supply."
	echo "Check: the cable seated at both ends, the adapter's PSU plugged in, the adapter's USB-C"
	echo "plug fully home. Then re-run: macos/headset-day.sh (every step is repeatable)."
	echo "Log: $log"
	return 2
}

# --- step 2: display list -----------------------------------------------------------------------
step2_display_list() {
	local log="$run_dir/02-displays-list.log"
	echo "Runs the WP-05 displays tool (list only; changes nothing)."
	echo "Should see: a 'Display N (external)' line for the headset, with its vendor/model (hex),"
	echo "its modes, and its current mode. A PS VR2 may carry the GAV signature — vendor 0x4DD9"
	echo "('SNY') or a 4000-pixel-wide mode — 'looks like', never identity."
	local rc=0
	"$displays_tool" list >"$log" 2>&1 || rc=$?
	cat "$log"
	if [ "$rc" -ne 0 ]; then
		step_msg="displays list exited $rc"
		echo "STEP 2 FAILED: displays list exited $rc" >&2
		return 3
	fi

	# The built-in interlock, also enforced here (the displays tool refuses it too, exit 3).
	if [ -n "$display_id" ] && grep -q "^Display $display_id (built-in)" "$log"; then
		step_msg="--display-id $display_id is the built-in screen; refused (headset-day rule)"
		echo
		echo "STEP 2: --display-id $display_id is the BUILT-IN screen. The built-in screen is never"
		echo "touched (WP-05 interlock; headset-day rule). Pass the headset's external display ID."
		return 2
	fi
	if [ -n "$display_id" ] && ! grep -q "^Display $display_id " "$log"; then
		step_msg="--display-id $display_id is not in the current display list"
		echo
		echo "STEP 2: --display-id $display_id is not in the current display list. Re-check step 1"
		echo "and the list above, then re-run with the right ID (or no --display-id)."
		return 2
	fi

	local ext_ids n
	ext_ids=$(sed -nE 's/^Display ([0-9]+) \(external\).*/\1/p' "$log" || true)
	n=$(printf '%s\n' "$ext_ids" | grep -c . || true)
	if [ "$n" -eq 0 ]; then
		step_msg="no external display (the headset's DisplayPort output is not a display)"
		echo
		echo "STEP 2 MISSING PIECE: no external display. The headset's DisplayPort output is not"
		echo "showing up as a display. Missing piece: the DisplayPort link — check step 1's log for"
		echo "HPD/link state, the adapter and its power, and H-03 (whether the headset's current"
		echo "firmware offers a mode this Mac can drive; the headset may stay dark until 1080p60 is"
		echo "confirmed). Then re-run. Log: $log"
		return 2
	fi
	if [ "$n" -gt 1 ] && [ -z "$display_id" ]; then
		step_msg="$n external displays; the headset's ID is not unique"
		echo
		echo "STEP 2: $n external displays found — the kit will not guess which one is the headset."
		echo "Identify it in the list above (GAV signature: vendor 0x4DD9 or a 4000-pixel-wide mode)"
		echo "and re-run with --display-id N."
		return 2
	fi

	if [ -n "$display_id" ]; then
		headset_display_id=$display_id
	else
		headset_display_id=$(printf '%s\n' "$ext_ids" | head -1)
	fi
	if grep -q "WARNING" "$log"; then
		echo
		echo "NOTE: a mirroring warning is in the list above. A mirrored display cannot carry"
		echo "per-eye stereo and the desktop is not extended; System Settings > Displays >"
		echo "Arrange, set the headset to Extended. (The flat 1080p picture still works mirrored —"
		echo "this is a warning, not a stop.)"
	fi
	echo
	echo "PASS: headset display id $headset_display_id (external). Log: $log"
	step_msg="headset display id=$headset_display_id"
	return 0
}

# --- step 3: 1080p60 ----------------------------------------------------------------------------
step3_set_mode() {
	if [ -z "$headset_display_id" ]; then
		step_msg="no headset display to set a mode on (step 2 found none)"
		echo
		echo "STEP 3 MISSING PIECE: no headset display ID (step 2 found none). There is nothing to"
		echo "set a mode on. Fix steps 1-2 first (cable, adapter power, H-03), then re-run."
		return 2
	fi
	echo "Runs the WP-05 displays tool: displays set $headset_display_id 1920x1080@60"
	echo "(external displays only; this login only; the previous mode is saved for restore)."
	echo "Should see: 'display $headset_display_id set to 1920x1080 @ 60 Hz' followed by"
	echo "'actual mode after set: 1920x1080 @ 60 Hz' (the read-back; exit 7 means it did not stick)."

	# Pre-check against the list step 2 saved: is 1920x1080 offered at all? (H-03.)
	local section="$run_dir/03-headset-modes.log"
	awk -v id="$headset_display_id" '
		$0 ~ "^Display " id "( |$)" { p = 1; print; next }
		/^Display [0-9]/ { p = 0 }
		p' "$list_log" >"$section" 2>/dev/null || true
	if [ ! -s "$section" ]; then
		step_msg="could not re-read the headset's mode list from step 2's log"
		echo
		echo "STEP 3: could not re-read display $headset_display_id's modes from step 2's log"
		echo "($list_log). Re-run the kit (step 2 re-lists); if it persists,"
		echo "the list format changed — report it."
		return 2
	fi
	if ! grep -qE "1920x1080 @ " "$section" 2>/dev/null; then
		step_msg="the headset does not offer 1920x1080 (H-03 = NO)"
		echo
		echo "STEP 3 MISSING PIECE: 1920x1080 is not in the headset's mode list — H-03 = NO on the"
		echo "current firmware. The modes it offers (from step 2's list):"
		grep -E "@ .*Hz" "$section" 2>/dev/null || sed -n '2,$p' "$section"
		echo "Do NOT force a mode that is not offered. Next: H-03b (TASKS.md) — compare the"
		echo "DisplayPort AUX board with a reduced-rate mode. Log: $section"
		return 2
	fi

	local log="$run_dir/03-set-mode.log" rc=0
	if grep -qx "  current: 1920x1080 @ 60 Hz" "$section"; then
		# Setting it again would save this mode as the one to go back to.
		echo "display $headset_display_id is at 1920x1080 @ 60 Hz already; nothing changed." >"$log"
	else
		"$displays_tool" set "$headset_display_id" 1920x1080@60 >"$log" 2>&1 || rc=$?
	fi
	cat "$log"
	case "$rc" in
	0)
		mode_set_ok=1
		echo
		echo "PASS: 1920x1080@60 set and read back. Log: $log"
		echo "Should see: the headset's screen at 1080p60 (System Settings > Displays shows the"
		echo "mode). When you are done with the headset for good: $displays_tool restore"
		echo "(HEADSET_DAY.md explains the save chain: each set saves the then-current mode)."
		step_msg="1920x1080@60 set and read back on display $headset_display_id"
		return 0
		;;
	2)
		step_msg="display $headset_display_id is gone (displays set exit 2)"
		echo
		echo "STEP 3: display $headset_display_id is no longer there (exit 2) — it went away between"
		echo "steps (unplug? power event?). Check the cable and the adapter, then re-run."
		return 2
		;;
	3)
		step_msg="the tool refused display $headset_display_id (exit 3) — external displays are never refused"
		echo
		echo "STEP 3 FAILED: the displays tool refused display $headset_display_id (exit 3). External"
		echo "displays are never refused; the built-in interlock should not have triggered. This is"
		echo "unexpected — read $log and report it (do not work around the refusal)."
		return 3
		;;
	4)
		step_msg="mode not offered (displays set exit 4) — contradicts the list"
		echo
		echo "STEP 3: the tool says 1920x1080@60 is not offered (exit 4), though step 2's list"
		echo "showed it. The list may be stale — re-run the kit (step 2 re-lists) and report the"
		echo "contradiction if it persists."
		return 2
		;;
	5)
		step_msg="CoreGraphics error (displays set exit 5)"
		echo
		echo "STEP 3 FAILED: CoreGraphics error (exit 5); see $log. Report it — this tool's mode"
		echo "switch is the path WP-05 flagged as not hardware tested on macOS 26."
		return 3
		;;
	7)
		mode_set_ok=0
		step_msg="mode did not stick (displays set exit 7): macOS accepted the call but reports a different mode"
		echo
		echo "STEP 3: the mode did not stick (exit 7): macOS accepted the call but the display now"
		echo "reports a different mode. This is exactly the untested path WP-05 flagged (the"
		echo "CGDisplaySetDisplayMode API is deprecated). Check System Settings > Displays, note"
		echo "what the headset actually shows, and re-run; in --diagnose mode the run continues."
		return 2
		;;
	*)
		step_msg="displays set exited $rc (unexpected)"
		echo "STEP 3 FAILED: displays set exited $rc; see $log" >&2
		return 3
		;;
	esac
}

# --- step 4: desktop picture --------------------------------------------------------------------
step4_desktop_picture() {
	if [ -z "$headset_display_id" ]; then
		step_msg="no headset display to check (step 2 found none)"
		echo
		echo "STEP 4 MISSING PIECE: no headset display to check. Fix steps 1-2 first, then re-run."
		return 2
	fi
	echo "Re-lists the displays (read-only) and checks what the script can check: the headset"
	echo "display is online, has a readable current mode, and is not mirroring."
	local log="$run_dir/04-desktop-check.log" rc=0
	"$displays_tool" list >"$log" 2>&1 || rc=$?
	if [ "$rc" -ne 0 ]; then
		step_msg="displays list exited $rc"
		echo "STEP 4 FAILED: displays list exited $rc" >&2
		return 3
	fi
	local section="$run_dir/04-headset-section.log"
	awk -v id="$headset_display_id" '
		$0 ~ "^Display " id "( |$)" { p = 1; print; next }
		/^Display [0-9]/ { p = 0 }
		p' "$log" >"$section" 2>/dev/null || true
	if [ ! -s "$section" ]; then
		step_msg="display $headset_display_id is no longer listed (gone?)"
		echo
		echo "STEP 4: display $headset_display_id is no longer listed — it went away. Check the"
		echo "cable and the adapter's power, then re-run."
		return 2
	fi
	cat "$section"
	if grep -q "current: unknown" "$section"; then
		echo
		echo "NOTE: the display has no readable current mode. The runtime would refuse to start"
		echo "full screen on it (WP-09's 'no readable mode' path — itself a confirm-on-hardware"
		echo "item). Check System Settings > Displays."
	fi
	if grep -q "WARNING" "$section"; then
		echo
		echo "NOTE: this display is mirroring another (see the warning above). The desktop picture"
		echo "still shows, but it is mirrored, not extended; System Settings > Displays > Arrange,"
		echo "set Extended (GAV: a mirrored headset cannot carry per-eye stereo)."
	fi
	echo
	echo "PASS (script checks): display $headset_display_id is online with a current mode. Log: $section"
	echo
	echo "What only YOU can see (the script cannot look into the headset): the Mac desktop should"
	echo "appear in the headset — a flat 1080p screen that follows your head. That following is the"
	echo "headset's own, not VR: this is M2-04, the first picture, and the milestone's whole point."
	echo "If you see black or nothing: check the mode (step 3), check mirroring (Extended, not"
	echo "Mirror), reseat the cable, then re-run the kit — every step is repeatable."
	echo
	echo "M2-04 evidence when you see it: a photo of the lenses (a person sees it in both eyes),"
	echo "the mode (step 3's log), and dprx_status (step 5's probe summary). A window on a Mac"
	echo "monitor is not headset success (rule 4)."
	step_msg="script checks passed; the picture itself is a human check (M2-04)"
	return 0
}

# --- step 5: probe ------------------------------------------------------------------------------
step5_probe() {
	echo "Runs the WP-04 probe: --seconds $probe_seconds --record (allow-list: report 0x81 only;"
	echo "it refuses 0x80 and sends no settings; Ctrl-C stops it cleanly)."
	echo "Should see in its summary: USB speed (5 Gb/s, or 12 Mbit/s in the Mac's USB 2 port), interfaces 3 and 7, dprx_status,"
	echo "dp_frame_cnt, SLAM and IMU rates."
	local log="$run_dir/05-probe.log" rec="$run_dir/05-probe-raw.bin" rc=0
	"$probe_bin" --seconds "$probe_seconds" --record "$rec" >"$log" 2>&1 &
	child_pid=$!
	wait "$child_pid" 2>/dev/null || rc=$?
	child_pid=""
	if [ "$rc" -eq 0 ]; then
		cat "$log"
		echo
		echo "PASS: the probe ran for ${probe_seconds}s. Log: $log; recording: $rec (do not publish"
		echo "the recording — raw bytes of partly unknown meaning, WP-04)."
		echo "Read with the caveats: a running dp_frame_cnt is not proof of a picture, and the"
		echo "meanings of dprx_status are the driver's guesses (WP-04)."
		if [ "$usb2" = 1 ]; then
			echo "On USB 2 (step 1): no data on interface 7 and the warning about 12 Mbit/s are expected; only"
			echo "the positions (SLAM) count. 'Packets came, but none that we understand' would be news: two"
			echo "positions in one packet. The driver is ready for that; send the log to the lead."
		fi
		echo "The driver notes SLAM waits for the headset to be worn: run this step once NOT worn,"
		echo "then wear the headset and re-run the kit for the worn run."
		step_msg="probe ran ${probe_seconds}s; recording saved (not for publication)"
		return 0
	fi
	cat "$log" || true
	case "$rc" in
	2)
		step_msg="no headset on USB (probe exit 2)"
		echo
		echo "STEP 5 MISSING PIECE: the probe found no headset on USB (exit 2). If step 1 passed,"
		echo "the headset dropped off the bus between steps — reseat the cable, check the adapter's"
		echo "power supply, then re-run."
		;;
	3)
		step_msg="headset found but could not be opened (probe exit 3)"
		echo
		echo "STEP 5: the headset was found but could not be opened (exit 3). On macOS, opening can"
		echo "succeed while another program holds the headset and the refusal comes when claiming an"
		echo "interface (WP-04); GAV rec 4: cold claim failure means another program holds it."
		echo "Close other PS VR2 apps (the pre-flight note above lists suspects) and re-run."
		;;
	4)
		step_msg="headset or a stream went away during the run (probe exit 4)"
		echo
		echo "STEP 5: the headset or one of its streams went away during the run (exit 4) — an"
		echo "unplug or a power event. Check the cable and the adapter's supply, then re-run."
		;;
	*)
		step_msg="probe exited $rc (unexpected)"
		echo "STEP 5 FAILED: the probe exited $rc; see $log" >&2
		return 3
		;;
	esac
	return 2
}

# --- steps 6 to 8: hello_xr on the headset -----------------------------------------------------
# --- the VR rungs ------------------------------------------------------------------------------
# No USB command for a VR mode is known: the headset takes it from the picture it is sent (audit/linux-driver.md 4.1).
# The lens correction and the head position come from the PS VR2 driver, so without it there is no VR rung.

# The size and the rate of a rung, and what to call it.
rung_size() { case "$1" in 3200) echo 3200x1632 ;; 2000) echo 2000x1020 ;; *) echo 4000x2040 ;; esac; }
rung_hz() { case "$1" in 60) echo 60 ;; *) echo 90 ;; esac; }
rung_name() { case "$1" in 3200 | 2000) echo "VR at 90 Hz in $(rung_size "$1")" ;; *) echo "VR at $1 Hz" ;; esac; }
rung_after() { case "$1" in 90) echo 60 ;; 60) echo 3200 ;; 3200) echo 2000 ;; *) echo 1080 ;; esac; }

# The rate if the runner's evidence says the window filled a display of size $3 at about $2 Hz; else nothing.
vr_mode_was() {
	sed -nE "s/^mode line:.* mode: $3 @ ([0-9.]+) Hz.* window extent $3.*/\\1/p" "$1" 2>/dev/null |
		awk -v want="$2" '$1 - want <= 0.5 && want - $1 <= 0.5 { print; exit }'
}

vr_rung_run() {
	local rung=$1 hz size
	hz=$(rung_hz "$rung")
	size=$(rung_size "$rung")
	if [ "$real_driver" != 1 ]; then
		step_msg="skipped, it needs the PS VR2 driver and --real-driver was not given"
		echo "SKIPPED: the lens correction and the head position come from the PS VR2 driver, and without them this is"
		echo "no VR picture. The driver sends the headset the settings listed in docs/macos-port/reports/WP-15.md, so the"
		echo "kit never starts it by itself. Once you have agreed to that list, run the kit again with --real-driver."
		return 4
	fi
	if [ -z "$headset_display_id" ]; then
		step_msg="no headset display (step 2 found none)"
		echo "MISSING PIECE: no headset display ID (step 2 found none), so there is no mode to look for."
		return 2
	fi

	# What does macOS offer? `displays set` would take the nearest rate, so the kit asks only for one that is in the list.
	local section="$run_dir/vr$rung-modes.log" rates rate
	awk -v id="$headset_display_id" '
		$0 ~ "^Display " id "( |$)" { p = 1; print; next }
		/^Display [0-9]/ { p = 0 }
		p' "$list_log" >"$section"
	rates=$(sed -nE "s/^ +\\*? *$size @ ([0-9.]+) Hz.*/\\1/p" "$section")
	rate=$(printf '%s\n' "$rates" | awk -v want="$hz" 'NF && $1 - want <= 0.5 && want - $1 <= 0.5 { print; exit }')
	if [ -z "$rate" ]; then
		if [ -n "$rates" ]; then
			step_msg="macOS offers $size only at $(printf '%s' "$rates" | tr '\n' ' ' | sed 's/ $//; s/ /, /g') Hz"
		else
			step_msg="macOS does not offer $size at any rate"
		fi
		echo "NOT OFFERED: $step_msg. Everything it offers for this display:"
		grep -E '@ .*Hz' "$section" || true
		if [ "$size" != 4000x2040 ]; then
			echo "The headset does not advertise $size, so this is expected. What is missing: macOS must be given that mode,"
			echo "for example with BetterDisplay's EDID override, which needs the owner's yes. The numbers to enter are in"
			echo "docs/macos-port/audit/vr-modes-on-macos.md. The kit installs nothing and changes no system setting for it."
		elif [ "$hz" = 60 ]; then
			echo "The headset does not advertise 60 Hz, so this is expected. What it would take:"
			echo "docs/macos-port/audit/vr-modes-on-macos.md. The kit changes no system setting for it."
		else
			echo "The headset does advertise 89.91 Hz. This says what macOS offers with this Mac, cable, adapter and headset"
			echo "firmware, not which of them is the reason. List: $section"
		fi
		return 5
	fi
	vr_mode="$size@$rate"

	echo "macOS offers $size at $rate Hz. Sets it, runs hello_xr for ${hello_seconds}s with the REAL PS VR2 driver, then puts the"
	echo "earlier mode back. The driver takes the headset's USB interfaces and sends it settings (the list:"
	echo "docs/macos-port/reports/WP-15.md). Wear the headset in a lit room: without a head position from it the app"
	echo "draws nothing."
	echo "Look for: cubes with depth, the same scene in both eyes, straight edges out to the sides, and cubes that stay"
	echo "where they are in the room while you turn your head. Afterwards the kit asks whether you saw a picture."
	echo "running (Ctrl-C stops it and restores the mode)..."
	local log="$run_dir/vr$rung-run-on-display.log" rc=0 why="" was
	bash "$root/macos/run-on-display.sh" --display-id "$headset_display_id" --seconds "$hello_seconds" --evidence "$run_dir/vr$rung-hello-xr" \
		--headset real --no-flat --set-mode "$vr_mode" --refresh-hz "$rate" --panel-size "$size" >"$log" 2>&1 &
	child_pid=$!
	wait "$child_pid" 2>/dev/null || rc=$?
	child_pid=""
	cat "$log"
	# The next rung goes by what the display is and offers now.
	if "$displays_tool" list >"$run_dir/vr$rung-list-after.log" 2>&1; then
		list_log="$run_dir/vr$rung-list-after.log"
	fi
	local before after
	before=$(grep -m1 '^  current: ' "$section" || true)
	after=$(awk -v id="$headset_display_id" '$0 ~ "^Display " id "( |$)" { p = 1; next } /^Display [0-9]/ { p = 0 } p && /^  current: / { print; exit }' "$list_log")
	if [ "$before" != "$after" ]; then
		mode_back=0
		echo "NOTE: the display's mode was not put back. Before:${before:- unknown}. Now:${after:- unknown}. System Settings > Displays."
	fi

	if [ "$rc" -eq 3 ]; then
		why="the headset is not on USB, so the driver was not started"
	elif [ "$rc" -ne 0 ]; then
		why=$(sed -nE 's/^displays set failed \(exit ([0-9]+)\).*/macOS offered the mode but it could not be set (displays exit \1)/p; s/^RESULT: FAIL, //p' "$log" | head -1)
		[ -n "$why" ] || why="the runner exited $rc: $(tail -1 "$log")"
	else
		was=$(vr_mode_was "$log" "$rate" "$size")
		[ -n "$was" ] || why="the picture did not run in the mode asked for ($(grep -m1 '^mode line:' "$log" || echo "no mode line in the log"))"
	fi
	if [ -n "$why" ]; then
		step_msg="$why"
		echo
		echo "FAILED: $why. Log: $log"
		return 3
	fi

	echo
	echo "The run finished: $size at $was Hz, set and read back. Evidence: $run_dir/vr$rung-hello-xr/summary.txt"
	echo "('frame rate' there says whether this Mac kept up). Whether there was a picture, only you can say."
	ask_picture
	case "$picture" in
	yes)
		vr_rung=$rung
		vr_seen=yes
		step_msg="$vr_mode, set and read back; its wearer saw a picture${picture_note:+: $picture_note}"
		return 0
		;;
	no)
		step_msg="$vr_mode ran, but its wearer saw no picture${picture_note:+: $picture_note}"
		return 6
		;;
	esac
	vr_rung=$rung
	step_msg="$vr_mode, set and read back; nobody said whether there was a picture"
	echo "No answer. The kit does not take that for a picture, and does not go down a rung for it either."
	return 7
}

# Asks the wearer. Sets picture to yes, no or nothing (no answer to be had), and picture_note to their own words.
ask_picture() {
	picture=""
	picture_note=""
	# What was typed while the picture ran is not an answer.
	if [ -t 0 ]; then while read -r -t 1 _; do :; done; fi
	echo
	echo "QUESTION: did you see the cubes in the headset? Type y or n, then Enter. (n = black, grey or nothing: the kit tries the next rung.)"
	local answer=""
	while read -r answer || [ -n "$answer" ]; do
		case "$answer" in
		y | Y | yes | Yes) picture=yes; break ;;
		n | N | no | No) picture=no; break ;;
		*) echo "Please type y or n." ;;
		esac
		answer=""
	done
	[ -n "$picture" ] || return 0
	echo "What did you see? One line, or just Enter. (One eye only? Bent edges? Did the cubes stay in place? Flicker?)"
	read -r picture_note || true
}

step6_hello_xr() { hello_step 6 simulated vulkan; }
step7_real_driver() { hello_step 7 real vulkan; }
step8_metal() {
	echo "The same picture again, drawn with Metal. Optional: whatever happens here, the results with Vulkan stand."
	if [ "$real_driver" = 1 ]; then hello_step 8 real metal; else hello_step 8 simulated metal; fi
}

hello_step() {
	local n=$1 headset=$2 gfx=$3
	if [ -n "$vr_rung" ]; then
		echo "Runs the runner again as in the VR rung: $vr_mode, both eyes, lens correction on, for ${hello_seconds}s, with"
		echo "the REAL PS VR2 driver, which sends the same settings again (docs/macos-port/reports/WP-15.md)."
	elif [ -n "$headset_display_id" ]; then
		echo "Runs the WP-09 runner: hello_xr full screen on display $headset_display_id, flat"
	else
		echo "Runs the WP-09 runner: hello_xr full screen on the headset display (ID unknown —"
		echo "see the missing pieces below), flat"
	fi
	if [ -n "$vr_rung" ]; then
		echo "The runner's own"
	elif [ "$headset" = real ]; then
		echo "(XRT_MACOS_FLAT=1, lens distortion off), for ${hello_seconds}s, with the REAL PS VR2 driver: it"
		echo "takes the headset's USB interfaces and sends it settings, $([ "$n" = 7 ] && echo "the first step to do so" || echo "the same as step 7") (the list:"
		echo "docs/macos-port/reports/WP-15.md). Wear the headset in a lit room: without a head position"
		echo "from it the app draws nothing. The runner's own"
	else
		echo "(XRT_MACOS_FLAT=1, lens distortion off), simulated HMD, for ${hello_seconds}s. Its own"
	fi
	echo "trap restores the display mode if it set one and watches the runtime's DISPLAY-GONE marker."

	# The missing pieces, checked all at once so one message lists everything.
	local problems=""
	if [ -z "$headset_display_id" ]; then
		problems="$problems- no headset display ID (step 2 found none): the full-screen target is unknown\n"
	fi
	if [ ! -f "$runtime_json" ]; then
		problems="$problems- runtime manifest not found: $runtime_json
    The main build-macos/ is XRT_MACOS_METAL_HANDLES=OFF and cannot run at runtime (WP-06
    Decision 8: the FD fallback needs VK_KHR_EXTERNAL_MEMORY_FD, which MoltenVK lacks).
    Build the headset-day runtime under the build lock (absolute --build-dir is required):
      macos/tools/with-build-lock.sh macos/build-macos.sh --build-dir \"\$PWD/build-macos-metal\" -- -DBUILD_TESTING=OFF -DXRT_MACOS_METAL_HANDLES=ON
    This is the expected software-only state of this Mac: a missing piece, not a fault (rule 9).
    The kit never builds it itself — that build is the owner's/lead's call (HEADSET_DAY.md)."
	fi
	if [ -f "$runtime_json" ]; then
		local cache_dir
		cache_dir=$(cd "$(dirname "$runtime_json")" && pwd)
		if [ -f "$cache_dir/CMakeCache.txt" ]; then
			case $(grep "^XRT_MACOS_METAL_HANDLES:" "$cache_dir/CMakeCache.txt" || true) in
			*":BOOL=ON"*) ;;
			*) problems="$problems- $cache_dir/CMakeCache.txt does not show XRT_MACOS_METAL_HANDLES=ON:
    wrong build for the headset day; rebuild as above." ;;
			esac
		fi
	fi
	if [ ! -x "$hello_xr" ]; then
		problems="$problems- hello_xr not found or not executable: $hello_xr
    Build it with macos/tools/build-hello-xr.sh (pinned Khronos release-1.1.65, built outside
    the tree)."
	fi
	if [ ! -x "$displays_tool" ]; then
		problems="$problems- the displays tool is not built (needed for --set-mode):
    run macos/tools/displays/build.sh"
	fi
	if [ -n "$problems" ]; then
		step_msg="missing pieces for the hello_xr run (see message)"
		echo
		echo "STEP $n MISSING PIECES:"
		printf '%b\n' "$problems"
		return 2
	fi

	# Everything is present: run it. When step 3 already set the mode, do NOT pass --set-mode:
	# the mode is set, and a second `displays set` would overwrite the saved "previous" mode
	# (the save chain HEADSET_DAY.md documents) and the trap would "restore" 1080p60 itself.
	local args=(--display-id "$headset_display_id" --seconds "$hello_seconds" --evidence "$run_dir/0$n-hello-xr" --headset "$headset")
	if [ "$gfx" = metal ]; then
		args+=(--graphics metal)
	fi
	if [ -n "$vr_rung" ]; then
		args+=(--no-flat --set-mode "$vr_mode" --refresh-hz "${vr_mode#*@}" --panel-size "${vr_mode%@*}")
	elif [ "$mode_set_ok" != 1 ]; then
		args+=(--set-mode 1920x1080@60)
	fi
	# The driver doesn't read the rate from the display and would time its frames for 89.91 Hz.
	if [ -z "$vr_rung" ] && [ "$headset" = real ]; then
		args+=(--refresh-hz 60)
	fi
	echo "running (this takes about ${hello_seconds}s plus startup; Ctrl-C stops it and restores the mode)..."
	local log="$run_dir/0$n-run-on-display.log" rc=0
	bash "$root/macos/run-on-display.sh" "${args[@]}" >"$log" 2>&1 &
	child_pid=$!
	wait "$child_pid" 2>/dev/null || rc=$?
	child_pid=""
	cat "$log"
	if [ "$rc" -eq 0 ]; then
		echo
		echo "PASS: the full-screen run finished. Evidence: $run_dir/0$n-hello-xr/summary.txt (the"
		echo "RESULT line), compositor-frames.log, errors.txt, screenshots if TCC allowed them."
		if [ "$gfx" = metal ]; then
			echo "What only YOU can see: the same cubes as with Vulkan, in the same colours, the right way up, as"
			echo "smooth as before. Report it as '$([ -n "$vr_rung" ] && rung_name "$vr_rung" || echo "flat 1080p"), Metal' (rule 4)."
			if [ "$headset" = real ]; then
				echo "Optional: try the other way to hand over Metal pictures, turn your head the same way and write down"
				echo "which of the two is smoother (HEADSET_DAY.md, 'Metal in step 8'):"
				echo "  XRT_MACOS_METAL_CPU_WAIT=0 macos/run-on-display.sh --headset real --graphics metal --display-id $headset_display_id$([ -n "$vr_rung" ] && echo " --no-flat --set-mode $vr_mode --refresh-hz ${vr_mode#*@} --panel-size ${vr_mode%@*}" || echo " --refresh-hz 60")"
			else
				echo "This was the SIMULATED head: the picture does not follow yours. With --real-driver it does."
			fi
			step_msg="hello_xr ran with Metal ($headset head) on display $headset_display_id"
			return 0
		fi
		if [ "$headset" = real ]; then
			echo "What only YOU can see: the cubes stay where they are in the room while you turn your head."
			echo "Turn left, right, up and down, then step aside. If they move with your head, turn the wrong"
			echo "way or lag, write down which. Report it as 'flat 1080p with head tracking' (rule 4)."
			step_msg="hello_xr ran with the PS VR2 driver on display $headset_display_id"
			return 0
		fi
		echo "What only YOU can see: hello_xr's picture in the headset, flat and undistorted"
		echo "(XRT_MACOS_FLAT=1). Report it as 'flat 1080p', not as VR (rule 4). M2-05's evidence"
		echo "is 10 minutes: re-run with --hello-seconds 600 (or the runner directly)."
		echo "This was the SIMULATED head: the picture sways by itself and does not follow yours, and the"
		echo "PS VR2 driver was not used. Step 7 does that."
		step_msg="hello_xr ran full screen on display $headset_display_id"
		return 0
	fi
	if [ "$headset" = real ] && [ "$rc" -eq 3 ]; then
		step_msg="no headset on USB for the real driver"
		echo
		echo "STEP $n MISSING PIECE: the headset is not on USB, so the real driver was not started (and the"
		echo "simulated headset was not used instead). If step 5 passed, it dropped off since: reseat the"
		echo "cable, check the adapter's power supply, then re-run."
		return 2
	fi
	step_msg="run-on-display.sh exited $rc"
	echo
	if [ "$headset" = real ]; then
		echo "If the picture was grey or black: the RESULT line says whether the headset sent a head position."
		echo "HEADSET_DAY.md, 'If the picture is grey in step 7', says what to do."
	fi
	echo "STEP $n FAILED: the full-screen run exited $rc. Read $log and"
	echo "$run_dir/0$n-hello-xr/summary.txt (the RESULT line and the error lines). The runner's own"
	echo "trap has already stopped hello_xr and restored any mode it set."
	return 3
}

# --- the runner ---------------------------------------------------------------------------------
# logged <name> <command...>
# The step's whole output is shown AND saved: every step "saves its log",
# even the ones that stop before running their tool. A fifo + tee is used
# because the function must run in THIS shell (a pipe or command substitution
# would lose the step-state variables) and the output must reach the terminal
# live; `wait` makes the save deterministic (bash does not wait for process
# substitutions, and their output can be lost when the script exits).
logged() {
	local step_log="$run_dir/$1-step.log" step_fifo="$run_dir/.$1.fifo" rc=0
	shift
	rm -f "$step_fifo"
	mkfifo "$step_fifo"
	tee "$step_log" <"$step_fifo" &
	local tee_pid=$!
	"$@" >"$step_fifo" 2>&1 || rc=$?
	wait "$tee_pid" 2>/dev/null || true
	rm -f "$step_fifo"
	return "$rc"
}

# A rung that doesn't work never stops the run: the next one is tried.
run_rung() {
	local rung=$1 rc=0 state
	echo
	echo "=========================================================================="
	echo "== VR at $(rung_hz "$rung") Hz: $(rung_size "$rung"), both eyes, lens correction on"
	echo "=========================================================================="
	step_msg=""
	logged "vr$rung" vr_rung_run "$rung" || rc=$?
	case "$rc" in
	0) state="OK" ;;
	2) state="MISSING" ;;
	4) state="SKIPPED" ;;
	5) state="NOT OFFERED" ;;
	6) state="NO PICTURE" ;;
	7) state="RAN, NOT CONFIRMED" ;;
	*) state="FAILED" ;;
	esac
	local label="$rung Hz"
	[ "$(rung_size "$rung")" = 4000x2040 ] || label=$(rung_size "$rung")
	printf 'rung VR %s: %s — %s\n' "$label" "$state" "${step_msg:-no message recorded}" >>"$status_file"
	if [ -z "$vr_rung" ]; then
		echo
		echo "No $(rung_name "$rung"): ${step_msg:-no message recorded}."
	fi
}

run_step() {
	local n=$1 title=$2 fn=$3
	echo
	echo "=========================================================================="
	echo "== step $n: $title"
	echo "=========================================================================="
	step_msg=""
	local rc=0
	logged "0$n" "$fn" || rc=$?
	local state
	case "$rc" in
	0) state="OK" ;;
	2) state="MISSING" ;;
	*) state="FAILED" ;;
	esac
	printf 'step %s: %-7s — %s\n' "$n" "$state" "${step_msg:-no message recorded}" >>"$status_file"
	if [ "$rc" -ne 0 ] && [ "$n" = 8 ]; then
		metal_rc=18
		echo
		echo "Step 8, hello_xr with Metal, did not work. That changes nothing about the steps with Vulkan:"
		grep -E '^(step [67]|rung VR .*):' "$status_file" || true
	elif [ "$rc" -ne 0 ] && [ "$diagnose" != 1 ]; then
		echo
		echo "STOPPED at step $n (see the message above). Fix what it says, then re-run the same"
		echo "command: every step is repeatable and each run gets a fresh log folder."
		echo "This run's logs: $run_dir"
		exit $((10 + n))
	fi
	return 0
}

preflight

run_step 1 "port state — is the headset on a port?" step1_port_state
run_step 2 "display list — is the headset a display?" step2_display_list
begun=0
for rung in 90 60 3200 2000; do
	[ "$rung" != "$start_at" ] || begun=1
	if [ -z "$vr_rung" ] && [ "$begun" = 1 ] && [ "${only:-$rung}" = "$rung" ]; then
		run_rung "$rung"
	fi
done
if [ -z "$vr_rung" ] && [ -n "$only" ] && [ "$only" != 1080 ]; then
	echo
	echo "STOPPED: --only $only was asked for, so no other rung was tried. Logs: $run_dir"
	exit 19
fi

if [ -n "$vr_rung" ]; then
	echo
	echo "Steps 3, 4, 6 and 7 are the flat 1080p rung and are left out, because $(rung_name "$vr_rung") ran."
	echo "To run them all the same: macos/headset-day.sh --start-at 1080 --real-driver"
else
	if [ "$start_at" != 1080 ]; then
		echo
		echo "Next: the last rung, flat 1080p at 60 Hz (steps 3 to $((6 + real_driver))). It is not VR,"
		echo "and it may stay dark: two community reports say current headset firmware shows nothing at 1080p."
	fi
	run_step 3 "1080p60 — set the headset's mode" step3_set_mode
	run_step 4 "desktop picture — the first picture (M2-04)" step4_desktop_picture
fi
run_step 5 "probe — what does the headset send?" step5_probe
if [ -z "$vr_rung" ]; then
	run_step 6 "hello_xr on the headset — full screen, flat" step6_hello_xr
fi
if [ -n "$vr_rung" ]; then
	: # the rung was the real driver
elif [ "$real_driver" = 1 ]; then
	run_step 7 "hello_xr with the real PS VR2 driver" step7_real_driver
else
	echo
	echo "Step 7 (the real PS VR2 driver) was not run, and nothing was sent to the headset by the driver."
	echo "It sends the settings listed in docs/macos-port/reports/WP-15.md. Once you have agreed to that"
	echo "list, run the kit again with --real-driver."
fi
if [ "$metal" = 1 ]; then
	run_step 8 "hello_xr with Metal — optional" step8_metal
fi

echo
echo "=========================================================================="
if [ "$diagnose" = 1 ]; then
	echo "== diagnose summary =="
	cat "$status_file"
	if ! grep -qE '^step .: (MISSING|FAILED)' "$status_file"; then
		echo "every step was OK."
		echo "logs: $run_dir"
		exit 0
	fi
	echo "one or more steps stopped at a missing piece or failed (above)."
	echo "logs: $run_dir"
	exit 1
fi
if [ -n "$vr_rung" ]; then
	if [ "$vr_seen" = yes ]; then
		echo "DONE: a picture in the headset, seen by its wearer. Report it as '$(rung_name "$vr_rung")'."
	else
		echo "DONE: $(rung_name "$vr_rung") ran, but nobody said whether there was a picture, so it does not count as seen."
		echo "Run it again and answer the question, or go on with the next rung: --start-at $(rung_after "$vr_rung")"
	fi
	if [ "$metal_rc" != 0 ]; then echo "Step 8 with Metal did not work."; fi
	if [ "$mode_back" = 1 ]; then
		echo "The display's earlier mode was put back after each run."
	else
		echo "The display's earlier mode was NOT put back: System Settings > Displays, or $displays_tool restore"
	fi
	echo "Logs: $run_dir"
	exit "$metal_rc"
fi
if [ "$metal_rc" = 0 ]; then
	echo "DONE: all $((6 + real_driver + metal)) steps ran. Logs: $run_dir"
else
	echo "DONE: the $((6 + real_driver)) steps with Vulkan ran; step 8 with Metal did not work. Logs: $run_dir"
fi
echo "When you are done with the headset: $displays_tool restore"
exit "$metal_rc"
