#!/usr/bin/env bash
# Copyright 2026, Mehrab Kooner
# SPDX-License-Identifier: BSL-1.0
#
# Ends SteamVR, always. Its window program (vrmonitor) closes it properly when it gets Ctrl+C's signal, so that comes
# first. vrserver doesn't: started by a script in the background it ignores that signal. So where vrmonitor isn't there
# (it couldn't start, or crashed; GitHub issue 5) or doesn't get it done in time, what is left is ended, by force last.
#
#   stop-steamvr.sh            STOP_WAIT=20 TERM_WAIT=5: seconds for each step
trap '' INT # a second Ctrl+C must not leave it half done
STOP_WAIT="${STOP_WAIT:-20}" TERM_WAIT="${TERM_WAIT:-5}"
VR='vrmonitor|vrserver|vrcompositor|vrdashboard|vrwebhelper'
me=$(id -u)

running() { pgrep -u "$me" -x "$1" >/dev/null; }
gone_within() { # $1: seconds, $2: the programs
	local end=$((SECONDS + $1))
	while running "$2"; do
		[ "$SECONDS" -ge "$end" ] && return 1
		sleep 0.2
	done
}

if running vrmonitor; then
	pkill -INT -u "$me" -x vrmonitor
	gone_within "$STOP_WAIT" 'vrserver|vrmonitor' && exit 0
	echo "  [??] SteamVR didn't close within $STOP_WAIT s: ending it"
elif running vrserver; then
	echo "  [??] SteamVR's window (vrmonitor) isn't running, so nothing can close SteamVR properly: ending it"
else
	exit 0
fi
pkill -TERM -u "$me" -x "$VR"
gone_within "$TERM_WAIT" "$VR" && exit 0
pkill -KILL -u "$me" -x "$VR"
gone_within 5 "$VR" || { echo "  [!!] SteamVR's programs can't be ended: $(pgrep -u "$me" -lx "$VR" | tr '\n' ' ')"; exit 1; }
echo "  SteamVR was ended by force"
