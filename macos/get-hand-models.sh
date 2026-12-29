#!/bin/bash
# Copyright 2026, PSVR2-DriverKit contributors
# SPDX-License-Identifier: BSL-1.0
#
# Gets the two model files that hand tracking finds the hands with (Mercury's). No licence is stated for them, so the app
# doesn't ship them: as on Linux and Windows they are downloaded when hand tracking is first used. The addresses and the
# SHA-256 are build-driver.sh's. Nothing happens if they are there already.
#
#   macos/get-hand-models.sh [FOLDER]     default: where the driver looks, ~/Library/Application Support/PSVR2-DriverKit/hand-tracking-models
#
# Exit codes: 0 they are there, 1 not.
set -euo pipefail
to=${1:-$HOME/Library/Application Support/PSVR2-DriverKit/hand-tracking-models}
from="https://gitlab.freedesktop.org/monado/utilities/hand-tracking-models/-/raw/master
https://github.com/moshimeow/mercury_steamvr_driver/raw/e3948ace94a9f2cbd949adf50ffcc082002337cc/src/steamvr_driver/mercury/resources/internal/hand-tracking-models"
mkdir -p "$to"
right() { [ -f "$1" ] && [ "$(shasum -a 256 "$1" | cut -d' ' -f1)" = "$2" ]; }
get() { # NAME SHA-256
	! right "$to/$1" "$2" || return 0
	local new="$to/$1.$$.part" base
	for base in ${DRIVERKIT_MODELS_FROM:-$from}; do # DRIVERKIT_MODELS_FROM: tests
		if /usr/bin/curl -q --fail --location --silent --connect-timeout 15 --speed-time 60 --speed-limit 1000 --max-filesize 20000000 \
			--output "$new" "$base/$1" && right "$new" "$2"; then
			mv -f "$new" "$to/$1"
			echo "Got the hand tracking model $1"
			return 0
		fi
		rm -f "$new"
	done
	echo "Couldn't get the hand tracking model $1: hand tracking stays off. Is this Mac online?" >&2
	return 1
}
get grayscale_detection_160x160.onnx 1f1a039a266e13dc186bb884430ebd9c8216bdda680ab08a533d4c671f27ed36 &&
	get grayscale_keypoint_jan18.onnx 40c0daa598cedb993b54fff17685231b7465d6db342656c401b01c2029efd1d5
