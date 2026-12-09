#!/usr/bin/env bash
# Run an OpenXR app with XR_APILAYER_psvr2's frame timing log (its frame timing as the runtime gives it, nothing changed),
# then print the analysis. Works on SteamVR (start SteamVR first) and Monado (as the app of launch-openxr.sh).
#   ./run-with-frame-log.sh ~/Documents/Claude/ZeldaWWHD-VR/build/linux/wwhd [args]
# With the layer installed (build-driver.sh, implicit) only XR_FRAME_LOG is needed; otherwise it's enabled from here.
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
[ $# -ge 1 ] || { echo "usage: $0 /path/to/openxr-app [args]"; exit 1; }
LOGDIR="$HERE/../../logs"; mkdir -p "$LOGDIR"
OUT="$LOGDIR/xr-frames-$(date +%Y%m%d-%H%M%S)-$(basename "$1").csv"
[ -f "$HERE/libxr_layer.so" ] || gcc -O2 -fPIC -shared -o "$HERE/libxr_layer.so" "$HERE/xr_layer.c" -lpthread
echo "Frame timing log: $OUT"
cd "$(dirname "$1")" || exit 1
IMPLICIT="${XDG_DATA_HOME:-$HOME/.local/share}/openxr/1/api_layers/implicit.d/XR_APILAYER_psvr2.json"
if [ -f "$IMPLICIT" ]; then
	XR_FRAME_LOG="$OUT" "$@"
else
	XR_API_LAYER_PATH="$HERE${XR_API_LAYER_PATH:+:$XR_API_LAYER_PATH}" \
	XR_ENABLE_API_LAYERS="XR_APILAYER_psvr2${XR_ENABLE_API_LAYERS:+:$XR_ENABLE_API_LAYERS}" \
	XR_FRAME_LOG="$OUT" "$@"
fi
STATUS=$?
python3 -I "$HERE/../../analysis/xr_frame_log.py" "$OUT"
exit $STATUS
