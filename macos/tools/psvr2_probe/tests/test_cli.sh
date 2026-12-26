#!/bin/sh
# Copyright (c) 2026 Andrey Gerasimov
# SPDX-License-Identifier: MIT
# The program as a person uses it. Usage: test_cli.sh <program> <program with the stand-in for libusb> <empty folder>
set -u
probe=$1 fake=$2 tmp=$3
failed=0
check() { # <what> <expected> <got>
	if [ "$2" = "$3" ]; then echo "  ok: $1"; else echo "  FAIL: $1: expected '$2', got '$3'" >&2; failed=1; fi
}
has() { # <what> <text> <file>
	if grep -qF -- "$2" "$3"; then echo "  ok: $1"; else echo "  FAIL: $1: '$2' is not in $3" >&2; failed=1; fi
}

# Real USB, and only if no headset is there: tests never touch a real one.
if ioreg -p IOUSB -l -w0 | grep -q '"idProduct" = 3294$'; then
	echo "  SKIPPED: a PS VR2 is connected, so 'no headset' can't be tested"
else
	start=$(perl -MTime::HiRes=time -e 'print time')
	"$probe" --record "$tmp/none.psvr2" >"$tmp/out" 2>"$tmp/err"; code=$?
	fast=$(perl -MTime::HiRes=time -e "print time - $start < 1 ? 'yes' : 'no'")
	check "no headset: exit code" 2 $code
	check "no headset: within a second" yes "$fast"
	has "no headset: says so" "No PS VR2 headset found" "$tmp/err"
	check "no headset: no recording left" no "$([ -e "$tmp/none.psvr2" ] && echo yes || echo no)"
fi

for args in "--seconds 0" "--seconds 3601" "--seconds x" "--report 0x80" "extra" "--decode a --record b"; do
	# shellcheck disable=SC2086
	"$probe" $args >/dev/null 2>&1; check "refuses '$args'" 1 $?
done
"$probe" --decode "$0" 2>/dev/null; check "--decode, not a recording" 1 $?

# SIMULATED headset from here on.
end="cancel 88;cancel 83;alt 7=0;release 7;release 3;close; bad=0"
FAKE_LOG=$tmp/log "$fake" --seconds 1 --record "$tmp/run.psvr2" >"$tmp/live" 2>"$tmp/err"; check "simulated run" 0 $?
has "simulated run: headset put back" "$end" "$tmp/log"
"$probe" --decode "$tmp/run.psvr2" >"$tmp/decoded"; check "decode the recording" 0 $?
cmp -s "$tmp/live" "$tmp/decoded"; check "decoded summary is the live one" 0 $?
check "no serial number anywhere" 0 "$(cat "$tmp/live" "$tmp/err" "$tmp/run.psvr2" | grep -ac SECRETSERIAL)"

for sig in INT TERM; do
	FAKE_LOG=$tmp/log.$sig "$fake" --seconds 60 >"$tmp/out" 2>"$tmp/err" &
	pid=$!
	sleep 0.5
	kill -$sig $pid
	wait $pid; check "SIG$sig: exit code" 0 $?
	has "SIG$sig: summary" "stopped by you" "$tmp/out"
	has "SIG$sig: headset put back" "$end" "$tmp/log.$sig"
done

FAKE_LOG=$tmp/log.pipe "$fake" --seconds 2 2>&1 | true
has "output pipe closed: headset put back" "$end" "$tmp/log.pipe"

# The safety rules, in the source: one place that asks for reports, a list with one entry, nothing stronger.
src=$(dirname "$0")/..
check "one control transfer in the source" 1 "$(cat "$src"/*.c | grep -c 'libusb_control_transfer(')"
check "one report on the list" 1 "$(sed -n '/ALLOWED_GETS\[\] = {/,/^};/p' "$src/probe_usb.c" | grep -c '= {0x')"
check "no reset, no configuration change" 0 "$(cat "$src"/*.c | grep -cE 'libusb_(reset_device|clear_halt|set_configuration)')"
exit $failed
