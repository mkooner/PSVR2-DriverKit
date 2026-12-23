#!/usr/bin/env bash
# Copyright 2026, Mehrab Kooner
# SPDX-License-Identifier: BSL-1.0
#
# Compile the PS VR2 driver and install everything PSVR2-DriverKit needs into one folder, from our GitHub repository
# (https://github.com/mkooner/PSVR2-DriverKit, cloned or updated into <dest>/source; the source isn't selectable):
#
#   ./build-driver.sh [--dest <install folder>] [--no-hand-tracking] [--recolor] [--ref <release>]
#
#   --ref <release>  build a release (a tag such as v0.2) instead of the latest on the main branch ("nightly", the
#                    default; --ref nightly is the same). The release's own scripts and DriverKit are installed with
#                    it; DriverKit's Compile Driver in that older version builds the latest again.
#   --no-hand-tracking  build without hand tracking. By default Monado's Mercury hand tracking is built
#                    in: needs OpenCV and onnxruntime (install-deps.sh), and downloads its two models into
#                    ~/.local/share/monado/hand-tracking-models. Where they're missing, the driver is built without.
#   --recolor        build recolor in (experimental: colour for the camera picture in mixed reality games): its
#                    packages come from install-recolor.sh (run first if anything is missing), the model runs on the
#                    GPU through WebGPU (Vulkan, any GPU). Off by default.
#
#   <dest>/source                        the repository (main branch): the Monado fork in monado/, DriverKit, the kit
#   <dest>/build                         the Monado build: the SteamVR plugin (build/steamvr-monado-psvr2, with the
#                                        libraries Steam's runtime lacks bundled next to it, so SteamVR can load it
#                                        inside Steam's container too), monado-service and the OpenXR runtime
#                                        (build/openxr_monado-dev.json)
#   <dest>/kit                           DriverKit (built from the repository), the launch scripts and tools
#   ~/.config/PSVR2-DriverKit/driver.env where it went: the launch scripts and DriverKit read it, so everything that
#                                        uses the driver finds this build; also which commit was built (SOURCE_COMMIT,
#                                        SOURCE_DATE: DriverKit's Check compares it with GitHub)
#
# Default dest: ~/.local/share/PSVR2-DriverKit. Progress: "STEP n/5" lines and ninja's "[done/total]" (DriverKit's
# progress bar reads both). The repository is public; a signed-in GitHub CLI (gh) is used if there is one.
# SteamVR must be closed for the install step: it would still have the old plugin loaded.

set -euo pipefail

REPO_URL="https://github.com/mkooner/PSVR2-DriverKit.git"
REPO_BRANCH="main"
REPO_REF="" # a release tag, or empty for nightly (the main branch)
DEST="${HOME}/.local/share/PSVR2-DriverKit"
HAND_TRACKING=1
RECOLOR=0
ORIG_ARGS=("$@")
while [ $# -gt 0 ]; do
	case "$1" in
	--dest) DEST="$2"; shift 2 ;;
	--hand-tracking) HAND_TRACKING=1; shift ;;
	--no-hand-tracking) HAND_TRACKING=0; shift ;;
	--recolor) RECOLOR=1; shift ;;
	--no-recolor) RECOLOR=0; shift ;;
	--ref) REPO_REF="$2"; shift 2 ;;
	-h | --help) sed -n '4,30p' "$0"; exit 0 ;;
	*) echo "unknown option $1"; exit 2 ;;
	esac
done
[ "$REPO_REF" = nightly ] && REPO_REF=""
# Release tags only (v0.2, v1.0-rc1): nothing that git could read as an option or a path.
if [ -n "$REPO_REF" ] && ! [[ "$REPO_REF" =~ ^v[0-9][0-9A-Za-z._-]*$ ]]; then
	echo "ERROR: --ref takes a release tag such as v0.2 (or nightly), not '$REPO_REF'"
	exit 2
fi
mkdir -p "$DEST"
DEST="$(cd "$DEST" && pwd)"
REPO="$DEST/source"
SRC="$REPO/monado"
HERE="$REPO"
# From a terminal the output goes into the same log as DriverKit's Compile Driver writes.
if [ -t 1 ] && [ -z "${PSVR2_DK_LOGGED:-}" ]; then
	PSVR2_DK_LOGGED=1 bash "$0" "${ORIG_ARGS[@]}" 2>&1 | tee "$DEST/compile-output.log"
	exit "${PIPESTATUS[0]}"
fi
BUILD="$DEST/build"
KIT="$DEST/kit"
CONF_DIR="${XDG_CONFIG_HOME:-$HOME/.config}/PSVR2-DriverKit"

# Opens the driver in a process of its own, as SteamVR would: a driver (or a library of its) that crashes there would
# crash SteamVR, which then blocks the driver (safe mode). Python's own libraries may differ from SteamVR's, so only a
# crash counts (exit 2); a library that can't be loaded is only reported (exit 1).
load_test() {
	local py=python3 out rc
	[ -x /usr/bin/python3 ] && py=/usr/bin/python3
	out=$(env -u LD_PRELOAD timeout 60 "$py" -I -c 'import ctypes, sys
try:
    ctypes.CDLL(sys.argv[1])
except OSError as e:
    print(e)
    sys.exit(1)' "$1" 2>&1)
	rc=$?
	[ -n "$out" ] && printf '%s\n' "$out" | tail -4 | sed 's/^/       /'
	[ "$rc" -lt 2 ] && return "$rc"
	[ "$rc" -ge 128 ] && return 2
	return 1
}

echo "== PSVR2-DriverKit driver build"
if [ -n "$REPO_REF" ]; then
	echo "  source:  $REPO_URL (release $REPO_REF)"
else
	echo "  source:  $REPO_URL (nightly: the latest on $REPO_BRANCH)"
fi
echo "  install: $DEST"
echo "  hand tracking: $([ "$HAND_TRACKING" = 1 ] && echo "yes" || echo no)"
echo "  recolor: $([ "$RECOLOR" = 1 ] && echo "yes (experimental)" || echo no)"

TOOLS=(git cmake ninja python3 g++)
if [ "$HAND_TRACKING" = 1 ] && ! { command -v curl && command -v sha256sum; } >/dev/null; then
	echo "NOTE: curl or sha256sum isn't installed (Install dependencies adds them): building without hand tracking"
	HAND_TRACKING=0
fi
for tool in "${TOOLS[@]}"; do
	command -v "$tool" >/dev/null || { echo "ERROR: $tool not installed: press Install dependencies on DriverKit's Compile Driver tab"; exit 1; }
done

echo "STEP 1/5 download the source"
export GIT_TERMINAL_PROMPT=0
# The repository is public (no login needed); when the GitHub CLI is signed in, git uses its login for these commands only
# (your global git config is left as it is).
GIT_AUTH=()
if command -v gh >/dev/null && gh auth status >/dev/null 2>&1; then
	GIT_AUTH=(-c credential.helper= -c "credential.helper=!gh auth git-credential")
fi
NO_LOGIN="couldn't reach GitHub: check your internet connection"
# What to fetch: the main branch, or the release's tag (the same shallow fetch and hard reset either way, so switching
# between nightly and a release in the same install folder just moves the source to it).
FETCH_REF="$REPO_BRANCH"
[ -n "$REPO_REF" ] && FETCH_REF="refs/tags/$REPO_REF"
if [ -n "$REPO_REF" ] && ! git "${GIT_AUTH[@]}" ls-remote --exit-code --tags "$REPO_URL" "$FETCH_REF" >/dev/null 2>&1; then
	echo "ERROR: no release $REPO_REF on GitHub (or $NO_LOGIN)"
	exit 1
fi
if [ -d "$REPO/.git" ]; then
	if ! git "${GIT_AUTH[@]}" -C "$REPO" fetch --depth 1 origin "$FETCH_REF" >"$DEST/download.log" 2>&1 ||
		! git -C "$REPO" reset --hard FETCH_HEAD >>"$DEST/download.log" 2>&1; then
		tail -3 "$DEST/download.log"
		echo "ERROR: couldn't update $REPO from GitHub: $NO_LOGIN"
		exit 1
	fi
else
	if [ -e "$REPO" ] && [ -n "$(ls -A "$REPO" 2>/dev/null)" ]; then
		echo "ERROR: $REPO exists and isn't our repository: move it away or pick another install location"
		exit 1
	fi
	rmdir "$REPO" 2>/dev/null || true
	if ! git "${GIT_AUTH[@]}" clone --depth 1 --branch "${REPO_REF:-$REPO_BRANCH}" "$REPO_URL" "$REPO" >"$DEST/download.log" 2>&1; then
		tail -3 "$DEST/download.log"
		echo "ERROR: couldn't download $REPO_URL: $NO_LOGIN"
		exit 1
	fi
fi
echo "  $(git -C "$REPO" log -1 --format='commit %h, %cd: %s' --date=format:'%Y-%m-%d %H:%M')"
[ -f "$SRC/CMakeLists.txt" ] || { echo "ERROR: no Monado source in $SRC"; exit 1; }

# DriverKit runs the copy of this script built into it, which can be older than the one just downloaded (a DriverKit
# built before a build fix kept failing with the fix already downloaded): hand over to the downloaded copy when it
# differs, so build fixes reach older DriverKits. Once only: PSVR2_DK_HANDED_OVER stops a loop. Not for a release:
# its own script is older than this one and doesn't know --ref (v0.1's not even --hand-tracking), so this one builds it.
if [ -z "$REPO_REF" ] && [ -z "${PSVR2_DK_HANDED_OVER:-}" ] && [ -f "$REPO/build-driver.sh" ] &&
	! cmp -s "$0" "$REPO/build-driver.sh"; then
	echo "  this DriverKit's build script is older than the downloaded one: using the downloaded one"
	# Without --ref (this is nightly anyway): a downloaded script older than --ref would stop at the unknown option.
	HANDOVER_ARGS=()
	skip=0
	for a in "${ORIG_ARGS[@]}"; do
		if [ "$skip" = 1 ]; then skip=0; continue; fi
		if [ "$a" = --ref ]; then skip=1; continue; fi
		HANDOVER_ARGS+=("$a")
	done
	PSVR2_DK_HANDED_OVER=1 exec bash "$REPO/build-driver.sh" "${HANDOVER_ARGS[@]}" --dest "$DEST"
fi

# Rust only builds the DriverKit app; the driver and Monado don't use it. The app builds with the current packages
# (launcher-gui) from the Rust version its Cargo.toml names, and with older ones (launcher-gui/old-rust) from the one named
# there. With anything older, or without Rust, the driver is still compiled and installed: only the app stays as it is, and
# the end says so (APP_NOTE, APP_HOW).
APP_NOTE=""
APP_HOW=()
version_of() { "$1" --version 2>/dev/null | sed -nE 's/^cargo ([0-9]+\.[0-9]+).*/\1/p' || true; }
at_least() { [ "$(printf '%s\n%s\n' "$2" "$1" | sort -V | head -1)" = "$2" ]; } # $1 >= $2
needs_rust() { sed -nE 's/^rust-version = "([0-9.]+)"/\1/p' "$1" 2>/dev/null || true; }
choose_rust() {
	local new old c v
	APP_DIR="$REPO/launcher-gui"
	[ -f "$APP_DIR/Cargo.toml" ] || return 0
	new="$(needs_rust "$APP_DIR/Cargo.toml")"
	# Releases up to v0.5 don't say
	[ -z "$new" ] && grep -A1 '^name = "eframe"' "$APP_DIR/Cargo.lock" 2>/dev/null | grep -q '"0\.34\.' && new=1.92
	[ -n "$new" ] || return 0
	old="$(needs_rust "$APP_DIR/old-rust/Cargo.toml")"
	RUST_CARGO="$(command -v cargo || true)"
	RUST_HAS="$([ -z "$RUST_CARGO" ] || version_of "$RUST_CARGO")"
	if ! at_least "${RUST_HAS:-0}" "$new"; then
		# A newer one beside it: rustup's (not in PATH before the next login), or Ubuntu's cargo-1.xx packages.
		for c in "${CARGO_HOME:-$HOME/.cargo}/bin/cargo" /usr/lib/rust-*/bin/cargo; do
			[ -x "$c" ] || continue
			v="$(version_of "$c")"
			[ -n "$v" ] && ! at_least "${RUST_HAS:-0}" "$v" && RUST_CARGO="$c" RUST_HAS="$v"
		done
	fi
	if at_least "${RUST_HAS:-0}" "$new"; then
		echo "  Rust $RUST_HAS"
	elif [ -n "$old" ] && at_least "${RUST_HAS:-0}" "$old"; then
		APP_DIR="$APP_DIR/old-rust"
		echo "  Rust $RUST_HAS: building DriverKit with older packages (the current ones need Rust $new)"
	else
		c="$(command -v rustup || echo "${CARGO_HOME:-$HOME/.cargo}/bin/rustup")"
		if [ -x "$c" ]; then
			APP_HOW=("$c update stable" "$c default stable")
		elif command -v apt-get >/dev/null && apt-cache show rustup >/dev/null 2>&1; then
			APP_HOW=("sudo apt install rustup" "rustup default stable")
		elif command -v pacman >/dev/null; then
			APP_HOW=("sudo pacman -Syu --needed rust")
		else
			APP_HOW=("curl --proto '=https' --tlsv1.2 -sSf https://sh.rustup.rs | sh")
		fi
		if [ -n "$RUST_HAS" ]; then
			APP_NOTE="Rust $RUST_HAS is too old, it needs ${old:-$new} or newer"
		else
			APP_NOTE="Rust isn't installed or set up, it needs ${old:-$new} or newer"
		fi
		echo "WARNING: $APP_NOTE: compiling the driver, which doesn't use Rust, without updating the DriverKit app"
		return 0
	fi
	# cargo takes the rustc it finds in PATH
	[ "$RUST_CARGO" = "$(command -v cargo)" ] || PATH="$(dirname "$RUST_CARGO"):$PATH"
}
choose_rust

echo "STEP 2/5 configure"
# Only the PS VR2 drivers (headset, Sense controllers) plus the simulated ones the tests use; OpenCV, GStreamer, onnx,
# SDL2, the debug GUI and Basalt off, so the plugin's libraries are few enough to bundle (bundle_libs.py) and SteamVR
# can load it inside Steam's runtime container as well as on the host. monado-service stays on (OpenXR games).
# RealSense off too: the PS VR2 doesn't use it, and with a librealsense installed that lacks
# rs2::device::get_device_time_ms() (Monado's RealSense driver calls it) the build failed.
# With hand tracking, OpenCV and onnxruntime are on for Mercury (their libraries are bundled too, several hundred MB more with
# Arch's OpenCV); the EuRoC dataset driver OpenCV would also bring in stays off.
OFF=(-DXRT_HAVE_GST=OFF -DXRT_HAVE_SDL2=OFF -DXRT_OPENCV_HIGHGUI=OFF
	-DXRT_FEATURE_DEBUG_GUI=OFF -DXRT_FEATURE_SLAM=OFF -DXRT_FEATURE_RENDERDOC=OFF
	-DXRT_HAVE_BLUETOOTH=OFF -DXRT_HAVE_HIDAPI=OFF -DXRT_HAVE_REALSENSE=OFF -DXRT_BUILD_DRIVER_EUROC=OFF)
# Recolor (experimental, --recolor): built against the ONNX Runtime package install-recolor.sh puts in your home folder
# (the helper loads it and the WebGPU plugin at start). A release from before WebGPU recolor (--ref) never builds it.
RECOLOR_DIR_USED="${RECOLOR_DIR:-$HOME/.local/share/PSVR2-DriverKit/recolor}"
if [ "$RECOLOR" = 1 ] && ! grep -q RECOLOR_ORT_DIR "$SRC/src/xrt/targets/recolor/CMakeLists.txt" 2>/dev/null; then
	echo "NOTE: this version has no recolor for DriverKit: building without it"
	RECOLOR=0
fi
if [ "$RECOLOR" = 1 ]; then
	RC_SCRIPT="$HERE/install-recolor.sh"
	if ! bash "$RC_SCRIPT" --check >/dev/null 2>&1 && ! bash "$RC_SCRIPT"; then
		echo "NOTE: recolor's packages couldn't be installed (see above): building without recolor"
		RECOLOR=0
	fi
fi
if [ "$RECOLOR" = 1 ]; then
	OFF+=(-DXRT_FEATURE_RECOLOR_CAMERA=ON -DRECOLOR_ORT_DIR="$RECOLOR_DIR_USED/onnxruntime")
else
	OFF+=(-DXRT_FEATURE_RECOLOR_CAMERA=OFF)
fi
# cJSON from our own source: Steam's runtimes (sniper and 4) have no libcjson, so the OpenXR runtime couldn't load in the
# container Proton games run in (tried in both, 2026-11-30). Not for releases (--ref) from before that: they don't link.
if grep -q XRT_HAVE_SYSTEM_CJSON "$SRC/src/xrt/targets/steamvr_hand_view/CMakeLists.txt" 2>/dev/null; then
	OFF+=(-DXRT_HAVE_SYSTEM_CJSON=OFF)
fi
# Steam's sniper runtime, looked for in every Steam library before compiling: the bundling at the very end needs it.
# A release from before that option (--ref) does its own search, in ~/.local/share/Steam only.
RUNTIME=auto
BUNDLER="$SRC/src/xrt/targets/steamvr_psvr2/bundle_libs.py"
if grep -q -e '--find-runtime' "$BUNDLER" 2>/dev/null; then
	if ! RUNTIME=$(python3 -I "$BUNDLER" --find-runtime); then
		echo "ERROR: $RUNTIME"
		exit 1
	fi
	echo "  Steam runtime: $RUNTIME"
fi
if grep -q -e '--check-blas' "$BUNDLER" 2>/dev/null && ! BLAS=$(python3 -I "$BUNDLER" --check-blas); then
	echo "ERROR: ${BLAS:-the check for OpenBLAS failed}"
	exit 1
fi
configure() { # $1: ON or OFF, OpenCV and onnxruntime for hand tracking
	cmake -S "$SRC" -B "$BUILD" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo \
		-DXRT_FEATURE_STEAMVR_PLUGIN=ON -DXRT_FEATURE_SERVICE=ON -DXRT_FEATURE_OPENXR=ON \
		-DXRT_BUILD_DRIVER_PSVR2=ON -DXRT_BUILD_DRIVER_PSSENSE=ON -DXRT_BUILD_DRIVER_SIMULATED=ON \
		"${OFF[@]}" -DXRT_HAVE_OPENCV="$1" -DXRT_HAVE_ONNXRUNTIME="$1" \
		-DGIT_DESC="DriverKit-$(git -C "$REPO" rev-parse --short=9 HEAD)" \
		-DOVRN_BUNDLE_LIBS=ON -DOVRN_STEAM_RUNTIME="$RUNTIME" >"$DEST/configure.log" 2>&1
}
if [ "$HAND_TRACKING" = 1 ] &&
	! { configure ON && grep -q "^XRT_BUILD_DRIVER_HANDTRACKING:BOOL=ON" "$BUILD/CMakeCache.txt"; }; then
	cp -f "$DEST/configure.log" "$DEST/configure-hand-tracking.log"
	echo "NOTE: hand tracking needs OpenCV and onnxruntime, which weren't found: building without it. To get it, press"
	echo "      Install dependencies and compile again (log: $DEST/configure-hand-tracking.log)"
	HAND_TRACKING=0
fi
if [ "$HAND_TRACKING" = 0 ] && ! configure OFF; then
	tail -30 "$DEST/configure.log"
	echo "ERROR: configure failed (log: $DEST/configure.log)"
	exit 1
fi

echo "STEP 3/5 compile"
set +e
NINJA_STATUS="[%f/%t] " ninja -C "$BUILD" 2>&1 | tee "$DEST/compile.log" | while IFS= read -r line; do
	case "$line" in
	"["[0-9]*/[0-9]*"]"*) printf '%s\n' "${line:0:160}" ;;
	*error* | *FAILED*) printf '%s\n' "$line" ;;
	esac
done
rc=${PIPESTATUS[0]}
set -e
[ "$rc" = 0 ] || { echo "ERROR: compile failed (log: $DEST/compile.log)"; exit 1; }
PLUGIN="$BUILD/steamvr-monado-psvr2"
[ -f "$PLUGIN/bin/linux64/driver_monado_psvr2.so" ] || { echo "ERROR: the SteamVR plugin wasn't built"; exit 1; }
if grep -q -e '--check-blas' "$BUNDLER" 2>/dev/null; then
	# Again, as the build only bundles when it links the driver: an unchanged one would keep its old libraries.
	# With the libraries the driver opens at run time, as the build's own bundling names them (hand tracking's
	# onnxruntime): without them this run took the copies the build had just bundled for unneeded and removed them,
	# and hand tracking in SteamVR found no onnxruntime (2026-12-16 22:06).
	DLOPEN=()
	ORT_LIB="$(sed -n 's/^ONNXRuntime_LIBRARY:FILEPATH=//p' "$BUILD/CMakeCache.txt" 2>/dev/null)"
	if grep -q -e '--dlopen' "$BUNDLER" && grep -q '^XRT_HAVE_ONNXRUNTIME:BOOL=ON' "$BUILD/CMakeCache.txt" &&
		[ -n "$ORT_LIB" ]; then
		DLOPEN=(--dlopen "$(dirname "$ORT_LIB")/libonnxruntime.so.1")
	fi
	python3 -I "$BUNDLER" "$PLUGIN/bin/linux64/driver_monado_psvr2.so" "$RUNTIME" "${DLOPEN[@]}" >"$DEST/bundle.log" 2>&1 ||
		{ tail -3 "$DEST/bundle.log"; echo "ERROR: the driver's libraries couldn't be bundled (log: $DEST/bundle.log)"; exit 1; }
	grep -E '^FlexiBLAS replaced' "$DEST/bundle.log" | sed 's/^/  /' || true
fi
rc=0
load_test "$PLUGIN/bin/linux64/driver_monado_psvr2.so" || rc=$?
case "$rc" in
0) echo "  the driver loads" ;;
2) echo "ERROR: the driver was compiled but crashes when it's loaded (see above), and would crash SteamVR"; exit 1 ;;
*) echo "  note: the driver couldn't be loaded here (see above)" ;;
esac
[ -x "$BUILD/src/xrt/targets/service/monado-service" ] || { echo "ERROR: monado-service wasn't built"; exit 1; }

# Recolor: the model on this PC's GPU against the CPU, once (psvr2-recolor --check): a GPU or driver that can't run it
# shows here, not in a game. Not a reason to stop: the driver works without recolor.
if [ "$RECOLOR" = 1 ] && [ -x "$BUILD/src/xrt/targets/recolor/psvr2-recolor" ]; then
	echo "  checking recolor on this PC's GPU..."
	if ! RECOLOR_DIR="$RECOLOR_DIR_USED" "$BUILD/src/xrt/targets/recolor/psvr2-recolor" --check 2>/dev/null; then
		echo "NOTE: recolor's check on the GPU failed (above): recolor won't work on this PC; the rest of the driver does"
	fi
fi
echo "STEP 4/5 DriverKit, scripts and tools"
# Sony's Sense render models and PS VR2 icons, from the PlayStation VR2 App if it's installed in one of Steam's
# libraries: copied into the driver's resources (they're Sony's files, so they aren't in the repository). The driver
# uses them when they're there; without them SteamVR shows Oculus controllers and generic icons.
SONY_RES=""
STEAM_ROOT="${STEAM_ROOT:-$HOME/.local/share/Steam}"
LIBS=("$STEAM_ROOT" "$HOME/.steam/steam")
if [ -f "$STEAM_ROOT/steamapps/libraryfolders.vdf" ]; then
	while IFS= read -r lib; do LIBS+=("$lib"); done < <(sed -n 's/^[[:space:]]*"path"[[:space:]]*"\(.*\)"/\1/p' "$STEAM_ROOT/steamapps/libraryfolders.vdf")
fi
for lib in "${LIBS[@]}"; do
	r="$lib/steamapps/common/PlayStation VR2 App/SteamVR_Plug-In/resources"
	[ -d "$r/rendermodels/playstation_vr2_sense_left" ] && SONY_RES="$r" && break
done
if [ -n "$SONY_RES" ]; then
	mkdir -p "$PLUGIN/resources/rendermodels" "$PLUGIN/resources/icons"
	for side in left right; do
		rm -rf "$PLUGIN/resources/rendermodels/playstation_vr2_sense_$side"
		cp -r "$SONY_RES/rendermodels/playstation_vr2_sense_$side" "$PLUGIN/resources/rendermodels/"
	done
	rm -rf "$PLUGIN/resources/icons/playstation_vr2"
	cp -r "$SONY_RES/icons" "$PLUGIN/resources/icons/playstation_vr2"
	echo "  PS VR2 render models and icons copied from the PlayStation VR2 App"
else
	echo "  note: PlayStation VR2 App not found in Steam's libraries: SteamVR will show generic controller models and icons"
fi
mkdir -p "$KIT/tools" "$KIT/analysis" "$KIT/logs"
for f in launch-steamvr.sh launch-openxr.sh summarize.sh build-driver.sh install-deps.sh install-recolor.sh README.md ROOM.md; do
	[ -f "$HERE/$f" ] && cp -f "$HERE/$f" "$KIT/"
done
# install-deps.sh installs our copy of the udev rules from udev/ next to itself.
if [ -f "$HERE/udev/70-xrhardware.rules" ]; then
	mkdir -p "$KIT/udev"
	cp -f "$HERE/udev/70-xrhardware.rules" "$KIT/udev/"
fi
for f in steamvr_frame_shift.py steamvr_probe.py steamvr_timeline.py; do
	[ -f "$HERE/analysis/$f" ] && cp -f "$HERE/analysis/$f" "$KIT/analysis/"
done
[ -f "$HERE/tools/openvr_paths.py" ] && cp -f "$HERE/tools/openvr_paths.py" "$KIT/tools/"
[ -f "$HERE/tools/stop-steamvr.sh" ] && cp -f "$HERE/tools/stop-steamvr.sh" "$KIT/tools/"
[ -f "$HERE/tools/cpusample.py" ] && cp -f "$HERE/tools/cpusample.py" "$KIT/tools/"
[ -f "$HERE/tools/gesture_prompts.py" ] && cp -f "$HERE/tools/gesture_prompts.py" "$KIT/tools/"
# Our OpenXR layer (tools/xr_layer, XR_APILAYER_psvr2), installed as an implicit layer so every OpenXR app has it:
# passthrough for mixed reality games on SteamVR (its runtime offers only OPAQUE; the layer adds ALPHA_BLEND while our
# driver can put the cameras behind the game), and the frame timing log when XR_FRAME_LOG is set. Off for one app:
# DISABLE_XR_APILAYER_PSVR2=1. The old frame-log-only folder is replaced.
rm -rf "$KIT/tools/xr_frame_log"
if [ -d "$HERE/tools/xr_layer" ]; then
	cp -rf "$HERE/tools/xr_layer" "$KIT/tools/"
	rm -f "$KIT/tools/xr_layer/libxr_layer.so"
	LAYER_DIR="${XDG_DATA_HOME:-$HOME/.local/share}/openxr/1/api_layers/implicit.d"
	if gcc -O2 -fPIC -shared -o "$KIT/tools/xr_layer/libxr_layer.so" "$KIT/tools/xr_layer/xr_layer.c" -lpthread &&
		mkdir -p "$LAYER_DIR"; then
		cat >"$LAYER_DIR/XR_APILAYER_psvr2.json" <<LAYER
{
    "file_format_version": "1.0.0",
    "api_layer": {
        "name": "XR_APILAYER_psvr2",
        "library_path": "$KIT/tools/xr_layer/libxr_layer.so",
        "api_version": "1.0",
        "implementation_version": "2",
        "description": "PS VR2 DriverKit: passthrough for mixed reality games on SteamVR; frame timing log with XR_FRAME_LOG",
        "disable_environment": "DISABLE_XR_APILAYER_PSVR2"
    }
}
LAYER
		echo "OpenXR layer XR_APILAYER_psvr2 installed ($LAYER_DIR)"
	else
		echo "WARNING: the OpenXR layer couldn't be built: mixed reality games on SteamVR won't see the room"
	fi
fi
# The OpenVR tools (background clients: room setup, probes, timing): built against SteamVR's own libopenvr_api.
STEAMVR_DIR="$(python3 -I "$HERE/tools/openvr_paths.py" find-steamvr 2>/dev/null || echo "${STEAMVR_DIR:-$HOME/.local/share/Steam/steamapps/common/SteamVR}")"
HDR="$SRC/src/external/openvr_includes"
for t in vrlaunch vrprobe vrframetiming vrposelog vrhandlog vrposeprobe vrdisplaydump; do
	[ -f "$HERE/tools/$t.cpp" ] || continue
	cp -f "$HERE/tools/$t.cpp" "$KIT/tools/"
	if [ -f "$STEAMVR_DIR/bin/linux64/libopenvr_api.so" ] &&
		g++ -O2 -o "$KIT/tools/$t" "$HERE/tools/$t.cpp" -I"$HDR" -L"$STEAMVR_DIR/bin/linux64" -lopenvr_api \
			-Wl,-rpath,"$STEAMVR_DIR/bin/linux64" -lpthread 2>"$KIT/tools/$t.build.log"; then
		rm -f "$KIT/tools/$t.build.log"
	elif [ -x "$HERE/tools/$t" ]; then
		cp -f "$HERE/tools/$t" "$KIT/tools/"
	else
		echo "  note: tools/$t not built (see $KIT/tools/$t.build.log)"
	fi
done
if [ -f "$REPO/launcher-gui/Cargo.toml" ] && [ -z "$APP_NOTE" ]; then
	if CARGO_TARGET_DIR="$DEST/cargo-target" cargo build --release --manifest-path "${APP_DIR:-$REPO/launcher-gui}/Cargo.toml" \
		>"$DEST/driverkit-build.log" 2>&1; then
		# Not over the one that may be running
		cp -f "$DEST/cargo-target/release/PSVR2-DriverKit" "$KIT/PSVR2-DriverKit.new"
		mv -f "$KIT/PSVR2-DriverKit.new" "$KIT/PSVR2-DriverKit"
	else
		tail -20 "$DEST/driverkit-build.log"
		APP_NOTE="it didn't build, see $DEST/driverkit-build.log"
	fi
fi

if [ "$HAND_TRACKING" = 1 ]; then
	# Mercury's two models, where Monado looks for them: from Monado's hand-tracking-models, else the same files in their
	# author's SteamVR driver (a fixed commit). Checked by hash, so it doesn't matter which one answered. Not in our
	# repository: neither place states a license for them. Without them the driver works, hand tracking stays off.
	MODELS="${XDG_DATA_HOME:-$HOME/.local/share}/monado/hand-tracking-models"
	MODELS_URLS=("https://gitlab.freedesktop.org/monado/utilities/hand-tracking-models/-/raw/master"
		"https://github.com/moshimeow/mercury_steamvr_driver/raw/e3948ace94a9f2cbd949adf50ffcc082002337cc/src/steamvr_driver/mercury/resources/internal/hand-tracking-models")
	mkdir -p "$MODELS"
	for m in "grayscale_detection_160x160.onnx 1f1a039a266e13dc186bb884430ebd9c8216bdda680ab08a533d4c671f27ed36" \
		"grayscale_keypoint_jan18.onnx 40c0daa598cedb993b54fff17685231b7465d6db342656c401b01c2029efd1d5"; do
		f="${m% *}"
		sum="${m#* }"
		if [ -f "$MODELS/$f" ] && [ "$(sha256sum "$MODELS/$f" | cut -d' ' -f1)" = "$sum" ]; then
			continue
		fi
		got=0
		for url in "${MODELS_URLS[@]}"; do
			if curl -sfL --connect-timeout 15 --max-time 300 --retry 2 --retry-delay 2 -o "$MODELS/$f.part" "$url/$f" &&
				[ "$(sha256sum "$MODELS/$f.part" | cut -d' ' -f1)" = "$sum" ]; then
				mv -f "$MODELS/$f.part" "$MODELS/$f"
				echo "  hand tracking model $f downloaded into $MODELS (from ${url%%/raw/*})"
				got=1
				break
			fi
			rm -f "$MODELS/$f.part"
			echo "  hand tracking model $f: not from ${url%%/raw/*}"
		done
		if [ "$got" = 0 ]; then
			echo "NOTE: couldn't download the hand tracking model $f: the driver works, but hand tracking stays off until it's"
			echo "      there. Compile again when your internet connection or those servers are back."
		fi
	done
	# MediaPipe's hand models (in our repository, models/mediapipe; see its NOTICE): the driver uses them when present.
	cp -f "$REPO"/models/mediapipe/*.onnx "$MODELS/" 2>/dev/null && echo "  MediaPipe hand models copied into $MODELS"
	# UmeTrack's (models/umetrack; CC BY-NC 4.0, see its NOTICE): with all of them there the driver follows hands with
	# UmeTrack, without any setting. A release from before UmeTrack doesn't have the folder.
	if [ -d "$REPO/models/umetrack" ]; then
		if cp -f "$REPO"/models/umetrack/*.onnx "$MODELS/"; then
			echo "  UmeTrack hand models copied into $MODELS: hand tracking uses UmeTrack"
		else
			echo "NOTE: couldn't copy UmeTrack's hand models into $MODELS: hand tracking works without them, less precisely"
		fi
	fi
fi

echo "STEP 5/5 record the install location"
mkdir -p "$CONF_DIR"
# The setting the SteamVR driver reads, for someone who compiled without opening DriverKit (which writes it, from its
# Settings tab, when it compiles). Never over an existing one: that's the user's choice.
if [ "$HAND_TRACKING" = 1 ] && [ ! -e "$CONF_DIR/settings.conf" ]; then
	echo "HAND_TRACKING=1" >"$CONF_DIR/settings.conf"
fi
cat >"$CONF_DIR/driver.env" <<EOF
# Written by build-driver.sh $(date '+%Y-%m-%d %H:%M'): where the PS VR2 driver was compiled to. Read by
# launch-steamvr.sh, launch-openxr.sh and PSVR2-DriverKit (unless MONADO_BUILD is given).
PSVR2_DRIVERKIT_HOME="$DEST"
MONADO_BUILD="$BUILD"
PSVR2_PLUGIN="$PLUGIN"
PSVR2_KIT="$KIT"
MONADO_SOURCE="$SRC"
SOURCE_COMMIT="$(git -C "$REPO" rev-parse HEAD)"
SOURCE_DATE="$(git -C "$REPO" log -1 --format=%cI)"
SOURCE_REF="${REPO_REF:-nightly}"
HAND_TRACKING_BUILT="$HAND_TRACKING"
RECOLOR_BUILT="$RECOLOR"
EOF
echo "  $CONF_DIR/driver.env"

# DriverKit in the app menu, with its icon: Wayland's taskbars only have a window's icon from there. Only written over our
# own entry (X-PSVR2-DriverKit), and gone from the menu when the install folder is (TryExec).
install_menu_entry() {
	local app="$KIT/PSVR2-DriverKit" data="${XDG_DATA_HOME:-$HOME/.local/share}" entry f n
	entry="$data/applications/PSVR2-DriverKit.desktop"
	[ -x "$app" ] && [ -f "$REPO/launcher-gui/assets/icon/256.png" ] && [ -f "$REPO/appimage/PSVR2-DriverKit.desktop" ] || return 0
	if [ -e "$entry" ] && ! grep -q '^X-PSVR2-DriverKit=' "$entry"; then
		echo "  note: $entry isn't ours, left as it is"
		return 0
	fi
	for f in "$REPO"/launcher-gui/assets/icon/[0-9]*.png; do
		n="$(basename "$f" .png)"
		install -D -m 644 "$f" "$data/icons/hicolor/${n}x$n/apps/psvr2-driverkit.png" || return 0
	done
	mkdir -p "$data/applications"
	python3 -I - "$REPO/appimage/PSVR2-DriverKit.desktop" "$entry" "$app" <<'PY' && echo "  menu entry: $entry"
import os, re, sys
src, entry, app = sys.argv[1:]
text = app.replace("\\", "\\\\")  # a desktop file's strings have escapes, and Exec has its own quoting on top
run = re.sub(r'(["`$\\])', r"\\\1", app).replace("\\", "\\\\").replace("%", "%%")
lines = [l for l in open(src, encoding="utf-8").read().splitlines() if not l.startswith(("Exec=", "TryExec="))]
lines += [f'Exec="{run}"', f"TryExec={text}", "X-PSVR2-DriverKit=1"]
with open(entry + ".part", "w", encoding="utf-8") as f:
    f.write("\n".join(lines) + "\n")
os.replace(entry + ".part", entry)
PY
}
install_menu_entry || echo "  note: DriverKit's menu entry couldn't be written"
echo "DONE plugin: $PLUGIN"
echo "DONE monado-service: $BUILD/src/xrt/targets/service/monado-service"
echo "DONE OpenXR runtime: $BUILD/openxr_monado-dev.json"
echo "DONE kit: $KIT"
if [ -n "$APP_NOTE" ]; then
	echo
	echo "The driver is compiled and installed. You can go on using the DriverKit app you have."
	if [ ${#APP_HOW[@]} -gt 0 ]; then
		echo "To update the app too, run this in a terminal, then press Compile Driver again:"
		printf '    %s\n' "${APP_HOW[@]}"
	fi
	echo "This is also in $DEST/compile-output.log"
	echo "WARNING: the DriverKit app wasn't updated: $APP_NOTE"
fi
