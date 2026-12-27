#!/bin/bash
# The scripts as an app calls them: only HOME and a short PATH, no terminal, everything into one pipe, and copied into the
# app without the source
. "$(dirname "$0")/lib.sh"
fake="$T/my apps/fake app"
fake_app "$fake"
state="$home/Library/Application Support/PSVR2-DriverKit"

# As Finder starts an app: nothing else in the environment, no controlling terminal, standard input closed or empty. It fails
# after 40 seconds, if something keeps the pipe open. $from is the folder it is called from.
from=/
from_app() { # <script> [arguments]
	local s=$1; shift
	rc=0
	out=$(cd "$from" && env -i HOME="$home" PATH=/usr/bin:/bin:/usr/sbin:/sbin ${extra_env[@]+"${extra_env[@]}"} \
		perl -MPOSIX -e 'my $p = open(my $f, "-|") // die; if (!$p) { POSIX::setsid(); open STDERR, ">&", \*STDOUT; exec { $ARGV[0] } @ARGV or die }
			$SIG{ALRM} = sub { print "THE PIPE STAYED OPEN\n"; exit 99 }; alarm 40; print while <$f>; close $f; exit($? >> 8)' \
		"$app/$s" "$@" </dev/null) || rc=$?
}

everything() { # <what>: all scripts but build.sh, for a program from start to end
	from_app status.sh; is_code 1 "$1: nothing runs"; says "Program: nothing" "$1"; says "Driver: built, in $built" "$1"; says "Headset: " "$1"
	from_app launch.sh "$fake" term "two words"; is_code 0 "$1: launch"; says "Started $fake" "$1: launch"; says "Log: $home/" "$1: launch"
	from_app status.sh; is_code 0 "$1: runs"; says "Program: $fake is running" "$1: runs"; says "Headset in use: " "$1: runs"
	from_app launch.sh "$fake" term; is_code 4 "$1: launch twice"
	from_app stop.sh --wait 1; is_code 0 "$1: stop"; says "Stopped" "$1: stop"
	from_app launch.sh "$fake" exit 9; is_code 5 "$1: ends badly"; says "code 9" "$1: ends badly"
	from_app settings.sh; is_code 0 "$1: settings"; says "XRT_LOG" "$1: settings"
	from_app headset.sh; case $rc in 0 | 1 | 2 | 3) ok ;; *) bad "$1: headset.sh ended with $rc" "$out" ;; esac; says "Headset: " "$1"
	from_app check-packages.sh; case $rc in 0 | 1) ok ;; *) bad "$1: check-packages.sh ended with $rc" "$out" ;; esac
	from_app collect-logs.sh --output "$T/report $1.txt"; is_code 0 "$1: report"; check "$1: report" [ -s "$T/report $1.txt" ]
	from_app stop.sh; is_code 0 "$1: nothing to stop"
}

have_build; built=$build
everything "from Finder"
mkdir "$T/a folder"; from="$T/a folder"
mv "$build" "$T/other build"; sed -i '' "s|$build|$T/other build|" "$T/other build/openxr_monado-dev.json"
extra_env=("DRIVERKIT_BUILD_DIR=$T/other build"); built="$T/other build"
everything "another folder, DRIVERKIT_BUILD_DIR"
from_app build.sh --dry-run; is_code 0 "DRIVERKIT_BUILD_DIR"; says "other\\ build" "build.sh --dry-run"

# In an app: the scripts and macos/tools, no source, no git, and nothing there can be written
bundle="$T/Driver Kit.app/Contents/Resources"
mkdir -p "$bundle/macos/tools"; cp -R "$app" "$bundle/macos/app"; cp "$repo/macos/tools/port-state.sh" "$bundle/macos/tools/"
cp "$real_root/macos/tools/with-build-lock.sh" "$bundle/macos/tools/"
chmod -R a-w "$T/Driver Kit.app"
app="$bundle/macos/app"
everything "in an app"
from_app build.sh; is_code 6 "no source"; says "no source to build here" "no source"; says "DRIVERKIT_BUILD_DIR" "no source"
from_app build.sh --clean --build-dir "$T/other build"; is_code 6 "no source, --clean"; check "nothing was deleted" [ -e "$T/other build/openxr_monado-dev.json" ]
from_app build.sh --help; is_code 0 "no source, --help"
extra_env=()
from_app status.sh; is_code 1 "in an app, no build"; says "Driver: The driver isn't built yet" "in an app, no build"
from_app launch.sh "$fake" term; is_code 3 "in an app, no build"; says "DRIVERKIT_BUILD_DIR" "in an app, no build"; says_not "build.sh" "in an app, no build"
chmod -R u+w "$T/Driver Kit.app"
done_testing
