#!/bin/bash
# Copyright 2026, PSVR2-DriverKit contributors
# SPDX-License-Identifier: BSL-1.0
#
# Shows the settings that the Mac version of the driver really uses, and their values. It changes nothing.
#
#   macos/app/settings.sh
#
# To change one, write it into the file that this prints, a line each, for example
#   XRT_COMPOSITOR_SCALE_PERCENTAGE=100
# launch.sh reads the file at each start. A variable set in the terminal goes before it.
# DriverKit's other settings do nothing on a Mac yet: docs/macos-port/APP_MACOS.md says which and why.
#
# Exit codes: 0 fine, 1 the file has lines that aren't used, 64 wrong option.

. "$(dirname "$(/usr/bin/readlink -f "${BASH_SOURCE[0]}")")/common.sh" || exit 1
. "$app_dir/settings-list.sh"

case ${1:-} in
'') ;;
-h | --help) usage; exit 0 ;;
*) bad_usage "Unknown option: $1" ;;
esac

if [ -f "$settings_file" ]; then echo "Settings file: $settings_file"; else echo "Settings file: $settings_file (not there: everything has its normal value)"; fi
read_settings
echo
while IFS='|' read -r key normal about; do
	printf '%s = %s\n    %s\n' "$key" "${!key-$normal${normal:+ (normal)}}" "$about"
done <<<"$settings_list"
[ -z "$settings_wrong" ] || { printf '\nNot used:\n%s' "$settings_wrong"; exit 1; }
