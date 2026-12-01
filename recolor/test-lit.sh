#!/usr/bin/env bash
# Recolor test in a lit room: records the cameras for 30 s, then (VR closed) colours what they saw and opens it.
H="$(cd "$(dirname "$(readlink -f "$0")")" && pwd)"; R="${RECOLOR_DIR:-$H/work}"
busy() { pgrep -x 'vrserver|vrmonitor|vrcompositor|monado-service|wayvr|wwhd' >/dev/null; }
busy && { echo "VR is still running (SteamVR, monado-service, WayVR or a game). Close it, then run this again."; exit 1; }
usb=0; for d in /sys/bus/usb/devices/*; do
	[ "$(cat "$d/idVendor" 2>/dev/null)" = 054c ] && [ "$(cat "$d/idProduct" 2>/dev/null)" = 0cde ] && usb=1
done
[ $usb = 1 ] || { echo "The PC doesn't see the headset on USB. Turn it on, then run this again."; exit 1; }
export OUT="$R/out-lit-$(date +%H%M%S)"; mkdir -p "$OUT"
echo "Lights on. Put the headset on. For 30 seconds: look around slowly, then look at your hands and move them."
export MONADO_BUILD="${MONADO_BUILD:-$R/build}" PSVR2_RECORD_CAMERA="$OUT/camera.pv2c" PSVR2_RECORD_CAMERA_HZ=0 PSVR2_PASSTHROUGH=1 \
	PSVR2_SKYBOX=lake PSVR2_CONTROLLER_MODELS=0 PSVR2_HAND_TRACKING=0 PSVR2_RECORD_FILE="$OUT/head.csv" XRT_LOG=info PSVR2_LOG=info
(cd "$H/.." && timeout --foreground -s INT 70 ./launch-openxr.sh /usr/bin/timeout -s INT 25 /usr/bin/wayvr --openxr --show --log-to "$OUT/wayvr.log")
for _ in $(seq 1 100); do busy || break; sleep 0.2; done
busy && { echo "VR didn't close by itself. Close it, then run: OUT=$OUT $H/colour.sh"; exit 1; }
exec "$H/colour.sh"
