#!/bin/bash
# The last line of macos/tools/port-state.sh, which macos/headset-day.sh reads
. "$(dirname "$0")/lib.sh"

line() { # <sample> <present|absent> <what>
	IOREG_STATE=$1; run ../tools/port-state.sh; is_code 0 "$3"
	if [ "$(printf '%s\n' "$out" | grep '^Headset (054c:0cde) on USB:')" = "Headset (054c:0cde) on USB: $2" ]; then ok; else bad "$3: wanted $2" "$out"; fi
}
line usb present "product number first"
line usb-vendor-first present "vendor number first"
line absent absent "nothing connected"
line port absent "on the port only"
line othersony absent "another Sony device"
line mixed absent "a Sony device next to others with product 3294"
IOREG_STATE=usb-vendor-first; run headset.sh; is_code 0 "headset.sh, vendor number first"
IOREG_STATE=mixed; run headset.sh; is_code 1 "headset.sh, a Sony device next to others with product 3294"
done_testing
