#!/bin/bash
# Copyright 2026, PSVR2-DriverKit contributors
# SPDX-License-Identifier: BSL-1.0
#
# Says whether the headset is connected. It only reads what macOS already knows (macos/tools/port-state.sh); it doesn't
# open the headset or change anything.
#
#   macos/app/headset.sh [--details]
#
#   --details   also the full report of the USB-C ports, without serial numbers
#
# Exit codes: 0 connected and on, 1 not connected, 2 plugged in but without power, 3 can't tell, 64 wrong option.

. "$(dirname "${BASH_SOURCE[0]}")/common.sh"

details=0
case ${1:-} in
'') ;;
--details) details=1 ;;
-h | --help) usage; exit 0 ;;
*) bad_usage "Unknown option: $1" ;;
esac

report=$(/bin/bash "$root/macos/tools/port-state.sh" 2>/dev/null) || report=""
[ "$details" = 0 ] || printf '%s\n\n' "$report"

# The headset is vendor 0x054C (1356), product 0x0CDE (3294). Both have to be on the same port: other Sony devices share
# the first.
on_port=$(printf '%s\n' "$report" | awk '
	/^== / { vendor = product = 0 }
	/"VendorID" = 1356([^0-9]|$)/ { vendor = 1 }
	/"ProductID" = 3294([^0-9]|$)/ { product = 1 }
	vendor && product { found = 1 }
	END { print found ? "yes" : "no" }')

# From the list of USB devices, not from the report's last line ("on USB: present/absent"): that one misses the headset when
# macOS lists the product number before the vendor number, which it usually does.
case $report in
*"idVendor 1356 = 0x054C, idProduct 3294 = 0x0CDE"*)
	echo "Headset: connected and on (macOS sees it as a USB device)."
	exit 0
	;;
esac
if [ "$on_port" = yes ]; then
	echo "Headset: plugged in, but it has no power. It answers on the USB-C port and doesn't start, so no program can use it."
	echo "Plugged straight into a Mac this is expected: it needs Sony's PC adapter with its power supply."
	exit 2
fi
case $report in
*"== Port-"*)
	echo "Headset: not connected."
	exit 1
	;;
esac
echo "Headset: can't tell. macOS shows no USB device of it, and the USB-C ports couldn't be read."
exit 3
