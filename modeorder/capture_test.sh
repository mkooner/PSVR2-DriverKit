#!/bin/sh
# Room View capture test: a program named vrcompositor, linked to libvulkan, draws with SteamVR's reprojection
# shaders and known constants; the layer (as an implicit layer, trigger file set) must log those values.
set -e
cd "$(dirname "$0")"
LAYER=${1:-../../trial/build/steamvr-monado-psvr2/bin/linux64/libVkLayer_psvr2_display_mode_order.so}
SHADERS=${SHADERS:-$HOME/.local/share/Steam/steamapps/common/SteamVR/resources/shaders/vulkan}
T=$(mktemp -d)
cc -O2 -o "$T/vrcompositor" capture_test.c -lvulkan
LIB=$(cd "$(dirname "$LAYER")" && pwd)/$(basename "$LAYER")
cat > "$T/l.json" <<JSON
{ "file_format_version": "1.1.0", "layer": { "name": "VK_LAYER_PSVR2_display_mode_order", "type": "GLOBAL", "library_path": "$LIB", "api_version": "1.4.0", "implementation_version": "1", "description": "test", "disable_environment": { "PSVR2_MODE_ORDER_DISABLE": "1" } } }
JSON
mkdir -p "$T/run/psvr2-driverkit"
echo "$T/capture.log" > "$T/run/psvr2-driverkit/room-view-capture"
env -u VK_INSTANCE_LAYERS XDG_RUNTIME_DIR="$T/run" PSVR2_ROOM_VIEW_CAPTURE_SHADERS="$SHADERS" \
	VK_ADD_IMPLICIT_LAYER_PATH="$T" VK_LOADER_LAYERS_DISABLE='~implicit~' \
	VK_LOADER_LAYERS_ENABLE=VK_LAYER_PSVR2_display_mode_order "$T/vrcompositor" "$SHADERS"
fail=0
check() { if grep -q -- "$1" "$T/capture.log"; then echo "PASS: $2"; else echo "FAIL: $2"; fail=1; fi; }
check "shader module tracked_camera_reprojection_vs.spv" "vertex shader recognised"
check "shader module tracked_camera_reprojection_ps.spv" "pixel shader recognised"
check "vertex stride 20" "pipeline recorded with its vertex stride"
check "vs tracked_camera_reprojection_vs.spv, ps tracked_camera_reprojection_ps.spv" "the draw found"
check "binding 0 (vertex constants) (buffer .* +512" "vertex constants at the dynamic offset"
check "M0 1000 1001 1002" "vertex constants read: M0 starts 1000 1001 1002"
check "u16 2088 2089" "pixel constants read: u16 = 2088 2089"
check "v0 -1.5000 1.2500 -2.0000 | 0.0000 0.0000" "vertex buffer read"
check "#1: .*" "second draw recorded"
check "the update before this draw" "constants from the update before the draw"
if awk '/#1: vs/{f=1} f&&/M0/{print; exit}' "$T/capture.log" | grep -q "M0 3000 "; then echo "PASS: draw 1 has its own update (3000)"; else echo "FAIL: draw 1 constants"; fail=1; fi
if awk '/#2: vs/{f=1} f&&/M0/{print; exit}' "$T/capture.log" | grep -q "M0 4000 "; then echo "PASS: draw 2 has its own update (4000)"; else echo "FAIL: draw 2 constants"; fail=1; fi
cat "$T/capture.log" | head -40
rm -rf "$T"
[ $fail = 0 ] && echo "CAPTURE OK" || { echo "CAPTURE FAILED"; exit 1; }
