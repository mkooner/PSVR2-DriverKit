#!/usr/bin/env bash
# Copyright 2026, Mehrab Kooner
# SPDX-License-Identifier: BSL-1.0
#
# Starts PSVR2-DriverKit from the ready-made Linux download. Unpack all of it into a folder you keep, then open this.
#
# The first time it makes this folder's driver the one that is used: it tries whether the driver loads on this system, writes this
# folder into the files that name the driver (the same ones as Compile Driver writes), and gets the hand tracking models.
# If the driver doesn't load here, the app opens and says so: Compile Driver then builds one for this PC. Once you have compiled one,
# that one is used, also when you open this again.
#
#   ./PSVR2-DriverKit --use-this      go back to this folder's driver
#   ./PSVR2-DriverKit --undo          back to the driver that was used before this folder's
#   ./PSVR2-DriverKit --set-up-only   the first time's work without opening the app (exit 1: the driver doesn't load here)
set -u
HERE="$(cd "$(dirname "$(readlink -f "$0")")" && pwd)"
APP="$HERE/kit/PSVR2-DriverKit"
BUILD="$HERE/build"
PLUGIN="$BUILD/steamvr-monado-psvr2"
CONF_DIR="${XDG_CONFIG_HOME:-$HOME/.config}/PSVR2-DriverKit"
DATA_DIR="${XDG_DATA_HOME:-$HOME/.local/share}"
ENV_FILE="$CONF_DIR/driver.env"
OPENED="$HERE/.opened"
LOG="$HERE/kit/logs/first-start.log"
LAYER_FILE="$DATA_DIR/openxr/1/api_layers/implicit.d/XR_APILAYER_psvr2.json"
BEFORE="$CONF_DIR/before-ready-made" # the two files that named the driver before
USE_THIS=0
ONLY=0
case "${1:-}" in
--use-this) USE_THIS=1; shift ;;
--set-up-only) USE_THIS=1; ONLY=1; shift ;;
--undo)
	[ -e "$BEFORE/driver.env" ] || { echo "there was no other driver before this one"; exit 1; }
	cp "$BEFORE/driver.env" "$ENV_FILE" || exit 1
	[ ! -e "$BEFORE/$(basename "$LAYER_FILE")" ] || cp "$BEFORE/$(basename "$LAYER_FILE")" "$LAYER_FILE"
	touch "$OPENED" 2>/dev/null
	echo "used again: $(sed -n 's/^MONADO_BUILD="\(.*\)"$/\1/p' "$ENV_FILE")"
	exit 0
	;;
esac

value() { sed -n "s/^$1=\"\(.*\)\"[[:space:]]*\$/\1/p" "$2" 2>/dev/null | tail -n 1; }
say() { echo "$*"; echo "$*" >>"$LOG" 2>/dev/null; }

# Opens the app; $1: what it should tell the user.
open_app() {
	local app="$1" says="$2"
	shift 2
	[ "$ONLY" = 1 ] && exit "${RESULT:-0}"
	[ -n "$says" ] && export PSVR2_DRIVERKIT_SAYS="$says"
	exec "$app" "$@"
}

# Why this folder's driver can't run here (nothing: it can). Opened in a process of its own, as a driver that crashes there would
# take SteamVR with it.
problem() {
	local f out rc
	command -v python3 >/dev/null || { echo "python3 isn't installed"; return; }
	for f in "$PLUGIN/bin/linux64/driver_monado_psvr2.so" "$BUILD/src/xrt/targets/service/monado-service" \
		"$BUILD/src/xrt/targets/openxr/libopenxr_monado.so"; do
		out="$(env -u LD_LIBRARY_PATH ldd "$f" 2>&1 | grep 'not found' | sed 's/^[[:space:]]*//' | head -n 3 | tr '\n' ' ')"
		[ -n "$out" ] && { echo "$(basename "$f"): $out"; return; }
	done
	out="$(env -u LD_PRELOAD -u LD_LIBRARY_PATH timeout 60 python3 -I -c 'import ctypes, sys
try:
    ctypes.CDLL(sys.argv[1])
except OSError as e:
    print(e)
    sys.exit(1)' "$PLUGIN/bin/linux64/driver_monado_psvr2.so" 2>&1)"
	rc=$?
	[ "$rc" = 0 ] || echo "the driver can't be opened: ${out:-it ended with $rc}"
}

# The models hand tracking needs, where the driver looks for them. Mercury's two come from their authors, checked by hash (the same as
# in build-driver.sh): they name no licence that would let us pass them on.
hand_models() {
	local dir="$DATA_DIR/monado/hand-tracking-models" m f sum url
	mkdir -p "$dir" && cp -f "$HERE"/models/mediapipe/*.onnx "$HERE"/models/umetrack/*.onnx "$dir/" || return
	for m in "grayscale_detection_160x160.onnx 1f1a039a266e13dc186bb884430ebd9c8216bdda680ab08a533d4c671f27ed36" \
		"grayscale_keypoint_jan18.onnx 40c0daa598cedb993b54fff17685231b7465d6db342656c401b01c2029efd1d5"; do
		f="${m% *}"
		sum="${m#* }"
		echo "$sum  $dir/$f" | sha256sum -c --status - 2>/dev/null && continue
		for url in "https://gitlab.freedesktop.org/monado/utilities/hand-tracking-models/-/raw/master" \
			"https://github.com/moshimeow/mercury_steamvr_driver/raw/e3948ace94a9f2cbd949adf50ffcc082002337cc/src/steamvr_driver/mercury/resources/internal/hand-tracking-models"; do
			if curl -sfL --connect-timeout 15 --max-time 300 --retry 2 -o "$dir/$f.part" "$url/$f" &&
				echo "$sum  $dir/$f.part" | sha256sum -c --status -; then
				mv -f "$dir/$f.part" "$dir/$f"
				echo "hand tracking model $f downloaded into $dir"
				continue 2
			fi
			rm -f "$dir/$f.part"
		done
		echo "couldn't download the hand tracking model $f: hand tracking stays off until it's there; it's tried again at the next start"
	done
}

# Sony's controller models and icons, from the PlayStation VR2 App if Steam has it: they're Sony's, so they aren't in the download.
sony_models() {
	[ -d "$PLUGIN/resources/icons/playstation_vr2" ] && return
	local root="${STEAM_ROOT:-$HOME/.local/share/Steam}" lib r side
	{ printf '%s\n' "$root" "$HOME/.steam/steam"
		sed -n 's/^[[:space:]]*"path"[[:space:]]*"\(.*\)"/\1/p' "$root/steamapps/libraryfolders.vdf" 2>/dev/null; } | while IFS= read -r lib; do
		r="$lib/steamapps/common/PlayStation VR2 App/SteamVR_Plug-In/resources"
		[ -d "$r/rendermodels/playstation_vr2_sense_left" ] || continue
		mkdir -p "$PLUGIN/resources/rendermodels" "$PLUGIN/resources/icons"
		for side in left right; do cp -r "$r/rendermodels/playstation_vr2_sense_$side" "$PLUGIN/resources/rendermodels/"; done
		cp -r "$r/icons" "$PLUGIN/resources/icons/playstation_vr2"
		echo "controller models and icons copied from the PlayStation VR2 App"
		break
	done
}

# In the app menu, with its icon: Wayland's taskbars only have a window's icon from there. An entry that works, or that isn't ours,
# stays as it is.
menu_entry() {
	local entry="$DATA_DIR/applications/PSVR2-DriverKit.desktop" f n try
	if [ -e "$entry" ]; then
		grep -q '^X-PSVR2-DriverKit=' "$entry" || return
		try="$(sed -n 's/^TryExec=//p' "$entry")"
		[ -x "$try" ] && return
	fi
	for f in "$HERE"/share/icons/*.png; do
		n="$(basename "$f" .png)"
		install -D -m 644 "$f" "$DATA_DIR/icons/hicolor/${n}x$n/apps/psvr2-driverkit.png" || return
	done
	mkdir -p "$DATA_DIR/applications"
	{ grep -vE '^(Exec|TryExec)=' "$HERE/share/PSVR2-DriverKit.desktop"
		printf 'Exec="%s"\nTryExec=%s\nX-PSVR2-DriverKit=1\n' "${HERE//%/%%}/PSVR2-DriverKit" "$HERE/PSVR2-DriverKit"; } >"$entry"
}

# This folder's driver becomes the one that the app, the scripts and OpenXR use.
use_this() {
	local text
	mkdir -p "$CONF_DIR" "$(dirname "$LAYER_FILE")" || return 1
	if [ -n "$other" ] && [ "$(value READY_MADE "$ENV_FILE")" != 1 ]; then
		mkdir -p "$BEFORE" && cp "$ENV_FILE" "$BEFORE/" || return 1
		[ ! -e "$LAYER_FILE" ] || cp "$LAYER_FILE" "$BEFORE/" || return 1
	fi
	text="$(cat "$BUILD/openxr_monado-dev.json.in")" || return 1
	printf '%s\n' "${text//@FOLDER@/$HERE}" >"$BUILD/openxr_monado-dev.json" || return 1
	cat >"$LAYER_FILE" <<LAYER
{
    "file_format_version": "1.0.0",
    "api_layer": {
        "name": "XR_APILAYER_psvr2",
        "library_path": "$HERE/kit/tools/xr_layer/libxr_layer.so",
        "api_version": "1.0",
        "implementation_version": "2",
        "description": "PS VR2 DriverKit: passthrough for mixed reality games on SteamVR; frame timing log with XR_FRAME_LOG",
        "disable_environment": "DISABLE_XR_APILAYER_PSVR2"
    }
}
LAYER
	# The setting the SteamVR driver reads. Never over an existing one: that's the user's choice.
	[ -e "$CONF_DIR/settings.conf" ] || echo "HAND_TRACKING=1" >"$CONF_DIR/settings.conf"
	cat >"$ENV_FILE" <<ENV || return 1
# Written by $HERE/PSVR2-DriverKit $(date '+%Y-%m-%d %H:%M'): the ready-made driver in that folder is used. Read by
# launch-steamvr.sh, launch-openxr.sh and PSVR2-DriverKit (unless MONADO_BUILD is given). Compile Driver writes its own.
PSVR2_DRIVERKIT_HOME="$HERE"
MONADO_BUILD="$BUILD"
PSVR2_PLUGIN="$PLUGIN"
PSVR2_KIT="$HERE/kit"
SOURCE_COMMIT="$(value SOURCE_COMMIT "$HERE/version.env")"
SOURCE_DATE="$(value SOURCE_DATE "$HERE/version.env")"
SOURCE_REF="nightly"
HAND_TRACKING_BUILT="1"
RECOLOR_BUILT="0"
READY_MADE="1"
DRIVERKIT_VERSION="$(value DRIVERKIT_VERSION "$HERE/version.env")"
ENV
	menu_entry
}

RESULT=0
other="$(value MONADO_BUILD "$ENV_FILE")"
other_app="$(value PSVR2_KIT "$ENV_FILE")/PSVR2-DriverKit"
[ "$other" != "$BUILD" ] && [ -d "$other/steamvr-monado-psvr2" ] && [ -x "$other_app" ] || other=""
# Compiled after this folder was opened for the first time: that one is meant.
[ -n "$other" ] && [ "$USE_THIS" = 0 ] && [ -e "$OPENED" ] && open_app "$other_app" "" "$@"

if ! mkdir -p "$HERE/kit/logs" || ! touch "$OPENED"; then
	RESULT=1
	open_app "$APP" "This folder can't be written to ($HERE): unpack PSVR2-DriverKit into your home folder and open it from there." "$@"
fi
case "$HERE" in
*[\"\$\`\\]*)
	RESULT=1
	open_app "$APP" "This folder's name has a character in it that the driver can't use: rename it, and open PSVR2-DriverKit again." "$@"
	;;
esac

why="$(problem)"
if [ -n "$why" ]; then
	RESULT=1
	say "The ready-made driver can't run on this system: $why"
	text="The ready-made driver can't run on this system ($why)."
	[ -n "$other" ] && open_app "$other_app" "$text The driver you compiled is still used." "$@"
	open_app "$APP" "$text On the Compile Driver tab, press Install dependencies, then Compile Driver: that builds one for this PC." "$@"
fi
if ! use_this; then
	RESULT=1
	open_app "$APP" "Couldn't write the driver's folder into $CONF_DIR: see that you may write there, and open PSVR2-DriverKit again." "$@"
fi
say "using the driver in $HERE"
sony_models >>"$LOG" 2>&1
if [ "$ONLY" = 1 ]; then hand_models 2>&1 | tee -a "$LOG"; else hand_models >>"$LOG" 2>&1 & fi
open_app "$APP" "" "$@"
