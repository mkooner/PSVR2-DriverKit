# Copyright 2026, PSVR2-DriverKit contributors
# SPDX-License-Identifier: BSL-1.0
#
# Shared by the scripts in this folder (sourced, not run). Works with macOS's own bash 3.2.
set -u

app_dir=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
root=$(cd "$app_dir/../.." && pwd)
# Started from an app or by launchd, PATH can be short. What is on it already goes first.
export PATH="${PATH:-/usr/bin}:/usr/bin:/bin:/usr/sbin:/sbin"
brew_prefix=${HOMEBREW_PREFIX:-/opt/homebrew}

die() { # <exit code> <message>
	echo "$2" >&2
	exit "$1"
}

[ "$(uname -s)" = Darwin ] || die 1 "This script is for macOS."
[ -n "${HOME:-}" ] || die 1 "HOME is not set."

# Everything these scripts write is in these two folders of the user's.
state_dir="$HOME/Library/Application Support/PSVR2-DriverKit"
log_dir="$HOME/Library/Logs/PSVR2-DriverKit"
# The only file that is read as settings (settings.sh). Beside the ones DriverKit has on Linux.
settings_file="${XDG_CONFIG_HOME:-$HOME/.config}/PSVR2-DriverKit/macos.conf"

usage() { awk 'NR < 5 { next } /^#/ { sub(/^# ?/, ""); print; next } { exit }' "$0"; }
bad_usage() { die 64 "$1 (--help explains the options)"; }

default_build_dir() { printf '%s' "${DRIVERKIT_BUILD_DIR:-$root/build-macos-metal}"; }
absolute() { case $1 in /*) printf '%s' "$1" ;; *) printf '%s' "${PWD%/}/$1" ;; esac; }

# Whether $1 holds a runtime that can show a picture. If not, $problem says why.
build_ready() {
	local manifest="$1/openxr_monado-dev.json" library
	problem=""
	if [ ! -f "$manifest" ]; then
		problem="The driver isn't built yet in $1."
	elif ! library=$(plutil -extract runtime.library_path raw -o - "$manifest" 2>/dev/null) || [ ! -f "$library" ]; then
		problem="The build in $1 isn't complete: the runtime library is missing."
	elif [ -f "$1/CMakeCache.txt" ] && ! grep -q '^XRT_MACOS_METAL_HANDLES:BOOL=ON' "$1/CMakeCache.txt"; then
		problem="The build in $1 can't show a picture: it was made without XRT_MACOS_METAL_HANDLES=ON."
	fi
	[ -z "$problem" ]
}

#
# The program that launch.sh started last. Each start has a folder of its own, $state_dir/run-<time>-<number>:
#   pid, start, path       which process it is. It leads a process group with the same number, which has what it started
#   pid2                   the process number once more: if the two differ, the record was edited and proves nothing
#   parent, parent-start   the watcher: a process that stays until the whole group is gone and then writes "exit"
#   exit                   the program's exit code. Once it is there, nothing of this start is left
#   program, mode, log     what status.sh shows
#   stdin                  a pipe that is the program's standard input
#

# What ps says of process $1 now, into ps_parent, ps_start and ps_path. False if there is none.
look_at() {
	local line stat a b c d e
	# 0 and 1 aren't programs of ours, and as a group they would mean this script's own or every process.
	case $1 in '' | *[!0-9]* | 0* | 1) return 1 ;; esac
	line=$(TZ=UTC LC_ALL=C ps -ww -o ppid=,stat=,lstart=,comm= -p "$1" 2>/dev/null) || return 1
	read -r ps_parent stat a b c d e ps_path <<<"$line"
	ps_start="$a $b $c $d $e"
	case $stat in Z*) return 1 ;; esac
}
# The processes in group $1, on one line.
group_of() { ps -ax -o pgid=,pid=,stat= | awk -v g="$1" '$1 == g && $3 !~ /^Z/ { printf "%s%s", n++ ? " " : "", $2 }'; }

value() { cat "$run/$1" 2>/dev/null; }

# Finds the last start: its folder in $run. False if there is none.
find_run() {
	local id
	id=$(cat "$state_dir/last" 2>/dev/null) || return 1
	case $id in run-*[!0-9-]* | '') return 1 ;; run-*) ;; *) return 1 ;; esac
	run="$state_dir/$id"
	[ -d "$run" ]
}

# Whether the program in $run was started before the Mac was: then nothing of it can be left. A minute's difference doesn't
# count, the clock may have been set since.
from_before_the_boot() {
	local started boot
	started=$(stat -f %m "$run/parent" 2>/dev/null) || return 1 # written once, at the start
	boot=$(sysctl -n kern.boottime | sed -E 's/^\{ sec = ([0-9]+),.*/\1/')
	case $boot in '' | *[!0-9]*) return 1 ;; esac
	[ "$started" -lt $((boot - 60)) ]
}

# What is left of the start in $run, into $state, with the process numbers in $left ($apart: the program, if it left its group):
#   running   it runs, and it is certain that these processes belong to it
#   ended     nothing is left
#   reused    nothing is left; another program has its process number now
#   unsure    a group with its number is there, but nothing proves that it is the same one
# A number alone proves nothing, macOS uses them again. It is the program if the start time is the same and its path too;
# the path may differ while the watcher is its parent (a start script that turned into the program). When the program has
# ended but others of its group haven't, the watcher proves it: it stays only while the group does, and macOS gives nobody
# a number that a group still has.
look_up() {
	local pid second parent watched=0
	state=ended left="" apart=""
	pid=$(value pid)
	case $pid in '' | *[!0-9]* | 0* | 1) return 0 ;; esac
	[ ! -e "$run/exit" ] || return 0
	second=$(value pid2)
	if [ -n "$second" ] && [ "$second" != "$pid" ]; then
		if { look_at "$pid" || look_at "$second"; } && ! from_before_the_boot; then state=unsure left="$pid or $second"; fi
		return 0
	fi
	parent=$(value parent)
	if look_at "$parent" && [ -s "$run/parent-start" ] && [ "$ps_start" = "$(value parent-start)" ]; then watched=1; fi
	left=$(group_of "$pid")
	if look_at "$pid"; then
		state=reused
		if [ "$ps_start" = "$(value start)" ] && { [ "$ps_path" = "$(value path)" ] || [ "$ps_parent" = "$parent" ]; } ||
			[ "$watched" = 1 -a "$ps_parent" = "$parent" ]; then
			state=running
			case " $left " in *" $pid "*) ;; *) apart=$pid left="$pid${left:+ $left}" ;; esac
		fi
	elif [ -n "$left" ]; then
		if [ "$watched" = 1 ]; then state=running; elif from_before_the_boot; then left=""; else state=unsure; fi
	fi
}
unsure_text() { echo "Something may be left of $(value program) (process $left), but this script can't be certain that it is the same program. Look at it in Activity Monitor and end it there."; }

# Which headset the driver uses, as the log says, into $head: simulated, psvr2, unknown, or the driver's name for another one.
# The driver writes "head: NAME (...), view count: 2" when it starts and "Head: 'NAME'" when the program asks for the headset.
# The lines launch.sh wrote start with "==".
read_head() {
	local names
	names=$(LC_ALL=C sed -n -E -e '/^==/d' -e "s/^[[:space:]]+head: (.*) \\(.*\\), view count: [0-9]+.*/\\1/p" -e "s/^[[:space:]]+Head: '(.*)'.*/\\1/p" \
		"$(value log)" 2>/dev/null | grep -vxF '<none>')
	case $names in
	*"Simulated HMD"*) head=simulated ;;
	*"PS VR2 HMD"*) head=psvr2 ;;
	'') head=unknown ;;
	*) head=${names##*$'\n'} ;;
	esac
}
head_text() { # after read_head
	case $head in
	simulated)
		printf 'the made-up one (simulated)'
		[ "$(value mode)" != headset ] || printf '. --headset was asked for, but the picture is not in the PS VR2'
		;;
	psvr2) printf 'PS VR2, as the log says' ;;
	unknown) printf 'not known yet, the log does not say. Asked for: %s' "$(value mode | sed 's/^headset$/PS VR2/')" ;;
	*) printf '%s, as the log says' "$head" ;;
	esac
}
