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
# A path for a log: the home folder's name is the user's.
short_path() {
	case $1 in "$HOME"/*) printf '~%s\n' "${1#"$HOME"}" ;; *) printf '%s\n' "$1" ;; esac
}

state_dir="$HOME/Library/Application Support/PSVR2-DriverKit"
log_dir="$HOME/Library/Logs/PSVR2-DriverKit"
# The only file that is read as settings (settings.sh). Beside the ones DriverKit has on Linux.
settings_file="${XDG_CONFIG_HOME:-$HOME/.config}/PSVR2-DriverKit/macos.conf"

usage() { awk 'NR < 5 { next } /^#/ { sub(/^# ?/, ""); print; next } { exit }' "$0"; }
bad_usage() { die 64 "$1 (--help explains the options)"; }

# False where only the scripts are, as in an app (Something.app/Contents/Resources/macos).
have_source() { [ -f "$root/monado/CMakeLists.txt" ] && [ -f "$root/macos/build-macos.sh" ]; }
# git, but only where it is really there: without Apple's command line tools, /usr/bin/git opens a window that offers them.
quiet_git() { xcode-select -p >/dev/null 2>&1 && git -C "$root" "$@" 2>/dev/null; }

default_build_dir() { printf '%s' "${DRIVERKIT_BUILD_DIR:-$root/build-macos-metal}"; }
absolute() { case $1 in /*) printf '%s' "$1" ;; *) printf '%s' "${PWD%/}/$1" ;; esac; }

# Whether $1 holds a runtime that can show a picture. If not, $problem says why.
build_ready() {
	local manifest="$1/openxr_monado-dev.json" library
	problem=""
	if [ ! -f "$manifest" ]; then
		problem="The driver isn't built yet in $1."
	elif ! library=$(plutil -extract runtime.library_path raw -o - "$manifest" 2>/dev/null) ||
		{ case $library in /*) ;; *) library="$1/$library" ;; esac; [ ! -f "$library" ]; }; then # OpenXR: relative to the file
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
#   boot                   the identifier macOS gave to the time since it was started (a new one at every start of the Mac)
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

# Whether process $1 or anything of group $1 is there.
something_at() {
	case $1 in '' | *[!0-9]* | 0* | 1) return 1 ;; esac
	look_at "$1" || [ -n "$(group_of "$1")" ]
}

run="" # the environment can have a variable of that name
value() { cat "$run/$1" 2>/dev/null; }

# Finds the last start: its folder in $run. False if there is none.
find_run() {
	local id
	id=$(cat "$state_dir/last" 2>/dev/null) || return 1
	case $id in run-*[!0-9-]* | '') return 1 ;; run-*) ;; *) return 1 ;; esac
	run="$state_dir/$id"
	[ -d "$run" ] || { run=""; return 1; }
}

boot_id() { sysctl -n kern.bootsessionuuid 2>/dev/null; }

# Whether the program in $run was started before the Mac was: then nothing of it can be left. macOS moves the time of its
# start when the clock is set, so the identifier decides. Only a record without one goes by the time, give or take a minute.
from_before_the_boot() {
	local started boot now
	boot=$(value boot)
	now=$(boot_id)
	if [ -n "$boot" ] && [ -n "$now" ]; then
		[ "$boot" != "$now" ]
		return
	fi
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
	[ ! -e "$run/exit" ] || return 0
	second=$(value pid2)
	if [ -n "$second" ] && [ "$second" != "$pid" ]; then
		# Either can be the right one, and what the program started can be there without it.
		if { something_at "$pid" || something_at "$second"; } && ! from_before_the_boot; then
			state=unsure left="${pid:-no number} or $second"
		fi
		return 0
	fi
	case $pid in '' | *[!0-9]* | 0* | 1) return 0 ;; esac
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
	[ "$(value mode)" != service ] || { printf "the one that monado-service has"; return; }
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

# What without_personal_data takes out. Very common words are left, they'd only spoil the report.
displays_path() { printf '%s' "${DRIVERKIT_DISPLAYS_TOOL:-$root/macos/tools/displays/build/displays}"; }
screen_list() { "$1" list 2>/dev/null | awk -v id="$2" '$1 == "Display" { p = $2 == id } p'; } # <tool> <number>: its part of the list
# A headset that shows the Mac's own picture gets one of its own: macOS mirrors a new screen on some Macs.
no_mirror() { ! screen_list "$1" "$2" | grep -q 'is mirroring another display' || "$1" extend "$2"; } # <tool> <number>
screen_offers() { screen_list "$1" "$2" | sed -nE 's/^ +\*? *([0-9]+x[0-9]+) @ ([0-9.]+) Hz.*/\1 \2/p'; } # "1920x1080 60", one to a line
offered_rate() { awk -v size="$1" -v want="$2" '$1 == size && $2 - want <= 0.5 && want - $2 <= 0.5 { print $2; exit }'; } # <size> <rate>, of those
# The same, but if the headset's own size isn't offered at that rate, at the other one that the headset has: a Mac may list only
# 120 Hz for it.
usable_rate() { # <size> <rate>, of those
	local all rate found
	all=$(cat)
	for rate in "$2" 89.91 119.88; do
		found=$(printf '%s\n' "$all" | offered_rate "$1" "$rate")
		[ -z "$found" ] || { echo "$found"; return 0; }
		[ "$1" = 4000x2040 ] || return 0
	done
}
other_rate() { [ -z "$(echo "x $2" | offered_rate x "$1")" ] || return 0; echo "Note: macOS doesn't offer 4000x2040 at $1 Hz for the headset's screen, so $2 Hz is used."; } # <wanted> <used>
offers_text() {
	awk 'NF { if (!($1 in r)) { o[++n] = $1; r[$1] = $2 } else r[$1] = r[$1] ", " $2 }
		END { for (i = 1; i <= n; i++) printf "%s%s at %s Hz", (i > 1 ? "; " : ""), o[i], r[o[i]]; if (!n) printf "nothing that can be read" }'
}
screen_now() { screen_list "$1" "$2" | sed -nE 's/^  current: ([0-9]+x[0-9]+) @ ([0-9.]+) Hz.*/\1@\2/p' | head -n 1; }

# The headset's screen gets the mode it had before launch.sh changed it. "screen" in the record says that there is something to
# do; whoever renames it does it. Only this one screen: "displays restore" would also change others that were set once.
put_screen_back() {
	local tool id old now text
	mv "$run/screen" "$run/screen-done" 2>/dev/null || return 0
	{ read -r tool; read -r id; read -r old; } <"$run/screen-done"
	"$tool" set "$id" "$old" >"$run/screen-says" 2>&1
	now=$(screen_now "$tool" "$id")
	if [ "$now" = "$old" ]; then
		text="The headset's screen is back in its earlier mode, $old."
	elif [ -z "$now" ]; then
		text="The headset's screen isn't there any more. Before the start it was at $old; look at it in System Settings > Displays when it is back."
	else
		text="The headset's screen could NOT be put back to $old, it is at $now. Change it in System Settings > Displays."
	fi
	echo "== $text" >>"$(value log)"
	echo "$text" >"$run/screen-back.new" && mv "$run/screen-back.new" "$run/screen-back"
}
# After the program has ended: waits for its watcher to do that, and does it if the watcher is gone.
settle_screen() {
	local n=0
	while [ "$n" -lt 150 ] && { [ -e "$run/screen" ] || [ -e "$run/screen-done" ]; } && [ ! -e "$run/screen-back" ]; do
		if [ -e "$run/screen" ] && ! look_at "$(value parent)"; then put_screen_back; fi
		n=$((n + 1))
		sleep 0.1
	done
}

personal_words() {
	id -un
	id -F
	id -F | tr -s ' ' '\n' | awk 'length > 2'
	scutil --get ComputerName
	scutil --get LocalHostName
	hostname
	hostname -s
	quiet_git config user.name
	{
		ioreg -rd1 -c IOPlatformExpertDevice
		ioreg -p IOUSB -l -w0
	} | sed -nE 's/.*"[^"]*Serial ?Number[^"]*" = "([^"]+)".*/\1/p'
}
without_personal_data() {
	PERSONAL_HOME=$HOME PERSONAL_WORDS=$(personal_words 2>/dev/null | grep -vixE 'root|admin|user|mac|localhost|.' | sort -u) \
		/usr/bin/perl "$app_dir/remove-personal-data.pl"
}
