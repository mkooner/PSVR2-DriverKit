#!/bin/bash
# Copyright 2026, PSVR2-DriverKit contributors
# SPDX-License-Identifier: BSL-1.0
#
# Runs macos/headset-day.sh without a terminal, for the app's window.
#
#   macos/app/run-headset-day.sh [headset-day.sh's options...]
#   macos/app/run-headset-day.sh --put-back SCREEN MODE
#
# The first line it prints is the file that everything headset-day.sh says goes to, while it runs. Its standard input stays
# open during the run: each line in it is an answer to a question. When it is closed, the run is stopped as with Ctrl+C in a
# terminal: the program that shows the picture ends, then the screen's earlier mode is put back. So the run also ends in order
# when the app is closed, ended by force or crashes. The answers belong after their question, as in a terminal.
#
# --put-back only sets that screen to that mode, such as 1920x1080@60: the flat 1080p steps leave theirs as it is.
#
# Exit codes: headset-day.sh's own (--help there), 143 when it was stopped. 6: this copy can't run it. 1: it couldn't start.

. "$(dirname "$(/usr/bin/readlink -f "${BASH_SOURCE[0]}")")/common.sh" || exit 1

kit="$root/macos/headset-day.sh"
displays=$(displays_path)
case ${1:-} in
-h | --help) usage; exit 0 ;;
--put-back)
	[ $# = 3 ] || bad_usage "--put-back needs a screen and a mode"
	[ -x "$displays" ] || die 6 "The tool that changes the screen's mode isn't there."
	says=$("$displays" set "$2" "$3" 2>&1) || die 1 "$says"
	echo "The screen is at $3 again."
	exit
	;;
esac
[ -f "$kit" ] && quiet_git rev-parse >/dev/null || die 6 "The headset day run needs the project's folder, with git in it."

umask 077
mkdir -p "$log_dir" || die 1 "Can't write into $log_dir"
log="$log_dir/headset-day-$(date +%Y%m%d-%H%M%S)-$$.log"
pipe=$(mktemp -d "${TMPDIR:-/tmp}/driverkit-day.XXXXXX") && mkfifo "$pipe/answers" && : >"$log" || die 1 "The run couldn't be prepared."
trap 'rm -rf "$pipe"' EXIT

kit_pid="" relay="" asked="" interrupted=0
# TERM and not INT: a program started in the background can have INT switched off, and what it starts then has too.
stop_kit() {
	interrupted=1
	asked=1
	[ -z "$kit_pid" ] || kill -TERM "$kit_pid" 2>/dev/null
	[ -z "$relay" ] || kill "$relay" 2>/dev/null
	exec 3>&- # with the relay gone too, a question that waits for its answer ends
}
trap stop_kit USR1 TERM INT HUP

exec 3<>"$pipe/answers" 4<&0
/bin/bash "$kit" "$@" <"$pipe/answers" >"$log" 2>&1 3>&- 4<&- &
kit_pid=$!
[ -z "$asked" ] || stop_kit
trap '' PIPE # the app may be gone; not before the kit started, which would have this from here
echo "$log"
(
	trap - USR1 TERM INT HUP
	while IFS= read -r answer; do printf '%s\n' "$answer" >&3; done
	exec 3>&-
	kill -USR1 $$
) <&4 >/dev/null 2>&1 &
relay=$!
exec 4<&-

while :; do
	interrupted=0
	wait "$kit_pid"
	code=$?
	[ "$interrupted" = 1 ] && kill -0 "$kit_pid" 2>/dev/null || break
done
# Stopped in the last moment of the wait: the kit's own code, if bash still knows it.
if [ "$interrupted" = 1 ]; then wait "$kit_pid" 2>/dev/null; again=$?; [ "$again" = 127 ] || code=$again; fi
trap '' USR1 TERM INT HUP
kill "$relay" 2>/dev/null

# Ctrl+C in a terminal leaves the flat 1080p mode and says how to go back. Here nobody could type that.
if [ -n "$asked" ] && grep -q "^Stopped. To put the display's mode back:" "$log"; then
	echo "Putting the screen's earlier mode back..." >>"$log"
	"$displays" restore >>"$log" 2>&1 || echo "THE SCREEN'S MODE WAS NOT PUT BACK." >>"$log"
fi
exit "$code"
