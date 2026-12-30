#!/bin/bash
# Copyright 2026, PSVR2-DriverKit contributors
# SPDX-License-Identifier: BSL-1.0
#
# Ends the program that launch.sh started, and never any other. First it presses Enter for it (hello_xr ends itself then),
# then it asks it to end. A Windows program is asked to close instead, and Wine ends with it. It is only ended by force with --force. What the program started is ended with it, unless that made
# itself independent (a process group of its own). If it isn't certain any more what belongs to it, nothing is ended.
#
#   macos/app/stop.sh [--force] [--wait SECONDS]
#
#   --force   if it doesn't end when asked, end it by force. What it hasn't saved is lost
#   --wait    how long to wait after each of the two requests (default: 8)
#
# Exit codes: 0 it has ended, or nothing was running, 1 it is still running, or that isn't certain, 64 wrong option.

. "$(dirname "$(/usr/bin/readlink -f "${BASH_SOURCE[0]}")")/common.sh" || exit 1

force=0
patience=8
while [ $# -gt 0 ]; do
	case $1 in
	--force) force=1 ;;
	--wait)
		[ $# -ge 2 ] || bad_usage "--wait needs a value"
		case $2 in '' | *[!0-9]* | ????*) bad_usage "--wait needs a number of seconds, up to 999" ;; esac
		patience=$((10#$2))
		shift
		;;
	-h | --help) usage; exit 0 ;;
	*) bad_usage "Unknown option: $1" ;;
	esac
	shift
done

ended() { # waits up to $1 seconds
	local n=$(($1 * 10))
	while look_up && [ "$state" = running ]; do
		[ "$n" -gt 0 ] || return 1
		n=$((n - 1))
		sleep 0.1
	done
}
# Looks again, right before each signal, whether they are still ours. The signal goes to all that is left: the program and
# what it started itself.
send() {
	look_up
	[ "$state" = running ] || return 0
	kill "-$1" -- "-$(value pid)" 2>/dev/null
	[ -z "$apart" ] || kill "-$1" "$apart" 2>/dev/null
}

state=ended
! find_run || look_up
[ "$state" != unsure ] || die 1 "Nothing was ended. $(unsure_text)"
if [ "$state" != running ]; then
	[ -z "$run" ] || settle_screen
	if [ "$state" = reused ]; then
		echo "Nothing to stop: the program has ended. Its process number belongs to another program now, which was left alone."
	else
		echo "Nothing to stop: no program that launch.sh started is running."
	fi
	exit 0
fi
program=$(value program)
echo "Stopping $program..."

if [ "$(value mode)" = service ]; then
	/bin/bash "$app_dir/../pcvr.sh" close "$program" # a Windows program: as its close button does
	[ "$patience" -le 4 ] || patience=4
else
	printf '\n' 1<>"$run/stdin"
fi
if ! ended "$patience"; then
	send TERM
	if ! ended "$patience"; then
		[ "$force" = 1 ] || die 1 "It is still running. End it by force, losing what it hasn't saved: macos/app/stop.sh --force"
		send KILL
		ended 5 || die 1 "It is still running, even after ending it by force."
		echo "It didn't end when asked, so it was ended by force."
	fi
fi
[ "$(value mode)" != service ] || /bin/bash "$app_dir/../pcvr.sh" quit >/dev/null # what it started, and Wine itself
[ "$state" != unsure ] || die 1 "$(unsure_text)"
for _ in 1 2 3 4 5 6 7 8 9 10; do
	[ ! -e "$run/exit" ] || break
	sleep 0.1
done
settle_screen
code=$(value exit)
echo "Stopped${code:+ (it ended with code $code)}. Log: $(value log)"
value screen-back || true
