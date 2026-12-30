#!/bin/bash
# Copyright 2026, PSVR2-DriverKit contributors
# SPDX-License-Identifier: BSL-1.0
#
# monado-service on the Mac: keeps the headset running between apps, which connect to it.
#
#   macos/service.sh start [--build-dir DIR] [NAME=VALUE ...]   make it known to macOS and start it
#   macos/service.sh stop                                       stop it and make macOS forget it
#   macos/service.sh status                                     whether it runs (exit code 0) or not (1)
#   macos/service.sh log                                        where its log is, and the end of it
#
# NAME=VALUE: the service's settings, such as XRT_MACOS_DISPLAY_ID=3 or SIMULATED_ENABLE=1. It gets nothing from the terminal.
# Without SIMULATED_ENABLE the service waits for a real headset instead of taking the simulated one (KI-25): a headset
# plugged in later is found when an app asks, because the service looks again while apps ask. SIMULATED_ENABLE=1 asks for
# the simulated one as before; then a headset plugged in later needs stop and start.
#
# With XRT_MACOS_DISPLAY_ID the headset's screen is set to PSVR2_MACOS_PANEL_SIZE and PSVR2_REFRESH_HZ (4000x2040 at 89.91 if
# not given) until stop; XRT_MACOS_FLAT=1: 1920x1080 at 60 Hz.
#
# macOS has to start it itself, or apps get no pictures from it (monado/src/xrt/ipc/shared/ipc_textures_macos.h). Between start
# and stop it also comes back by itself: an app that finds it gone has macOS start it again. It is forgotten when you
# log out. A copy of the service goes to ~/Library/Application Support/PSVR2-DriverKit, its log to ~/Library/Logs/PSVR2-DriverKit.
#
# Needs a build of its own; the one without the service stays as it is (default here: build-macos-service):
#   macos/tools/with-build-lock.sh macos/build-macos.sh --build-dir "$PWD/build-macos-service" \
#       -- -DBUILD_TESTING=OFF -DXRT_MACOS_METAL_HANDLES=ON -DXRT_MODULE_IPC=ON -DXRT_FEATURE_SERVICE=ON
# Apps use it with XR_RUNTIME_JSON=<that folder>/openxr_monado-dev.json.
set -euo pipefail

name=org.psvr2-driverkit.monado-service # also in ipc_textures_macos.h
domain="gui/$(id -u)"
root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
build="$root/build-macos-service"
# Not beside the build: a service that macOS starts has no access to Documents, not even to run from there.
home="$HOME/Library/Application Support/PSVR2-DriverKit"
log="$HOME/Library/Logs/PSVR2-DriverKit/monado-service.log"

. "$root/macos/app/common.sh"                                      # the headset's screen, as launch.sh does it
screen_file="$HOME/Library/Application Support/PSVR2-DriverKit/service-screen" # its number and earlier mode, while it is changed

known() { launchctl print "$domain/$name" 2>/dev/null; }
pid() { known | sed -n 's/^[[:space:]]*pid = \([0-9]*\)$/\1/p' | head -1; }

# The headset's screen gets the size and rate that are drawn for it, and its earlier mode at stop.
set_screen() {
	local tool display="" flat=0 size=4000x2040 rate=89.91 setting offered exact before
	for setting in ${settings[@]+"${settings[@]}"}; do
		case "$setting" in
		XRT_MACOS_DISPLAY_ID=*) display=${setting#*=} ;;
		XRT_MACOS_FLAT=*) flat=${setting#*=} ;;
		PSVR2_MACOS_PANEL_SIZE=*) size=${setting#*=} ;;
		PSVR2_REFRESH_HZ=*) rate=${setting#*=} ;;
		esac
	done
	[ -n "$display" ] || return 0
	tool=$(displays_path)
	[ -x "$tool" ] || { echo "The tool that sets the headset's screen isn't built yet. Build it with: macos/tools/displays/build.sh" >&2; return 2; }
	no_mirror "$tool" "$display" >/dev/null 2>&1 || true
	case $("$tool" list 2>/dev/null | grep "^Display $display (external)") in
	'') echo "Screen $display isn't an external screen that is connected now." >&2; return 7 ;;
	*", main screen"*) echo "Screen $display is this Mac's main screen, with the menu bar. The picture would cover it. Make another one the main screen in System Settings > Displays." >&2; return 7 ;;
	esac
	[ "$flat" = 0 ] || { size=1920x1080 rate=60; }
	offered=$(screen_offers "$tool" "$display")
	exact=$(printf '%s\n' "$offered" | usable_rate "$size" "$rate")
	before=$(screen_now "$tool" "$display")
	[ -n "$before" ] || { echo "Not started, and nothing was changed: the mode of the headset's screen can't be read, so nothing can be drawn on it." >&2; return 9; }
	settings+=(XRT_MACOS_WINDOWED=0)
	if [ -z "$exact" ]; then
		as_it_is "macOS doesn't offer $size at $rate Hz for it. It offers: $(printf '%s\n' "$offered" | offers_text)."
		return 0
	fi
	other_rate "$rate" "$exact"
	if [ "$before" != "$size@$exact" ]; then
		printf '%s\n' "$display" "$before" >"$screen_file"
		"$tool" set "$display" "$size@$exact" >/dev/null 2>&1 || { screen_back; as_it_is "It didn't take $size@$exact."; return 0; }
		echo "The headset's screen: $size@$exact. Its earlier mode, $before, comes back at stop."
	fi
	settings+=(PSVR2_REFRESH_HZ="$exact")
	[ "$flat" != 0 ] || settings+=(PSVR2_MACOS_PANEL_SIZE="$size")
}
# The service runs all the same (owner, 2026-12-29): it has the headset's tracking and controllers, and apps can use it.
as_it_is() { # <why>
	settings+=(PSVR2_REFRESH_HZ="${before#*@}")
	echo "WARNING: the service starts, but the headset won't show VR: its screen stays at $before. $1"
}
screen_back() {
	local tool display before now
	[ -f "$screen_file" ] || return 0
	{ read -r display; read -r before; } <"$screen_file"
	rm -f "$screen_file"
	tool=$(displays_path)
	"$tool" set "$display" "$before" >/dev/null 2>&1 || true
	now=$(screen_now "$tool" "$display")
	if [ "$now" = "$before" ]; then
		echo "The headset's screen is back in its earlier mode, $before."
	elif [ -n "$now" ]; then
		echo "The headset's screen could NOT be put back to $before, it is at $now. Change it in System Settings > Displays."
	fi # else it is gone, and macOS has a mode of its own for it when it comes back
}

# What the headset's screen was asked for and gets, for a problem report: the one log that says why it shows no VR.
signal_log="$HOME/Library/Logs/PSVR2-DriverKit/headset-signal.log"
note_signal() { # <when> [what was said about it]
	mkdir -p "$(dirname "$signal_log")"
	{
		printf '\n== %s, %s\n' "$(date '+%Y-%m-%d %H:%M:%S')" "$1"
		[ -z "${2:-}" ] || printf '%s\n' "$2"
		/bin/bash "$root/macos/app/signal.sh"
	} >>"$signal_log" 2>&1 || true
	tail -n 2000 "$signal_log" >"$signal_log.new" 2>/dev/null && mv -f "$signal_log.new" "$signal_log" || true
}

command=${1:-}
[ $# = 0 ] || shift
case "$command" in
start)
	settings=()
	while [ $# -gt 0 ]; do
		case "$1" in
		--build-dir) [ $# -ge 2 ] || { echo "--build-dir needs a value" >&2; exit 64; }; build=$(cd "$2" && pwd); shift ;;
		[A-Za-z_]*=*) settings+=("$1") ;;
		*) echo "unknown: $1" >&2; exit 64 ;;
		esac
		shift
	done
	# KI-25: without this the service takes the simulated headset when none is on USB and keeps it until it is
	# restarted, so one plugged in later is never found. Not asked for: wait for a real one; an app that asks while
	# it waits gets it looked at again (the service tries again every 2 s while apps ask).
	have_simulated=0 have_scale=0
	for setting in ${settings[@]+"${settings[@]}"}; do
		case "$setting" in SIMULATED_ENABLE=*) have_simulated=1 ;; XRT_COMPOSITOR_SCALE_PERCENTAGE=*) have_scale=1 ;; esac
	done
	[ "$have_simulated" = 1 ] || settings+=(SIMULATED_ENABLE=0)
	[ "$have_scale" = 1 ] || settings+=(XRT_COMPOSITOR_SCALE_PERCENTAGE=100) # as macos/app/launch.sh
	built="$build/src/xrt/targets/service/monado-service" program="$home/monado-service"
	[ -x "$built" ] || { echo "no service in $build; the top of this script says how to build it" >&2; exit 2; }
	[ -z "$(known)" ] || { echo "already started; use stop first" >&2; exit 1; }

	plist="$home/monado-service.plist"
	mkdir -p "$home" "$(dirname "$log")"
	screen_back # left from a service that ended with the login
	code=0 with_screen=0
	# Also when its screen isn't there: then that is what has to be known.
	case " ${settings[*]} " in *" SIMULATED_ENABLE=0 "* | *" XRT_MACOS_DISPLAY_ID="*) with_screen=1 ;; esac
	set_screen >"$home/screen-says" 2>&1 || code=$?
	said=$(cat "$home/screen-says")
	rm -f "$home/screen-says"
	if [ -n "$said" ]; then if [ "$code" = 0 ]; then printf '%s\n' "$said"; else printf '%s\n' "$said" >&2; fi; fi
	if [ "$code" != 0 ]; then
		[ "$with_screen" = 0 ] || note_signal "the service couldn't start" "$said"
		exit "$code"
	fi
	rm -f "$program" # a new file: macOS remembers the signature of the old one
	cp "$built" "$program"
	# The controllers and hands over the sky: the service starts this program from beside itself. It needs our runtime and
	# the models, and like the service it can't read Documents.
	models="$build/src/xrt/targets/steamvr_hand_view/psvr2-xr-models" runtime="$build/src/xrt/targets/openxr/libopenxr_monado.dylib"
	rm -f "$home/psvr2-xr-models" "$home/libopenxr_monado.dylib"
	rm -rf "$home/resources"
	if [ -x "$models" ]; then
		cp "$models" "$runtime" "$home/"
		mkdir "$home/resources"
		models="$root/monado/src/xrt/targets/steamvr_hand_view/resources/rendermodels"
		[ -d "$models" ] || models="$build/resources/rendermodels" # in the app
		cp -R "$models" "$home/resources/"
	fi
	# The libraries: the app's own, or those of macos/tools/build-libraries.sh when the service was built with them.
	rm -rf "$home/lib" "$home/vulkan"
	libraries="$build/lib"
	[ -d "$libraries" ] || libraries="$root/build-macos-deps/install/lib"
	# (otool only in the project: without Apple's tools it opens a window that offers them.)
	if [ -d "$build/lib" ] || otool -L "$program" 2>/dev/null | grep -q '@rpath/'; then
		mkdir "$home/lib"
		cp -a "$libraries"/*.dylib "$home/lib/"
	fi
	# MoltenVK is found through this file: the app's own, or the one macos/tools/build-libraries.sh made.
	vulkan="$build/vulkan"
	[ -d "$vulkan" ] || vulkan="$libraries/../etc/vulkan/icd.d"
	if [ -f "$vulkan/MoltenVK_icd.json" ] && [ -d "$home/lib" ]; then
		cp -R "$vulkan" "$home/vulkan"
		settings+=("VK_DRIVER_FILES=$home/vulkan/MoltenVK_icd.json")
	fi
	# Hand tracking's models: ours, and Mercury's two, which are downloaded when it is first used.
	hands="$home/hand-tracking-models"
	mkdir -p "$hands"
	for model in "$root"/models/umetrack/*.onnx "$root"/models/mediapipe/*.onnx; do
		[ ! -f "$model" ] || cmp -s "$model" "$hands/$(basename "$model")" || cp "$model" "$hands/"
	done
	case " ${settings[*]} " in *" PSVR2_HAND_TRACKING=1 "*) /bin/bash "$root/macos/get-hand-models.sh" "$hands" || true ;; esac
	: > "$log"
	rm -f "$plist"
	plutil -create xml1 "$plist"
	plutil -insert Label -string "$name" "$plist"
	plutil -insert ProgramArguments -array "$plist"
	plutil -insert ProgramArguments.0 -string "$program" "$plist"
	plutil -insert MachServices -xml "<dict><key>$name</key><true/></dict>" "$plist"
	plutil -insert ProcessType -string Interactive "$plist" # not slowed down as background work
	plutil -insert ExitTimeOut -integer 15 "$plist"         # the headset is shut down in order
	plutil -insert StandardOutPath -string "$log" "$plist"
	plutil -insert StandardErrorPath -string "$log" "$plist"
	plutil -insert EnvironmentVariables -dictionary "$plist"
	for setting in XRT_NO_STDIN=1 ${settings[@]+"${settings[@]}"}; do
		plutil -replace "EnvironmentVariables.${setting%%=*}" -string "${setting#*=}" "$plist"
	done
	launchctl bootstrap "$domain" "$plist"
	launchctl kickstart "$domain/$name"
	sleep 1
	[ -n "$(pid)" ] || { echo "it stopped again right away; its log:" >&2; tail -20 "$log" >&2; launchctl bootout "$domain/$name" || true; screen_back; exit 1; }
	[ "$with_screen" = 0 ] || note_signal "the service has started" "$said"
	echo "started, pid $(pid); log: $log"
	;;
stop)
	[ -n "$(known)" ] || { echo "not started"; screen_back; exit 0; }
	# While the headset's screen still is as it was used.
	[ "$(plutil -extract EnvironmentVariables.SIMULATED_ENABLE raw -o - "$home/monado-service.plist" 2>/dev/null)" != 0 ] || note_signal "before the stop"
	launchctl bootout "$domain/$name" 2>/dev/null || true
	for _ in $(seq 40); do
		[ -n "$(known)" ] || { echo "stopped"; screen_back; exit 0; }
		sleep 0.5
	done
	echo "it didn't stop in 20 s" >&2
	exit 1
	;;
status)
	if [ -n "$(pid)" ]; then
		case $(plutil -extract EnvironmentVariables.SIMULATED_ENABLE raw -o - "$home/monado-service.plist" 2>/dev/null) in
		1) echo "running, pid $(pid), with the simulated headset" ;;
		0) echo "running, pid $(pid), with the PS VR2" ;;
		*) echo "running, pid $(pid)" ;;
		esac
	elif [ -n "$(known)" ]; then
		echo "not running; it starts when an app needs it"
		exit 1
	else
		echo "not started"
		exit 1
	fi
	;;
log)
	echo "$log"
	[ ! -f "$log" ] || tail -30 "$log"
	;;
*)
	sed -n '5,25s/^# \{0,1\}//p' "$0"
	[ "$command" = --help ] || [ "$command" = -h ] || exit 64
	;;
esac
