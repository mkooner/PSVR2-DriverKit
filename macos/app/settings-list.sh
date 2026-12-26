# Copyright 2026, PSVR2-DriverKit contributors
# SPDX-License-Identifier: BSL-1.0
#
# The settings that the macOS build reads, for settings.sh and launch.sh (sourced, not run).
# Key, normal value, meaning. Where each one is read: docs/macos-port/APP_MACOS.md.
settings_list='XRT_COMPOSITOR_SCALE_PERCENTAGE|140|Size of the picture that programs draw, in percent of the screen (50 to 200). Less is faster and less sharp.
PSVR2_REFRESH_HZ|89.91|Pictures per second that the driver plans for with the real headset (89.91 or 119.88). It does not switch the screen.
XRT_MACOS_FLAT|1 with --headset|1: no lens correction, for the headset as a flat 1080p screen. 0: with lens correction.
XRT_LOG|info|How much the driver writes into the log: trace, debug, info, warn or error.
PSVR2_LOG|info|The same, for the headset part of the driver.'

allowed() { # <key> <value>
	case $1 in
	XRT_COMPOSITOR_SCALE_PERCENTAGE) case $2 in [5-9][0-9] | 1[0-9][0-9] | 200) return 0 ;; esac ;;
	PSVR2_REFRESH_HZ) case $2 in 89.91 | 119.88) return 0 ;; esac ;;
	XRT_MACOS_FLAT) case $2 in 0 | 1) return 0 ;; esac ;;
	XRT_LOG | PSVR2_LOG) case $2 in trace | debug | info | warn | error) return 0 ;; esac ;;
	esac
	return 1
}

# Exports what the file has, for the keys above with a value that makes sense, unless the terminal set it. The file is only
# read, never run. The lines that weren't used are in $settings_wrong.
settings_wrong=""
read_settings() {
	local line key
	[ -f "$settings_file" ] || return 0
	while IFS= read -r line || [ -n "$line" ]; do
		line=${line%$'\r'}
		case $line in '' | '#'*) continue ;; esac
		key=${line%%=*}
		if [ "$key" != "$line" ] && allowed "$key" "${line#*=}"; then
			[ -n "${!key+set}" ] || export "$key=${line#*=}"
		else
			settings_wrong="$settings_wrong  $line"$'\n'
		fi
	done <"$settings_file"
}
