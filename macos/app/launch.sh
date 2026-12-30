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
#   --headset      the real headset. Not tried with one yet. Its screen is set to the picture's size and rate (settings.sh)
#                  while the program runs; the mode it had before comes back when the program ends
#   --display-id   the headset's screen, by the number that "macos/tools/displays/build/displays list" shows
#   --build-dir    the driver's build folder (default: build-macos-metal in this project, or $DRIVERKIT_BUILD_DIR)
#
# PROGRAM is a program or an app (Something.app). What comes after it goes to the program as it is.
# It can be a Windows program (.exe) too: it runs with the tools that macos/pcvr.sh has, and always through monado-service,
# which has to run already and has the headset, so --simulated and --headset change nothing for it. "--graphics directx" or
# "--graphics vulkan" says what it draws with; without it both are there.
# "--xrizer", for both kinds: SteamVR games go to our driver through Xrizer (macos/pcvr.sh). Without it Xrizer isn't used.
# Alloy: the VR games it opens go to our driver too, through monado-service (macos/pcvr-launcher-hook.c). Only settings are
# passed to it; nothing of Alloy or its games is changed.
# Example: macos/app/launch.sh /path/to/hello_xr -g Vulkan2
#
# With --headset it waits up to about 15 seconds for the driver to say which headset it uses. Ctrl+C during that time ends
# only the waiting: the program goes on, unchecked. status.sh shows which headset it got, stop.sh ends it. A program that
# opens the driver later isn't stopped either. What a program starts belongs to it, unless that makes itself independent
# (a process group of its own): the scripts don't see such a process.
#
# What the program says goes to ~/Library/Logs/PSVR2-DriverKit/launch-<time>.log. Settings: settings.sh.
#
# Exit codes: 0 started, 3 the driver isn't built, 4 another program already runs, 5 the program ended at once with an
# error, 6 PROGRAM can't be started, 7 the headset or its screen isn't there, 8 --headset, but the driver used the made-up
# headset (the program is stopped then), 9 the screen doesn't offer the mode, or doesn't take it, 64 wrong option. 129, 130 or 143: interrupted; if the program was started, it goes on.

. "$(dirname "$(/usr/bin/readlink -f "${BASH_SOURCE[0]}")")/common.sh" || exit 1
. "$app_dir/settings-list.sh"

given=("$@")
mode=simulated
display=""
build=$(default_build_dir)
graphics=() xrizer=0 opens_games=0
while [ $# -gt 0 ]; do
	case $1 in
	--simulated) mode=simulated ;;
	--headset) mode=headset ;;
	--display-id | --build-dir)
		[ $# -ge 2 ] && [ -n "$2" ] || bad_usage "$1 needs a value"
		if [ "$1" = --build-dir ]; then build=$2; else display=$2; fi
		shift
		;;
	--graphics)
		case ${2:-} in directx | vulkan) graphics=(--graphics "$2") ;; *) bad_usage "--graphics is directx or vulkan" ;; esac
		shift
		;;
	--xrizer) xrizer=1 ;;
	-h | --help) usage; exit 0 ;;
	--) shift; break ;;
	-*) bad_usage "Unknown option: $1" ;;
	*) break ;;
	esac
	shift
done
[ $# -gt 0 ] && [ -n "$1" ] || bad_usage "Which program?"
case $display in *[!0-9]*) bad_usage "--display-id needs a number" ;; esac
[ -z "$display" ] || [ "$mode" = headset ] || bad_usage "--display-id is only for --headset"
build=$(absolute "$build")
program=$(absolute "$1")
shift

case $program in
*.app | *.app/)
	program=${program%/}
	name=$(plutil -extract CFBundleExecutable raw -o - "$program/Contents/Info.plist" 2>/dev/null) ||
		die 6 "$program has no program in it."
	[ "$(plutil -extract CFBundleIdentifier raw -o - "$program/Contents/Info.plist" 2>/dev/null)" != in.co.flake.Alloy ] || opens_games=1
	program="$program/Contents/MacOS/$name"
	;;
*.[eE][xX][eE]) mode=service display="" ;;
esac
[ -f "$program" ] || die 6 "Program not found: $program"
[ "$mode" = service ] || [ -x "$program" ] || die 6 "Not a program that can be started: $program"
if [ "$mode" = service ]; then
	case $(/bin/bash "$app_dir/../service.sh" status 2>/dev/null) in running*) ;; *) die 6 "Windows programs need monado-service. Start Monado OpenXR first." ;; esac
elif ! build_ready "$build"; then
	if have_source; then die 3 "$problem
Build it with: macos/app/build.sh"; fi
	die 3 "$problem
There is no source to build here. Give the folder of a finished build with --build-dir or DRIVERKIT_BUILD_DIR."
fi

if [ "$mode" = headset ]; then
	[ -n "$display" ] || bad_usage "--headset also needs --display-id"
	headset=$(/bin/bash "$app_dir/headset.sh") || die 7 "$headset"
	displays=$(displays_path)
	[ -x "$displays" ] || die 7 "The tool that lists the screens isn't built yet. Build it with: macos/tools/displays/build.sh$(
		have_source || printf '\n%s' "There is no source to build here: set DRIVERKIT_DISPLAYS_TOOL to a finished one.")"
	no_mirror "$displays" "$display" >/dev/null 2>&1
	# The picture covers the whole screen, so it must not be the one the user works on.
	screen=$("$displays" list 2>/dev/null | grep "^Display $display (external)") ||
		die 7 "Screen $display isn't an external screen that is connected now. The list: $displays list"
	case $screen in *", main screen"*)
		die 7 "Screen $display is this Mac's main screen, with the menu bar. The picture would cover it. Make another one the main screen in System Settings > Displays." ;;
	esac
fi

# From here one start at a time. lockf runs this script again, holding the lock until it ends.
mkdir -p "$state_dir" "$log_dir"
if [ "${DRIVERKIT_LOCKED:-}" != "$PPID" ]; then
	exec /bin/bash -c 'DRIVERKIT_LOCKED=$$; export DRIVERKIT_LOCKED; exec /usr/bin/lockf -k "$@"' lock \
		"$state_dir/lock" /bin/bash "$app_dir/launch.sh" "${given[@]}"
fi
unset DRIVERKIT_LOCKED

if find_run; then
	look_up
	[ "$state" != running ] || die 4 "$(value program) is already running. Stop it first: macos/app/stop.sh"
	[ "$state" != unsure ] || die 4 "Not started. $(unsure_text)"
	from_before_the_boot || settle_screen # an app that just ended: its screen first
	rm -rf "$run"
fi

start=("$program" "$@")
if [ "$mode" = service ]; then
	[ "$xrizer" = 0 ] || graphics+=(--xrizer)
	/bin/bash "$app_dir/../pcvr.sh" ready ${graphics[@]+"${graphics[@]}"} || die 6 "Not started: the tools for Windows programs aren't ready."
	start=(/bin/bash "$app_dir/../pcvr.sh" run ${graphics[@]+"${graphics[@]}"} "$program" "$@")
elif [ "$xrizer" = 1 ]; then
	# For the Windows games that this program opens, if it passes its settings on to its Wine. There "Z:" is this Mac's disk.
	folder=$(/bin/bash "$app_dir/../pcvr.sh" xrizer-for-launchers) || die 6 "Not started: Use Xrizer is on, but Xrizer isn't ready."
	VR_OVERRIDE="Z:$(printf '%s' "$folder" | tr / '\\')"
	export VR_OVERRIDE WINEPATH="$VR_OVERRIDE${WINEPATH:+;$WINEPATH}"
fi

read_settings
[ -z "$settings_wrong" ] || printf 'These lines of %s are not used:\n%s' "$settings_file" "$settings_wrong"
export XRT_LOG="${XRT_LOG:-info}" PSVR2_LOG="${PSVR2_LOG:-info}"
export XRT_COMPOSITOR_LOG="${XRT_COMPOSITOR_LOG:-$XRT_LOG}" # the part that makes the picture has a level of its own
# As the DriverKit window has it for a new user on every system; the driver alone would take 140.
export XRT_COMPOSITOR_SCALE_PERCENTAGE="${XRT_COMPOSITOR_SCALE_PERCENTAGE:-100}"
export XR_RUNTIME_JSON="$build/openxr_monado-dev.json"
if [ "$opens_games" = 1 ]; then
	if folder=$(/bin/bash "$app_dir/../pcvr.sh" for-launchers); then
		XR_RUNTIME_JSON="Z:$(printf '%s' "$folder/wineopenxr64.json" | tr / '\\')" # its games read this, not the launcher
		export CX_APPLEGPTK_LIBD3DSHARED_PATH="$folder/libpcvr_launcher_hook.dylib" PSVR2_LAUNCHER_PARTS="$folder"
		export MWXR_NATIVE_RUNTIME_JSON="$folder/driver/openxr_monado.json"
	else
		echo "Its VR games don't reach the headset until these tools are there."
	fi
fi
# In the app: its own MoltenVK, for the driver and for an app that brings none.
[ ! -f "$build/vulkan/MoltenVK_icd.json" ] || export VK_DRIVER_FILES="${VK_DRIVER_FILES:-$build/vulkan/MoltenVK_icd.json}"
if [ "$mode" = service ]; then
	cd "$(dirname "$program")" || die 6 "Can't open the program's folder." # where Windows starts it
elif [ "$mode" = headset ]; then
	unset OXR_NO_PRINTING OXR_NO_PRINTING_STDERR # the log has to say which headset is used
	export SIMULATED_ENABLE=0 XRT_MACOS_WINDOWED=0 XRT_MACOS_DISPLAY_ID="$display" XRT_MACOS_FLAT="${XRT_MACOS_FLAT:-0}"
	# The screen's own mode decides what the headset shows, so it has to be the one the driver draws for.
	# (The size can only be changed from the terminal, for tests.)
	size=${PSVR2_MACOS_PANEL_SIZE:-4000x2040} rate=${PSVR2_REFRESH_HZ:-89.91}
	if [ "$XRT_MACOS_FLAT" != 0 ]; then
		if [ "$size" != 4000x2040 ] || [ -n "${PSVR2_REFRESH_HZ:-}" ]; then
			echo "Note: Flat screen is on (XRT_MACOS_FLAT=1), so the refresh rate you chose doesn't count."
		fi
		size=1920x1080 rate=60
		unset PSVR2_MACOS_PANEL_SIZE
	fi
	offered=$(screen_offers "$displays" "$display")
	exact=$(printf '%s\n' "$offered" | usable_rate "$size" "$rate")
	[ -n "$exact" ] || die 9 "Not started, and nothing was changed: macOS doesn't offer $size at $rate Hz for the headset's screen. It offers: $(
		printf '%s\n' "$offered" | offers_text)."
	other_rate "$rate" "$exact"
	mode_wanted="$size@$exact"
	mode_before=$(screen_now "$displays" "$display")
	[ -n "$mode_before" ] || die 9 "Not started, and nothing was changed: the mode of the headset's screen can't be read, so it couldn't be put back."
	export PSVR2_REFRESH_HZ="$exact"
	[ "$XRT_MACOS_FLAT" != 0 ] || export PSVR2_MACOS_PANEL_SIZE="$size"
else
	export SIMULATED_ENABLE=1 XRT_MACOS_WINDOWED=1
	[ "${PSVR2_MACOS_PANEL_SIZE:-4000x2040}" = 4000x2040 ] || echo "Note: the picture size does nothing with the simulated headset."
	unset XRT_MACOS_DISPLAY_ID
fi

id="$(date +%Y%m%d-%H%M%S)-$$"
run="$state_dir/run-$id"
log="$log_dir/launch-$id.log"
mkdir -m 700 "$run" && mkfifo -m 600 "$run/stdin" || die 1 "Can't write into $state_dir"
printf '%s\n' "$program" >"$run/program"
printf '%s\n' "$mode" >"$run/mode"
printf '%s\n' "$log" >"$run/log"
boot_id >"$run/boot"
{
	echo "== launch.sh, $(date '+%Y-%m-%d %H:%M:%S')"
	echo "== program: $(short_path "$program")"
	[ $# = 0 ] || { printf '== arguments:'; printf ' %q' "$@"; echo; }
	echo "== headset: $mode${display:+, screen $display}"
	echo "== build: $(short_path "$build")"
	[ "$mode" != headset ] || echo "== the screen: $mode_wanted, before: $mode_before"
} >"$log" || die 1 "Can't write $log"

# A process of its own watches the program until nothing of it is left, and notes how it ended. "set -m" gives each a
# process group of its own: closing the terminal or Ctrl+C there doesn't reach them, and stop.sh reaches what the program
# itself started.
# Ctrl+C, or the app that called this script ending it, waits until the start is written down: nobody could stop the program
# otherwise.
interrupted=""
trap 'interrupted=130' INT
trap 'interrupted=143' TERM
trap 'interrupted=129' HUP
if [ "$mode" = headset ] && [ "$mode_wanted" != "$mode_before" ]; then
	echo "${run##*/}" >"$state_dir/last" # should this script be ended by force here, the next one puts the screen back
	printf '%s\n' "$displays" "$display" "$mode_before" >"$run/screen"
	"$displays" set "$display" "$mode_wanted" >>"$log" 2>&1
	set_code=$?
	if [ "$set_code" != 0 ] || [ -n "$interrupted" ]; then
		put_screen_back
		back=$(value screen-back)
		rm -rf "$run"
		[ -z "$interrupted" ] || exit "$interrupted"
		die 9 "Not started: the headset's screen didn't take $mode_wanted (code $set_code). $back Log: $log"
	fi
fi
set -m
(
	set -m # a subshell starts without it
	trap '' HUP
	# Opened for reading and writing, the pipe never ends: programs like hello_xr quit when their input does.
	"${start[@]}" <>"$run/stdin" >>"$log" 2>&1 &
	pid=$!
	echo "$pid" >"$run/pid.new" && mv "$run/pid.new" "$run/pid"
	echo "$pid" >"$run/pid2" # second: a missing copy doesn't count as a wrong one
	wait "$pid"
	code=$?
	while [ -n "$(group_of "$pid")" ]; do sleep 0.5; done
	put_screen_back
	echo "$code" >"$run/exit.new" && mv "$run/exit.new" "$run/exit"
) </dev/null >/dev/null 2>&1 &
watcher=$!
disown
set +m
echo "$watcher" >"$run/parent"
echo "${run##*/}" >"$state_dir/last"
# Twice, as Ctrl+C can end the "ps" in it.
look_at "$watcher" || look_at "$watcher" && printf '%s\n' "$ps_start" >"$run/parent-start"
[ -z "$interrupted" ] || exit "$interrupted"
# From here it ends at once. Without these, bash overlooks a Ctrl+C that comes just as a program it waits for ends well.
trap 'exit 130' INT
trap 'exit 143' TERM
trap 'exit 129' HUP

# Which process it is, once it has turned from a copy of this script into the program.
own=$(ps -ww -o command= -p "$watcher")
for _ in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20 21 22 23 24 25 26 27 28 29 30; do
	pid=$(value pid)
	[ ! -e "$run/exit" ] || break
	[ -z "$pid" ] || look_at "$pid" || break
	if [ -n "$pid" ] && [ "$(ps -ww -o command= -p "$pid")" != "$own" ]; then break; fi
	sleep 0.1
done
if look_at "$pid"; then
	printf '%s\n' "$ps_path" >"$run/path"
	printf '%s\n' "$ps_start" >"$run/start"
fi

# Most mistakes show at once. With SIMULATED_ENABLE=0 the driver never takes the made-up headset by itself, but builds from
# before WP-15 do. Each round takes longer than its 0.1 seconds, on a busy Mac much longer, so the clock counts too.
n=0
SECONDS=0
while [ "$n" -lt 100 ] && [ "$SECONDS" -lt 15 ] && [ ! -e "$run/exit" ]; do
	read_head
	if [ "$mode" = headset ]; then [ "$head" != simulated ] || break; fi
	if [ "$n" -ge 15 ]; then [ "$mode" = headset ] && [ "$head" = unknown ] || break; fi
	n=$((n + 1))
	sleep 0.1
done
read_head
if [ "$mode" = headset ] && [ "$head" = simulated ]; then
	# First the stop: if nobody reads what this script says any more, saying it would end the script.
	stopped=$([ -e "$run/exit" ] || /bin/bash "$app_dir/stop.sh" --wait 3 2>&1)
	echo "The driver didn't open the PS VR2 and used the made-up headset instead.${stopped:+
$stopped}" >&2
	die 8 "Log: $log"
fi
if [ -e "$run/exit" ]; then
	code=$(value exit)
	value screen-back >&2
	[ "$code" != 0 ] || { echo "$program has already ended, without an error. Log: $log"; exit 0; }
	echo "$program ended at once with code $code. The end of its log:" >&2
	tail -n 15 "$log" | without_personal_data | sed 's/^/  /' >&2 # the headset's serial number can be in it
	die 5 "All of it: $log"
fi
look_up
echo "Started $program (process $left)."
echo "Headset in use: $(head_text)"
if [ "$mode" = headset ]; then
	echo "The headset's screen: $mode_wanted.$([ "$mode_wanted" = "$mode_before" ] || echo " Its earlier mode, $mode_before, comes back when the program ends.")"
fi
echo "Log: $log"
echo "Stop it with: macos/app/stop.sh"
