#!/bin/bash
# Copyright 2026, PSVR2-DriverKit contributors
# SPDX-License-Identifier: BSL-1.0
#
# All tests of the Mac scripts, side by side: macos/app/tests/run.sh
# About half a minute. No headset, no window, no build, and nothing of the user's is read or changed.
# Exit codes: 0 all passed, 1 something failed.
cd "$(dirname "${BASH_SOURCE[0]}")" || exit 1
results=$(mktemp -d "${TMPDIR:-/tmp}/driverkit-results.XXXXXX") || exit 1
trap 'rm -rf "$results"' EXIT
for t in test-*.sh; do
	( /bin/bash "./$t" >"$results/$t" 2>&1; echo $? >"$results/$t.code" ) &
done
wait
bad=0
for t in test-*.sh; do
	cat "$results/$t"
	[ "$(cat "$results/$t.code")" = 0 ] || { bad=1; echo "^^^ $t FAILED"; }
done
if [ "$bad" = 0 ]; then echo "RESULT: PASS"; else echo "RESULT: FAIL"; fi
exit "$bad"
