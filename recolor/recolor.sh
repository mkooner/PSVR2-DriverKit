#!/usr/bin/env bash
# Copyright 2026, Mehrab Kooner
# SPDX-License-Identifier: BSL-1.0
#
# recolor.sh monado|game|steamvr [profile] [program]: recolor with a profile's settings. Profiles: profiles/<name>-<monado|steamvr>.conf.
#   monado   WayVR on monado-service; game: an OpenXR program on monado-service (given); steamvr: direct mode on.
# One profile for each system, so either can be changed without the other. Default: soonr7.
set -u
H="$(cd "$(dirname "$(readlink -f "$0")")" && pwd)"; R="${RECOLOR_DIR:-$H/work}"
what="${1:-}"; name="${2:-soonr7}"; app="${3:-}"
case "$what" in monado | game) system=monado ;; steamvr) system=steamvr ;; *) sed -n 5,7p "$0"; exit 1 ;; esac
conf="$H/profiles/$name-$system.conf"
[ -f "$conf" ] || { echo "no such profile: $conf"; ls "$H/profiles"; exit 1; }
for p in vrserver vrmonitor monado-service wayvr; do
	pgrep -x $p >/dev/null && { echo "$p is still running. Close it, then run this again."; exit 1; }
done
set -a; . "$conf"; set +a
echo "=== RECOLOR $what, profile $name-$system: $(grep -v '^#' "$conf" | sed 's/RECOLOR_//' | tr '\n' ' ') ==="
export RECOLOR_CAMERA=1 RECOLOR_MODEL="${RECOLOR_MODEL:-$R/model/ddcolor-tiny-256-b2-fp16.onnx}"
case "$what" in
monado) RECOLOR_ALWAYS=1 exec "$H/test-live.sh" ;;
game)
	export MONADO_BUILD="$R/build" PSVR2_PASSTHROUGH=1 PSVR2_HAND_TRACKING="${PSVR2_HAND_TRACKING:-0}"
	exec "$H/../launch-openxr.sh" "$app"
	;;
steamvr)
	export RECOLOR_PROGRAM="$R/steamvr-build/src/xrt/targets/recolor/psvr2-recolor" MONADO_BUILD="$R/steamvr-build"
	OVRN_DIRECT_MODE=1 HAND_TRACKING=1 HAND_VIEW=veil MEDIAPIPE_HANDS=1 REFRESH=90 TRACKING=0 WAYVR=0 exec "$H/../launch-steamvr.sh"
	;;
esac
