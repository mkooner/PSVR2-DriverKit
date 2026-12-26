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

# What to take out. Very common words are left, they'd only spoil the report.
personal_words() {
	id -un
	id -F
	id -F | tr -s ' ' '\n' | awk 'length > 2'
	scutil --get ComputerName
	scutil --get LocalHostName
	hostname
	hostname -s
	git -C "$root" config user.name
	{
		ioreg -rd1 -c IOPlatformExpertDevice
		ioreg -p IOUSB -l -w0
	} | sed -nE 's/.*"[^"]*Serial ?Number[^"]*" = "([^"]+)".*/\1/p'
}
PERSONAL_HOME=$HOME
PERSONAL_WORDS=$(personal_words 2>/dev/null | grep -vixE 'root|admin|user|mac|localhost|.' | sort -u)
export PERSONAL_HOME PERSONAL_WORDS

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
	echo "Source: $(git -C "$root" describe --always --dirty 2>/dev/null || echo unknown)"
	/bin/bash "$app_dir/check-packages.sh"
	grep -hE '^(CMAKE_BUILD_TYPE|XRT_MACOS_METAL_HANDLES|XRT_MODULE_IPC|XRT_BUILD_DRIVER_PSVR2):' "$build/CMakeCache.txt" 2>/dev/null
	section "Program, driver and headset"
	/bin/bash "$app_dir/status.sh"
	section "Settings"
	/bin/bash "$app_dir/settings.sh"
	section "USB-C ports"
	/bin/bash "$app_dir/headset.sh" --details
	{ newest 5 launch; newest 1 build; } | while IFS= read -r f; do
		section "$f, its last 3000 lines"
		tail -n 3000 "$log_dir/$f"
	done
	return 0 # with "pipefail", no logs yet would count as a failure
}

# Only cleaned text gets into the file, and only its owner can read it.
set -o pipefail
(umask 077 && set -C && report 2>&1 </dev/null | /usr/bin/perl "$app_dir/remove-personal-data.pl" >"$output") ||
	die 1 "The report couldn't be written to $output"
echo "Made $output"
echo "Read it before you give it to anyone: a program can write private things into its log that aren't recognised."
