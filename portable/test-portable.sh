#!/usr/bin/env bash
# Copyright 2026, Mehrab Kooner
# SPDX-License-Identifier: BSL-1.0
#
# Whether the ready-made Linux download starts on a distribution it wasn't built on: run in a fresh container of it, as root, with the
# packed file. Installs what a desktop with Steam has, unpacks, does the first start's work, and opens every program's libraries.
# There's no headset, graphics card or SteamVR in it: that it loads is all this says.
#
#   docker run --rm -v "<folder>:/out:ro" -v "$PWD/portable:/portable:ro" fedora:43 /portable/test-portable.sh
set -euo pipefail
. /etc/os-release
echo "== $PRETTY_NAME"
quiet() { "$@" >/tmp/packages.log 2>&1 || { tail -20 /tmp/packages.log; exit 1; }; }
if command -v apt-get >/dev/null; then
	export DEBIAN_FRONTEND=noninteractive
	quiet apt-get update
	quiet apt-get install -y --no-install-recommends python3 curl ca-certificates libudev1 libdbus-1-3 libdrm2 libvulkan1 libglx0 libopengl0 zlib1g \
		libx11-6 libx11-xcb1 libxcb1 libxcb-randr0 libwayland-client0 libstdc++6
elif command -v dnf >/dev/null; then
	quiet dnf install -y python3 curl tar gzip findutils diffutils systemd-libs dbus-libs libdrm vulkan-loader libglvnd-glx libglvnd-opengl zlib-ng-compat \
		libX11 libX11-xcb libxcb libwayland-client libstdc++
else
	quiet pacman -Syu --noconfirm --needed python curl systemd-libs dbus libdrm vulkan-icd-loader libglvnd zlib libx11 libxcb wayland gcc-libs
fi

export HOME="/tmp/home of a user"
mkdir -p "$HOME/Downloads"
tar -xzf /out/PSVR2-DriverKit-*-Linux-Portable-x64.tar.gz -C "$HOME/Downloads"
P="$(echo "$HOME"/Downloads/PSVR2-DriverKit-*)"
fail() { echo "FAILED: $*" >&2; exit 1; }

"$P/PSVR2-DriverKit" --set-up-only || fail "the first start"
E="$HOME/.config/PSVR2-DriverKit/driver.env"
grep -qF "MONADO_BUILD=\"$P/build\"" "$E" || fail "driver.env names another folder"
python3 -I - "$P/build/openxr_monado-dev.json" "$HOME/.local/share/openxr/1/api_layers/implicit.d/XR_APILAYER_psvr2.json" <<'PY' || fail "an OpenXR file names a library that can't be opened"
import ctypes, json, sys
r = json.load(open(sys.argv[1]))["runtime"]
for p in (r["library_path"], r["MND_libmonado_path"], json.load(open(sys.argv[2]))["api_layer"]["library_path"]):
    ctypes.CDLL(p)
PY
[ "$(ls "$HOME/.local/share/monado/hand-tracking-models" | wc -l)" -ge 13 ] || fail "hand tracking models are missing"

# monado-service opens ONNX Runtime by name while it runs; its RPATH has to find ours.
[ "$(cd "$P/build/src/xrt/targets/service" && cd ../../../../lib && pwd)" = "$P/build/lib" ] && [ -f "$P/build/lib/libonnxruntime.so.1" ] || fail "ONNX Runtime isn't where monado-service looks"
bad=0
while IFS= read -r f; do
	head -c4 "$f" | grep -q $'^\x7fELF' || continue
	if out="$(ldd "$f" 2>&1 | grep 'not found')"; then echo "${f#"$P"/}: $out"; bad=1; fi
done < <(find "$P" -type f)
[ "$bad" = 0 ] || fail "libraries are missing"
python3 -I -c 'import ctypes, sys
for p in sys.argv[1:]: ctypes.CDLL(p)' "$P/build/lib/libonnxruntime.so.1" "$P/build/steamvr-monado-psvr2/bin/linux64/libonnxruntime.so.1" || fail "ONNX Runtime"
"$P/build/src/xrt/targets/ctl/monado-ctl" --help >/dev/null 2>&1 || [ $? -lt 126 ] || fail "monado-ctl doesn't start"
timeout 60 "$P/kit/PSVR2-DriverKit" --check || fail "the app doesn't start"

# Another folder's driver, compiled after the first start, stays the one that's used.
D="$HOME/.local/share/PSVR2-DriverKit"
mkdir -p "$D/build/steamvr-monado-psvr2" "$D/kit"
printf '#!/bin/sh\necho compiled one\n' >"$D/kit/PSVR2-DriverKit"
chmod +x "$D/kit/PSVR2-DriverKit"
printf 'MONADO_BUILD="%s"\nPSVR2_KIT="%s"\n' "$D/build" "$D/kit" >"$E"
[ "$("$P/PSVR2-DriverKit")" = "compiled one" ] || fail "opened again, it doesn't use the driver that was compiled"
"$P/PSVR2-DriverKit" --use-this --version >/dev/null 2>&1 & sleep 3; kill $! 2>/dev/null || true
grep -qF "MONADO_BUILD=\"$P/build\"" "$E" || fail "--use-this doesn't come back to this folder"
"$P/PSVR2-DriverKit" --undo && grep -qF "MONADO_BUILD=\"$D/build\"" "$E" || fail "--undo doesn't bring the compiled driver back"

# A driver that can't be opened: nothing is written, and the app is told.
rm "$P/build/steamvr-monado-psvr2/bin/linux64/libusb-1.0.so.0" "$E"
mv "$P/build/steamvr-monado-psvr2/bin/linux64/driver_monado_psvr2.so" /tmp/
printf 'not a library' >"$P/build/steamvr-monado-psvr2/bin/linux64/driver_monado_psvr2.so"
! "$P/PSVR2-DriverKit" --set-up-only >/tmp/said 2>&1 || fail "a broken driver is taken for a good one"
grep -q "can't run on this system" /tmp/said && [ ! -e "$E" ] || fail "a broken driver was put into use"
echo "== $PRETTY_NAME: works"
