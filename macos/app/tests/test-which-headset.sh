#!/bin/bash
# Which headset the driver uses, as launch.sh and status.sh read it from the log
. "$(dirname "$0")/lib.sh"
fake="$T/my apps/fake app"
fake_app "$fake"
have_build
state="$home/Library/Application Support/PSVR2-DriverKit"
run_dir() { echo "$state/$(cat "$state/last")"; }
gone() { ! kill -0 "$1" 2>/dev/null; }
# Screen 5 has the headset's own mode already. The changes of its mode are tested in test-launch.sh.
printf '#!/bin/bash\n[ "$1" = list ] || exit 0\nprintf "%%s\\n" "Display 5 (external), vendor 0x4DD9, model 0x1234, 10 cm x 10 cm" "  current: 4000x2040 @ 89.91 Hz" "   * 4000x2040 @ 89.91 Hz" "     1920x1080 @ 60 Hz"\n' >"$T/displays"; chmod +x "$T/displays"
extra_env=("DRIVERKIT_DISPLAYS_TOOL=$T/displays")
IOREG_STATE=usb

# The headset in use is the one the driver's log names, not the one that was asked for
says_head() { # <file> <seconds before> <the driver's name for it>: a program whose log has the driver's lines
	printf '#!/bin/bash\nsleep %s\nprintf "\\tIn roles:\\n\\t\\thead: %s (%s), view count: 2\\n\\t\\teyes: <none> (<none>)\\n"\nexec "%s" "$@"\n' "$2" "$3" "$3" "$fake" >"$1"
	chmod +x "$1"
}
# From a terminal or an app: a group of its own, interrupted with Ctrl+C's signal (or another) after some seconds
interrupt() { # <signal> <after> <script and arguments>
	local signal=$1 after=$2; shift 2
	rc=0; out=$(cd / && perl -e 'my ($s, $t) = splice @ARGV, 0, 2; my $p = fork;
		if (!$p) { $SIG{INT} = "DEFAULT"; setpgrp 0, 0; exec "/bin/bash", @ARGV or die }
		select undef, undef, undef, $t; kill $s, -$p; waitpid $p, 0; exit($? & 127 ? 128 + ($? & 127) : $? >> 8)' \
		"$signal" "$after" "$app/$1" "${@:2}" 2>&1) || rc=$?
}
says_head "$T/gets simulated" 0.3 "Simulated HMD"
says_head "$T/gets simulated late" 18 "Simulated HMD"
says_head "$T/gets the headset" 0.3 "PS VR2 HMD"
printf '#!/bin/bash\nprintf "LOG in xrGetSystem: Selected devices\\n\\tHead: %s\\n"\nexec "%s" "$@"\n' "'Simulated HMD'" "$fake" >"$T/other line"; chmod +x "$T/other line"
run launch.sh --headset --display-id 5 "$T/gets simulated" term; is_code 8 "headset asked for, simulated one used"
says "made-up headset" "headset asked for, simulated one used"; says_not "Started" "headset asked for, simulated one used"
check "that program was stopped" gone "$(cat "$(run_dir)/pid")"
run launch.sh --headset --display-id 5 "$T/other line" exit 0; is_code 8 "simulated one used, and ended at once"
run launch.sh --headset --display-id 5 "$T/gets simulated" stubborn; is_code 8 "simulated one, doesn't want to end"; says "--force" "simulated one, doesn't want to end"
run stop.sh --wait 1 --force; is_code 0 "simulated one, by force"
run launch.sh --headset --display-id 5 "$T/gets the headset" term; is_code 0 "the real one"; says "PS VR2" "the real one"
run status.sh; says "Headset in use: PS VR2" "the real one"
run stop.sh --wait 1; is_code 0 "the real one"
run launch.sh "$T/gets simulated" term; is_code 0 "simulated, as asked"
run status.sh; is_code 0 "simulated, as asked"; says "Headset in use: the made-up one" "simulated, as asked"
run stop.sh --wait 1
run launch.sh --headset --display-id 5 "$T/gets simulated late" term; is_code 0 "driver opened late"; says "not known yet" "driver opened late"
run status.sh; says "Headset in use: not known yet" "driver not opened yet"; says_not "as the log says" "driver not opened yet"
for _ in {1..80}; do grep -q "Simulated HMD" "$(cat "$(run_dir)/log")" && break; sleep 0.2; done
run status.sh; is_code 0 "opened late"; says "Headset in use: the made-up one" "opened late"; says "not in the PS VR2" "opened late"
run stop.sh --wait 1; is_code 0 "opened late"

# Ctrl+C while it waits ends only the waiting: the program goes on and can be stopped
export HOME="$home" HOMEBREW_PREFIX="$brew" SAMPLES="$tests/samples" IOREG_STATE IOREG_ASKED="$T/ioreg-asked" DRIVERKIT_DISPLAYS_TOOL="$T/displays"
export PATH="$bin:/usr/bin:/bin:/usr/sbin:/sbin"
for s in INT TERM; do
	interrupt $s 3 launch.sh --headset --display-id 5 "$fake" term; check "$s while waiting: code $rc" [ "$rc" != 0 ]; says_not "Started" "$s while waiting"
	run status.sh; is_code 0 "$s while waiting: it goes on"; says "not known yet" "$s while waiting: unchecked"
	run launch.sh "$fake" term; is_code 4 "$s while waiting: no second one, and the start's lock is free"
	run stop.sh --wait 1; is_code 0 "$s while waiting: it can be stopped"
done
# The same just after the program started and before that is written down: here "ps" takes two seconds
printf '#!/bin/bash\n[ -e "%s" ] || { : >"%s"; sleep 2; }\nexec /bin/ps "$@"\n' "$T/ps-was-run" "$T/ps-was-run" >"$bin/ps"; chmod +x "$bin/ps"
interrupt INT 1 launch.sh "$fake" term
check "the slow ps was in time" [ -e "$T/ps-was-run" ]
run status.sh; is_code 0 "Ctrl+C at once: it is written down"
run stop.sh --wait 1; is_code 0 "Ctrl+C at once: it can be stopped"
done_testing
