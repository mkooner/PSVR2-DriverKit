#!/bin/bash
# Copyright 2026, PSVR2-DriverKit contributors
# SPDX-License-Identifier: BSL-1.0
#
# Shows whether the program that launch.sh started is running, whether the driver is built, and the headset. It changes
# nothing. Programs that were started in another way aren't shown.
#
#   macos/app/status.sh
#
# Exit codes: 0 the program is running, 1 nothing is running, or that isn't certain, 64 wrong option.

. "$(dirname "$(/usr/bin/readlink -f "${BASH_SOURCE[0]}")")/common.sh" || exit 1

case ${1:-} in
'') ;;
-h | --help) usage; exit 0 ;;
*) bad_usage "Unknown option: $1" ;;
esac

result=1
if ! find_run; then
	echo "Program: nothing is running."
elif look_up && [ "$state" = running ]; then
	result=0
	read_head
	echo "Program: $(value program) is running (process $left)."
	echo "Headset in use: $(head_text)"
elif [ "$state" = unsure ]; then
	echo "Program: not certain. $(unsure_text)"
elif [ -e "$run/exit" ]; then
	echo "Program: nothing is running. The last one, $(value program), ended with code $(value exit)."
elif [ "$state" = reused ]; then
	echo "Program: nothing is running. The last one, $(value program), has ended; another program has its process number now."
else
	echo "Program: nothing is running. The last one, $(value program), ended without leaving a code."
fi
[ -z "$run" ] || echo "Log: $(value log)"
# Only when launch.sh changed the headset's screen and it couldn't be put back.
case $(value screen-back) in '' | *"is back in its"*) ;; *) echo "Screen: $(value screen-back)" ;; esac
build=$(default_build_dir)
if build_ready "$build"; then echo "Driver: built, in $build"; else echo "Driver: $problem"; fi
/bin/bash "$app_dir/headset.sh"
exit "$result"
