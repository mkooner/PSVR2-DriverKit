#!/usr/bin/env bash
# Colours $OUT/camera.pv2c. Never while VR runs.
H="$(cd "$(dirname "$(readlink -f "$0")")" && pwd)"; R="${RECOLOR_DIR:-$H/work}"; export RECOLOR_DIR="$R"; cd "$H" || exit 1
pgrep -x 'vrserver|vrmonitor|vrcompositor|monado-service|wayvr|wwhd' >/dev/null && { echo "VR is running: not now."; exit 1; }
[ -s "$OUT/camera.pv2c" ] || { echo "No camera recording in $OUT"; exit 1; }
echo "Reading the pictures..."; nice -n 19 taskset -c 0-3 "$R/venv/bin/python" -s frames.py "$OUT/camera.pv2c" || exit 1
pgrep -x 'vrserver|monado-service' >/dev/null && { echo "VR was started: stopping here."; exit 1; }
echo "Colouring..."; nice -n 19 taskset -c 0-3 "$R/venv/bin/python" -s color.py | tee "$OUT/result.txt"
echo "Done: $OUT"; xdg-open "$OUT/color_levels.png" >/dev/null 2>&1; mpv --loop --really-quiet "$OUT/seq_256.mp4"
