#!/usr/bin/env bash
# Recolor, live in the headset. RECOLOR_ALWAYS=1 (here only, for the test): WayVR's room too, not just mixed reality games.
H="$(cd "$(dirname "$(readlink -f "$0")")" && pwd)"; R="${RECOLOR_DIR:-$H/work}"
for p in vrserver vrmonitor monado-service wayvr; do
	pgrep -x $p >/dev/null && { echo "$p is still running. Close it, then run this again."; exit 1; }
done
pgrep -x ninja >/dev/null && echo "Note: a compile is running on this PC (it may slow the headset): $(pgrep -xa ninja | cut -c1-120)"
usb=0; for d in /sys/bus/usb/devices/*; do
	[ "$(cat "$d/idVendor" 2>/dev/null)" = 054c ] && [ "$(cat "$d/idProduct" 2>/dev/null)" = 0cde ] && usb=1
done
[ $usb = 1 ] || { echo "The PC doesn't see the headset on USB. Turn it on, then run this again."; exit 1; }
echo "Put the headset on and press its passthrough button: the room, in colour after about 2 s. Ctrl+C here when you are done."
export MONADO_BUILD="${MONADO_BUILD:-$R/build}" PSVR2_PASSTHROUGH=1 PSVR2_SKYBOX=lake PSVR2_CONTROLLER_MODELS=0 PSVR2_HAND_TRACKING=0 \
	RECOLOR_CAMERA=1 RECOLOR_ALWAYS="${RECOLOR_ALWAYS:-1}" RECOLOR_HZ="${RECOLOR_HZ:-20}" RECOLOR_VIVID="${RECOLOR_VIVID:-1}" \
	RECOLOR_LIFT="${RECOLOR_LIFT:-1}" RECOLOR_SHARP="${RECOLOR_SHARP:-0.6}" RECOLOR_HANDS="${RECOLOR_HANDS:-skin}" RECOLOR_NEED="${RECOLOR_NEED:-40}" RECOLOR_COLOUR="${RECOLOR_COLOUR:-12}" RECOLOR_BRIGHT="${RECOLOR_BRIGHT:-0.40}" RECOLOR_CLEAN="${RECOLOR_CLEAN:-8}" RECOLOR_FINE="${RECOLOR_FINE:-2}" RECOLOR_DEPTH="${RECOLOR_DEPTH:-1.2}" RECOLOR_LENS="${RECOLOR_LENS:-0.6}" RECOLOR_REST="${RECOLOR_REST:-3}" \
	RECOLOR_MODEL="${RECOLOR_MODEL:-$R/model/ddcolor-tiny-256-b2-fp16.onnx}" XRT_LOG=info PSVR2_LOG=info RUST_LOG=info
mkdir -p "$H/../logs"; cd "$H/.." && exec ./launch-openxr.sh /usr/bin/wayvr --openxr --show --log-to "$PWD/logs/wayvr-recolor.log"
