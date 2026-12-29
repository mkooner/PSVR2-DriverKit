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

known() { launchctl print "$domain/$name" 2>/dev/null; }
pid() { known | sed -n 's/^[[:space:]]*pid = \([0-9]*\)$/\1/p' | head -1; }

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
	have_simulated=0
	for setting in ${settings[@]+"${settings[@]}"}; do
		case "$setting" in SIMULATED_ENABLE=*) have_simulated=1 ;; esac
	done
	[ "$have_simulated" = 1 ] || settings+=(SIMULATED_ENABLE=0)
	built="$build/src/xrt/targets/service/monado-service" program="$home/monado-service"
	[ -x "$built" ] || { echo "no service in $build; the top of this script says how to build it" >&2; exit 2; }
	[ -z "$(known)" ] || { echo "already started; use stop first" >&2; exit 1; }

	plist="$home/monado-service.plist"
	mkdir -p "$home" "$(dirname "$log")"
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
		cp -R "$root/monado/src/xrt/targets/steamvr_hand_view/resources/rendermodels" "$home/resources/"
	fi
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
	[ -n "$(pid)" ] || { echo "it stopped again right away; its log:" >&2; tail -20 "$log" >&2; launchctl bootout "$domain/$name"; exit 1; }
	echo "started, pid $(pid); log: $log"
	;;
stop)
	[ -n "$(known)" ] || { echo "not started"; exit 0; }
	launchctl bootout "$domain/$name" 2>/dev/null || true
	for _ in $(seq 40); do
		[ -n "$(known)" ] || { echo "stopped"; exit 0; }
		sleep 0.5
	done
	echo "it didn't stop in 20 s" >&2
	exit 1
	;;
status)
	if [ -n "$(pid)" ]; then
		echo "running, pid $(pid)"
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
	sed -n '5,22s/^# \{0,1\}//p' "$0"
	[ "$command" = --help ] || [ "$command" = -h ] || exit 64
	;;
esac
