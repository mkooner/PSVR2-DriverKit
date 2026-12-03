#!/bin/sh
# Builds and runs the display mode order layer test: as "vrcompositor" with 119.88 Hz (reordered, SteamVR keeps 119.88),
# 89.91 Hz (already right: unchanged), no rate file (idle), another process name (idle), PSVR2_MODE_ORDER_DISABLE=1.
set -e
cd "$(dirname "$0")"
LAYER=${1:-../../trial/build/steamvr-monado-psvr2/bin/linux64/libVkLayer_psvr2_display_mode_order.so}
T=$(mktemp -d)
cc -std=c11 -O2 -Wall -o "$T/vrcompositor" mode_order_test.c -ldl -lm
cp "$T/vrcompositor" "$T/vrmonitor"
mkdir -p "$T/run/psvr2-driverkit"
fail=0
run() { echo "== $1"; shift; "$@" || fail=1; }
echo 119.880 > "$T/run/psvr2-driverkit/steamvr-refresh-hz"
run "vrcompositor, 119.88 Hz" env XDG_RUNTIME_DIR="$T/run" "$T/vrcompositor" "$LAYER" 119.88 reorder
echo 89.910 > "$T/run/psvr2-driverkit/steamvr-refresh-hz"
run "vrcompositor, 89.91 Hz" env XDG_RUNTIME_DIR="$T/run" "$T/vrcompositor" "$LAYER" 89.91 pass
echo 119.880 > "$T/run/psvr2-driverkit/steamvr-refresh-hz"
run "another program, 119.88 Hz" env XDG_RUNTIME_DIR="$T/run" "$T/vrmonitor" "$LAYER" 119.88 pass
run "vrcompositor, turned off" env XDG_RUNTIME_DIR="$T/run" PSVR2_MODE_ORDER_DISABLE=1 "$T/vrcompositor" "$LAYER" 119.88 pass
rm "$T/run/psvr2-driverkit/steamvr-refresh-hz"
run "vrcompositor, no rate (direct mode)" env XDG_RUNTIME_DIR="$T/run" "$T/vrcompositor" "$LAYER" 119.88 pass
rm -rf "$T"
[ $fail = 0 ] && echo "ALL OK" || { echo "SOME FAILED"; exit 1; }

# The driver's side (ovrn_mode_order.hpp) in a temp HOME.
T=$(mktemp -d)
I=../../trial/src
c++ -std=c++17 -O2 -Wall -o "$T/setup_test" setup_test.cpp -I$I/xrt/state_trackers/steamvr_psvr2 -I$I/external/openvr_includes -ldl
echo "== driver setup, no layer library"
env -u XDG_DATA_HOME HOME="$T/home" XDG_RUNTIME_DIR="$T/run" "$T/setup_test" || exit 1
touch "$T/libVkLayer_psvr2_display_mode_order.so"
echo "== driver setup"
env -u XDG_DATA_HOME HOME="$T/home" XDG_RUNTIME_DIR="$T/run" "$T/setup_test" lib || exit 1
rm -rf "$T"
echo "SETUP OK"

# The layer as an implicit layer in a program linked to libvulkan (monado-service's case).
T=$(mktemp -d)
cc -O2 -o "$T/app" loader_app.c -lvulkan
LIB=$(cd "$(dirname "$LAYER")" && pwd)/$(basename "$LAYER")
cat > "$T/l.json" <<JSON
{ "file_format_version": "1.1.0", "layer": { "name": "VK_LAYER_PSVR2_display_mode_order", "type": "GLOBAL", "library_path": "$LIB", "api_version": "1.4.0", "implementation_version": "1", "description": "test", "disable_environment": { "PSVR2_MODE_ORDER_DISABLE": "1" } } }
JSON
echo "== implicit layer in a program linked to libvulkan"
env -u VK_INSTANCE_LAYERS VK_ADD_IMPLICIT_LAYER_PATH="$T" VK_LOADER_LAYERS_DISABLE='~implicit~' VK_LOADER_LAYERS_ENABLE=VK_LAYER_PSVR2_display_mode_order "$T/app" || { echo "FAIL: crashed or failed"; rm -rf "$T"; exit 1; }
rm -rf "$T"
echo "LOADER OK"
