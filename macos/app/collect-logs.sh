#!/bin/bash
# Copyright 2026, PSVR2-DriverKit contributors
# SPDX-License-Identifier: BSL-1.0
#
# Makes one text file for a problem report: this Mac's model and macOS version, the build, the settings, the headset's
# connection, and the newest logs. It stays on this Mac; nothing is sent.
#
# Your home folder, user name, full name, the Mac's name, serial numbers, email addresses and Bluetooth addresses are
# taken out, as far as they have a known form. A program can write them in another form, and other private things too, so
# read the file before you give it to anyone.
#
#   macos/app/collect-logs.sh [--output FILE]
#
#   --output   the file to make (default: ~/Library/Logs/PSVR2-DriverKit/report-<time>.txt)
#
# Exit codes: 0 made, 1 it couldn't be written or the file is there already, 64 wrong option.

. "$(dirname "$(/usr/bin/readlink -f "${BASH_SOURCE[0]}")")/common.sh" || exit 1

output="$log_dir/report-$(date +%Y%m%d-%H%M%S).txt"
while [ $# -gt 0 ]; do
	case $1 in
	--output)
		[ $# -ge 2 ] && [ -n "$2" ] || bad_usage "--output needs a value"
		output=$(absolute "$2")
		shift
		;;
	-h | --help) usage; exit 0 ;;
	*) bad_usage "Unknown option: $1" ;;
	esac
	shift
done
mkdir -p "$log_dir" 2>/dev/null
[ ! -e "$output" ] || die 1 "$output is there already. Nothing was changed."

section() { printf '\n===== %s\n' "$1"; }
newest() { # <how many> <name>: the newest logs of a kind, the newest first
	ls -t "$log_dir" 2>/dev/null | grep "^$2-.*\.log$" | head -n "$1"
}
report() {
	build=$(default_build_dir)
	echo "PSVR2-DriverKit on macOS, problem report, $(date '+%Y-%m-%d %H:%M')"
	section "This Mac"
	echo "macOS $(sw_vers -productVersion) ($(sw_vers -buildVersion)), $(sysctl -n hw.model), $(sysctl -n machdep.cpu.brand_string)"
	echo "Memory: $(($(sysctl -n hw.memsize) / 1073741824)) GB"
	section "Source and build"
	echo "Source: $({ have_source && quiet_git describe --always --dirty; } || echo unknown)"
	/bin/bash "$app_dir/check-packages.sh"
	grep -hE '^(CMAKE_BUILD_TYPE|XRT_MACOS_METAL_HANDLES|XRT_MODULE_IPC|XRT_BUILD_DRIVER_PSVR2):' "$build/CMakeCache.txt" 2>/dev/null
	section "Program, driver and headset"
	/bin/bash "$app_dir/status.sh"
	section "Settings"
	/bin/bash "$app_dir/settings.sh"
	section "The headset's picture signal, now"
	/bin/bash "$app_dir/signal.sh"
	if [ -f "$log_dir/headset-signal.log" ]; then
		section "headset-signal.log: the same at the service's starts and stops, its last 600 lines"
		tail -n 600 "$log_dir/headset-signal.log"
	fi
	section "USB-C ports"
	/bin/bash "$app_dir/headset.sh" --details
	{ newest 5 launch; newest 1 build; newest 1 headset-day; } | while IFS= read -r f; do
		section "$f, its last 3000 lines"
		tail -n 3000 "$log_dir/$f"
	done
	# The service's: which headset it found, and what went wrong with it. It keeps one log, for all its starts.
	if [ -f "$log_dir/monado-service.log" ]; then
		section "monado-service.log, its last 3000 lines"
		tail -n 3000 "$log_dir/monado-service.log"
	fi
	return 0 # with "pipefail", no logs yet would count as a failure
}

# Only cleaned text gets into the file, and only its owner can read it.
set -o pipefail
(umask 077 && set -C && report 2>&1 </dev/null | without_personal_data >"$output") ||
	die 1 "The report couldn't be written to $output"
echo "Made $output"
echo "Read it before you give it to anyone: a program can write private things into its log that aren't recognised."
