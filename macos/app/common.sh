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
#   pid, start, path   which process it is
#   parent             the process that looks after it and writes its exit code into "exit"
#   program, mode, log what status.sh shows
#   stdin              a pipe that is the program's standard input
#

# What ps says of process $1 now, into ps_parent, ps_start and ps_path. False if there is none.
look_at() {
	local line stat a b c d e
	case $1 in '' | *[!0-9]*) return 1 ;; esac
	line=$(TZ=UTC LC_ALL=C ps -ww -o ppid=,stat=,lstart=,comm= -p "$1" 2>/dev/null) || return 1
	read -r ps_parent stat a b c d e ps_path <<<"$line"
	ps_start="$a $b $c $d $e"
	case $stat in Z*) return 1 ;; esac
}

value() { cat "$run/$1" 2>/dev/null; }

# Finds the last start: its folder in $run. False if there is none.
find_run() {
	local id
	id=$(cat "$state_dir/last" 2>/dev/null) || return 1
	case $id in run-*[!0-9-]* | '') return 1 ;; run-*) ;; *) return 1 ;; esac
	run="$state_dir/$id"
	[ -d "$run" ]
}

# Whether the program of $run still runs. A process number alone proves nothing, macOS uses them again: the start time has
# to be the same, and the program's path too. The path may differ only while the process still belongs to the one that
# started it (a start script that turned into the real program).
is_running() {
	look_at "$(value pid)" || return 1
	[ -s "$run/start" ] && [ "$ps_start" = "$(value start)" ] || return 1
	[ "$ps_path" = "$(value path)" ] || [ "$ps_parent" = "$(value parent)" ]
}
# Something else has that number now.
number_reused() { look_at "$(value pid)" && ! is_running; }
