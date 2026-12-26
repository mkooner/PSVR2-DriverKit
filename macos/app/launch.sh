#!/bin/bash
# Copyright 2026, PSVR2-DriverKit contributors
# SPDX-License-Identifier: BSL-1.0
#
# Starts an OpenXR program on our driver. The driver is loaded into that program only; nothing is set up for the whole Mac.
# It goes on when this script ends: status.sh shows it, stop.sh ends it. One program at a time.
#
#   macos/app/launch.sh [--simulated] [--build-dir FOLDER] PROGRAM [its arguments...]
#   macos/app/launch.sh --headset --display-id N [--build-dir FOLDER] PROGRAM [its arguments...]
#
#   --simulated    a made-up headset, with the picture in a window on this Mac's screen (this is the default)
#   --headset      the real headset. Not tried with one yet
#   --display-id   the headset's screen, by the number that "macos/tools/displays/build/displays list" shows
#   --build-dir    the driver's build folder (default: build-macos-metal in this project, or $DRIVERKIT_BUILD_DIR)
#
# PROGRAM is a program or an app (Something.app). What comes after it goes to the program as it is.
# Example: macos/app/launch.sh /path/to/hello_xr -g Vulkan2
#
# What the program says goes to ~/Library/Logs/PSVR2-DriverKit/launch-<time>.log. Settings: settings.sh.
#
# Exit codes: 0 started, 3 the driver isn't built, 4 another program already runs, 5 the program ended at once with an
# error, 6 PROGRAM can't be started, 7 the headset or its screen isn't there, 64 wrong option.

. "$(dirname "${BASH_SOURCE[0]}")/common.sh"
. "$app_dir/settings-list.sh"

given=("$@")
mode=simulated
display=""
build=$(default_build_dir)
while [ $# -gt 0 ]; do
	case $1 in
	--simulated) mode=simulated ;;
	--headset) mode=headset ;;
	--display-id | --build-dir)
		[ $# -ge 2 ] && [ -n "$2" ] || bad_usage "$1 needs a value"
		if [ "$1" = --build-dir ]; then build=$2; else display=$2; fi
		shift
		;;
	-h | --help) usage; exit 0 ;;
	--) shift; break ;;
	-*) bad_usage "Unknown option: $1" ;;
	*) break ;;
	esac
	shift
done
[ $# -gt 0 ] && [ -n "$1" ] || bad_usage "Which program?"
case $display in *[!0-9]*) bad_usage "--display-id needs a number" ;; esac
build=$(absolute "$build")
program=$(absolute "$1")
shift

case $program in
*.app | *.app/)
	program=${program%/}
	name=$(plutil -extract CFBundleExecutable raw -o - "$program/Contents/Info.plist" 2>/dev/null) ||
		die 6 "$program has no program in it."
	program="$program/Contents/MacOS/$name"
	;;
*.exe | *.EXE) die 6 "$program is a Windows program. Those don't run on a Mac." ;;
esac
[ -f "$program" ] || die 6 "Program not found: $program"
[ -x "$program" ] || die 6 "Not a program that can be started: $program"
build_ready "$build" || die 3 "$problem
Build it with: macos/app/build.sh"

if [ "$mode" = headset ]; then
	[ -n "$display" ] || bad_usage "--headset also needs --display-id"
	headset=$(/bin/bash "$app_dir/headset.sh") || die 7 "$headset"
	displays=${DRIVERKIT_DISPLAYS_TOOL:-$root/macos/tools/displays/build/displays}
	[ -x "$displays" ] || die 7 "The tool that lists the screens isn't built yet. Build it with: macos/tools/displays/build.sh"
	# The picture covers the whole screen, so it must not be the one the user works on.
	"$displays" list 2>/dev/null | grep -q "^Display $display (external)" ||
		die 7 "Screen $display isn't an external screen that is connected now. The list: $displays list"
fi

# From here one start at a time. lockf runs this script again, holding the lock until it ends.
mkdir -p "$state_dir" "$log_dir"
if [ "${DRIVERKIT_LOCKED:-}" != "$PPID" ]; then
	exec /bin/bash -c 'DRIVERKIT_LOCKED=$$; export DRIVERKIT_LOCKED; exec /usr/bin/lockf -k "$@"' lock \
		"$state_dir/lock" /bin/bash "$app_dir/launch.sh" "${given[@]}"
fi
unset DRIVERKIT_LOCKED

if find_run; then
	! is_running || die 4 "$(value program) is already running. Stop it first: macos/app/stop.sh"
	rm -rf "$run"
fi

read_settings
[ -z "$settings_wrong" ] || printf 'These lines of %s are not used:\n%s' "$settings_file" "$settings_wrong"
export XRT_LOG="${XRT_LOG:-info}" PSVR2_LOG="${PSVR2_LOG:-info}"
export XR_RUNTIME_JSON="$build/openxr_monado-dev.json"
if [ "$mode" = headset ]; then
	export SIMULATED_ENABLE=0 XRT_MACOS_WINDOWED=0 XRT_MACOS_DISPLAY_ID="$display" XRT_MACOS_FLAT="${XRT_MACOS_FLAT:-1}"
else
	export SIMULATED_ENABLE=1 XRT_MACOS_WINDOWED=1
	unset XRT_MACOS_DISPLAY_ID
fi

id="$(date +%Y%m%d-%H%M%S)-$$"
run="$state_dir/run-$id"
log="$log_dir/launch-$id.log"
mkdir -m 700 "$run" && mkfifo -m 600 "$run/stdin" || die 1 "Can't write into $state_dir"
printf '%s\n' "$program" >"$run/program"
printf '%s\n' "$mode" >"$run/mode"
printf '%s\n' "$log" >"$run/log"
{
	echo "== launch.sh, $(date '+%Y-%m-%d %H:%M:%S')"
	echo "== program: $program"
	[ $# = 0 ] || { printf '== arguments:'; printf ' %q' "$@"; echo; }
	echo "== headset: $mode${display:+, screen $display}"
	echo "== build: $build"
} >"$log" || die 1 "Can't write $log"

# A process of its own looks after the program and notes how it ended. "set -m" gives each a process group of its own: closing
# the terminal or Ctrl+C there doesn't reach them, and stop.sh reaches what the program itself started.
set -m
(
	set -m # a subshell starts without it
	trap '' HUP
	# Opened for reading and writing, the pipe never ends: programs like hello_xr quit when their input does.
	"$program" "$@" <>"$run/stdin" >>"$log" 2>&1 &
	echo $! >"$run/pid.new" && mv "$run/pid.new" "$run/pid"
	wait $!
	echo $? >"$run/exit.new" && mv "$run/exit.new" "$run/exit"
) </dev/null >/dev/null 2>&1 &
looks_after=$!
disown
set +m
echo "$looks_after" >"$run/parent"
echo "${run##*/}" >"$state_dir/last"

# Which process it is, once it has turned from a copy of this script into the program.
own=$(ps -ww -o command= -p "$looks_after")
for _ in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20 21 22 23 24 25 26 27 28 29 30; do
	pid=$(value pid)
	[ ! -e "$run/exit" ] || break
	if look_at "$pid" && [ "$(ps -ww -o command= -p "$pid")" != "$own" ]; then break; fi
	sleep 0.1
done
if look_at "$pid"; then
	printf '%s\n' "$ps_path" >"$run/path"
	printf '%s\n' "$ps_start" >"$run/start"
fi

# Most mistakes show at once.
for _ in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15; do
	[ ! -e "$run/exit" ] || break
	sleep 0.1
done
if [ -e "$run/exit" ]; then
	code=$(value exit)
	[ "$code" != 0 ] || { echo "$program has already ended, without an error. Log: $log"; exit 0; }
	echo "$program ended at once with code $code. The end of its log:" >&2
	tail -n 15 "$log" | sed 's/^/  /' >&2
	die 5 "All of it: $log"
fi
echo "Started $program (process $pid, $mode headset)."
echo "Log: $log"
echo "Stop it with: macos/app/stop.sh"
