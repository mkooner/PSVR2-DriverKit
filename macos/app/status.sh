#!/bin/bash
# Copyright 2026, PSVR2-DriverKit contributors
# SPDX-License-Identifier: BSL-1.0
#
# Shows whether the program that launch.sh started is running, whether the driver is built, and the headset. It changes
# nothing. Programs that were started in another way aren't shown.
#
#   macos/app/status.sh
#
# Exit codes: 0 the program is running, 1 nothing is running, 64 wrong option.

. "$(dirname "${BASH_SOURCE[0]}")/common.sh"

case ${1:-} in
'') ;;
-h | --help) usage; exit 0 ;;
*) bad_usage "Unknown option: $1" ;;
esac

result=1
if ! find_run; then
	echo "Program: nothing is running."
elif is_running; then
	result=0
	echo "Program: $(value program) is running (process $(value pid), $(value mode) headset)."
elif [ -e "$run/exit" ]; then
	echo "Program: nothing is running. The last one, $(value program), ended with code $(value exit)."
elif number_reused; then
	echo "Program: nothing is running. The last one, $(value program), has ended; another program has its process number now."
else
	echo "Program: nothing is running. The last one, $(value program), ended without leaving a code."
fi
[ -z "${run:-}" ] || echo "Log: $(value log)"
build=$(default_build_dir)
if build_ready "$build"; then echo "Driver: built, in $build"; else echo "Driver: $problem"; fi
/bin/bash "$app_dir/headset.sh"
exit "$result"
