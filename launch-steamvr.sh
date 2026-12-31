#!/usr/bin/env bash
# Launch SteamVR on our Monado build (psvr2-headset-constellation) for PS VR2 testing.
#
# Usage:
#   ./launch-steamvr.sh            launch, wait until SteamVR exits, restore config, summarize logs
#   ./launch-steamvr.sh --restore  only restore the OpenVR config (if a previous run was killed)
#
# What it does:
#   1. Registers ONLY our build's SteamVR plugin (build/steamvr-monado-psvr2, driver_monado_psvr2) for the session
#      (openvrpaths.vrpath, tools/openvr_paths.py), so Sony's PlayStation VR2 App driver doesn't fight over the headset,
#      and SteamVR as the runtime games get. What it changed is taken back afterwards; what others changed stays.
#   2. Starts SteamVR normally, inside Steam's Linux Runtime container, with the container-ready plugin from
#      ../trial/build-steamvr (a minimal build with its libraries bundled next to it, OVRN_BUNDLE_LIBS): Steam games
#      run inside that container too and can only connect to a SteamVR running there (2026-11-19). Without that
#      build, or with HOST_STEAMVR=1, SteamVR runs on the host (VALVE_SKIP_RUNTIME_SAFETY, the old way: the full
#      build's libraries aren't in the container) and Steam games can't connect.
#   3. Enables the PS VR2 / Sense / constellation debug logs.
#   4. When SteamVR exits (or on Ctrl+C), takes the registration back and copies + summarizes the logs.
#
# Monado runs inside SteamVR's vrserver with this plugin, so don't run monado-service at the same time.

set -u

HERE="$(cd "$(dirname "$0")" && pwd)"
# Where DriverKit's Compile Driver tab (build-driver.sh) put the driver: used unless MONADO_BUILD is given.
DK_ENV="${XDG_CONFIG_HOME:-$HOME/.config}/PSVR2-DriverKit/driver.env"
if [ -z "${MONADO_BUILD:-}" ] && [ -f "$DK_ENV" ]; then
	MONADO_BUILD="$(. "$DK_ENV" && printf '%s' "${MONADO_BUILD:-}")"
	[ -n "$MONADO_BUILD" ] && [ -d "$MONADO_BUILD" ] || unset MONADO_BUILD
fi
BUILD="${MONADO_BUILD:-$HERE/../trial/build}"
# The container-ready plugin (build-steamvr: cmake -S trial -B trial/build-steamvr with only the PS VR2 drivers and
# -DOVRN_BUNDLE_LIBS=ON, see ROOM.md / README): preferred unless MONADO_BUILD is given.
STEAMVR_BUILD="${STEAMVR_BUILD:-$HERE/../trial/build-steamvr}"
if [ "${IN_CONTAINER:-0}" = 1 ] && [ -z "${MONADO_BUILD:-}" ] && [ -f "$STEAMVR_BUILD/steamvr-monado-psvr2/bin/linux64/libceres.so.4" ]; then
	BUILD="$STEAMVR_BUILD"
fi
# The PS VR2 SteamVR driver (trial/src/xrt/state_trackers/steamvr_psvr2): SteamVR owns the display. The previous plugin
# (steamvr_drv, driver_monado) was removed on 2026-11-18.
PLUGIN="$BUILD/steamvr-monado-psvr2"
DRIVER=driver_monado_psvr2
# Defaults: SteamVR's own async reprojection setting (ASYNC=1 asks the driver to turn it on for the session, as in the
# 2026-11-18 17:44 run; off by default since 2026-11-21) and the SteamVRLinuxFixes layer off. The driver applies them
# itself however SteamVR is started (ovrn_provider.cpp applyCompositorDefaults); ASYNC=1 / LINUX_FIXES=1 reach it as
# OVRN_ASYNC=1 / OVRN_LINUX_FIXES=1.
export ASYNC="${ASYNC:-0}"
LINUX_FIXES="${LINUX_FIXES:-0}"
[ "$ASYNC" = 1 ] && export OVRN_ASYNC=1
[ "$LINUX_FIXES" = 1 ] && export OVRN_LINUX_FIXES=1
command -v python3 >/dev/null || { echo "  [!!] python3 is needed to edit the OpenVR config"; exit 1; }
openvr_paths() { python3 -I "$HERE/tools/openvr_paths.py" "$@"; }
[ -f "$HERE/tools/stop-steamvr.sh" ] || { echo "  [!!] tools/stop-steamvr.sh is missing next to this script: compile the driver again"; exit 1; }
[ -f "$HERE/tools/openvr_paths.py" ] || { echo "  [!!] tools/openvr_paths.py is missing next to this script: compile the driver again"; exit 1; }
VRPATH="$(openvr_paths path)"
BACKUP="$VRPATH.psvr2-test-backup" # left by launchers before 2026-11-30 that were killed
SESSION="$VRPATH.psvr2-driverkit-session"
# Steam and SteamVR where they are (any Steam library); SteamVR's own config and log folders from openvrpaths.vrpath.
STEAMVR="$(openvr_paths find-steamvr)" || STEAMVR="${STEAMVR_DIR:-${STEAM_ROOT:-$HOME/.local/share/Steam}/steamapps/common/SteamVR}"
STEAM_ROOT="${STEAM_ROOT:-$HOME/.local/share/Steam}"
STEAM_LOGS="$(openvr_paths dir log)" || STEAM_LOGS="$STEAM_ROOT/logs"
STEAM_CONFIG="$(openvr_paths dir config)" || STEAM_CONFIG="$STEAM_ROOT/config"
LOGDIR="$HERE/logs"
STAMP="$(date +%Y%m%d-%H%M%S)"
SESSION_T0="$(date +%s)"
LOG="$LOGDIR/steamvr-$STAMP.log"

restore_config() {
	openvr_paths end --state "$SESSION" --old-backup "$BACKUP"
	async_restore
}

# ASYNC=1 writes enableLinuxVulkanAsync into SteamVR's settings for this session only: take it out again when SteamVR
# has closed, so other drivers (Sony's) keep SteamVR's default.
ASYNC_MARK="$(dirname "$VRPATH")/psvr2-test-async-set"
async_restore() {
	[ -f "$ASYNC_MARK" ] || return 0
	pgrep -x vrserver >/dev/null && return 0 # SteamVR still running
	python3 -I - "$(cat "$ASYNC_MARK")" <<'PYEOF'
import json, sys
path = sys.argv[1]
try:
    with open(path) as f:
        cfg = json.load(f)
except (OSError, ValueError):
    sys.exit(0)
if cfg.get("steamvr", {}).pop("enableLinuxVulkanAsync", None) is not None:
    with open(path, "w") as f:
        json.dump(cfg, f, indent=3)
    print("Async reprojection setting removed from SteamVR's settings again (SteamVR default).")
PYEOF
	rm -f "$ASYNC_MARK"
}

# bluetoothctl with a time limit ($1, seconds): without a Bluetooth service it waits forever (GitHub issue 6). That's a PC
# with no adapter, or one whose service is stopped. 124 or 137: it didn't answer.
bt() {
	local limit=$1
	shift
	timeout -k 1 "$limit" bluetoothctl "$@" </dev/null 2>/dev/null
}
bt_adapter() { compgen -G '/sys/class/bluetooth/hci*' >/dev/null; }

# When SteamVR is closed, disconnect the Sense controllers over Bluetooth so they don't stay on (like Sony's
# controllers do when the host drops them, they then power down). CONTROLLERS_OFF=0 leaves them connected.
controllers_off() {
	[ "${CONTROLLERS_OFF:-1}" = 1 ] || return 0
	command -v bluetoothctl >/dev/null && bt_adapter || return 0
	pgrep -x vrserver >/dev/null && return 0 # SteamVR still running (e.g. --restore while it runs)
	local devices info mac name
	devices=$(bt 3 devices) || return 0 # Bluetooth doesn't answer: nothing to ask it
	while read -r _ mac name; do
		[[ $name == *"PlayStation VR2 Sense"* ]] || continue
		info=$(bt 3 info "$mac")
		[ $? -lt 124 ] || return 0
		[[ $info == *"Connected: yes"* ]] || continue
		bt 5 disconnect "$mac" >/dev/null
		case $? in
		0) echo "Disconnected $name ($mac)." ;;
		124 | 137)
			echo "Couldn't disconnect $name ($mac): Bluetooth doesn't answer."
			return 0
			;;
		*) echo "Couldn't disconnect $name ($mac)." ;;
		esac
	done <<<"$devices"
}

if [ "${1-}" = "--restore" ]; then
	restore_config
	exit 0
fi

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

echo "== Pre-flight"
fail() { echo "  [!!] $*"; exit 1; }
[ -f "$PLUGIN/driver.vrdrivermanifest" ] || fail "plugin not built: $PLUGIN (build with XRT_FEATURE_STEAMVR_PLUGIN=ON)"
[ -f "$PLUGIN/bin/linux64/$DRIVER.so" ] || fail "$DRIVER.so missing in $PLUGIN"
[ -x "$STEAMVR/bin/vrstartup.sh" ] || fail "SteamVR not found at $STEAMVR (set STEAMVR_DIR)"
[ -f "$VRPATH" ] || fail "no OpenVR config at $VRPATH: run SteamVR once normally first"
if pgrep -x vrserver >/dev/null || pgrep -x vrmonitor >/dev/null; then
	fail "SteamVR is already running, close it first"
fi
if pgrep -x monado-service >/dev/null; then
	fail "monado-service is running; the SteamVR plugin runs Monado itself, stop it first"
fi
if pgrep -f 'ignition_server.exe' >/dev/null; then
	# Left over from Sony's driver (Ignition route); it holds the headset, so our driver can't open it.
	echo "  [!!] Ignition server (Sony driver helper) is running and holds the headset."
	if [ -t 0 ]; then
		read -r -p "       Stop it now? It restarts the next time you use Sony's driver. [y/N] " a
		[ "${a,,}" = y ] || fail "stop it first: pkill -f ignition_server.exe"
		pkill -f 'ignition_server.exe'
		sleep 2
	else
		fail "stop it first: pkill -f ignition_server.exe"
	fi
fi
missing=$(ldd "$PLUGIN/bin/linux64/$DRIVER.so" | grep -c 'not found')
[ "$missing" = 0 ] || fail "$DRIVER.so has $missing unresolved libraries (ldd)"
rc=0
load_test "$PLUGIN/bin/linux64/$DRIVER.so" || rc=$?
case "$rc" in
0) echo "  [ok] the driver loads" ;;
2) fail "the driver crashes when it's loaded (see above) and would crash SteamVR, so SteamVR wasn't started: press Install dependencies, then Compile Driver, in DriverKit" ;;
*) echo "  [??] the driver couldn't be loaded in a test (see above)" ;;
esac
echo "  [ok] plugin: $PLUGIN"
echo "  [ok] SteamVR: $STEAMVR"
if [ -f "$SESSION" ] || [ -f "$BACKUP" ]; then
	echo "  [!!] a previous run was killed before it took its registration back; doing that first"
	restore_config
fi
openvr_paths check --steamvr "$STEAMVR" || fail "SteamVR's registration can't be used (see above)"
lsusb | grep -qi '054c:0cde' && echo "  [ok] PS VR2 headset on USB" || echo "  [??] PS VR2 headset not seen on USB (054c:0cde)"
pgrep -x steam >/dev/null && echo "  [ok] Steam is running" || echo "  [--] Steam isn't running: it is started in the background (tray only) with SteamVR"
# The Sense controllers reach the driver over Bluetooth only: say which are paired and connected (a user's 2026-11-23
# runs had none connected and the logs didn't show it). Only a warning: one turned on after the start is picked up.
if ! bt_adapter; then
	echo "  [??] no Bluetooth adapter: plug one in or turn it on, the Sense controllers need it (hand tracking works without)"
elif command -v bluetoothctl >/dev/null; then
	devices=$(bt 3 devices)
	rc=$?
	sense=$(grep 'PlayStation VR2 Sense' <<<"$devices" || true)
	if [ "$rc" -ge 124 ]; then
		echo "  [??] Bluetooth doesn't answer: is its service running? (systemctl status bluetooth)"
	elif [ -z "$sense" ]; then
		echo "  [??] no PS VR2 Sense controller paired over Bluetooth: pair each once (hold Create + PS until the light flashes, then pair it in the Bluetooth settings)"
	else
		while read -r _ mac name; do
			info=$(bt 3 info "$mac")
			if [ $? -ge 124 ]; then
				echo "  [??] Bluetooth doesn't answer: is its service running? (systemctl status bluetooth)"
				break
			elif [[ $info == *"Connected: yes"* ]]; then
				echo "  [ok] $name ($mac) connected over Bluetooth"
			else
				echo "  [??] $name ($mac) paired but not connected: press its PS button"
			fi
		done <<< "$sense"
	fi
else
	echo "  [??] bluetoothctl not found: can't check the Sense controllers' Bluetooth connection"
fi
# udev rules: without them only root can open the headset and the controllers, and Monado finds no controllers without
# saying why (a user's 2026-11-23 PC). install-deps.sh installs xr-hardware's PS VR2 entries when none cover them.
rules=""
for f in /etc/udev/rules.d/*.rules /run/udev/rules.d/*.rules /usr/lib/udev/rules.d/*.rules /lib/udev/rules.d/*.rules; do
	[ -r "$f" ] || continue
	if grep -qi '054c' "$f" && grep -qi '0cde' "$f" && grep -qi '0e45' "$f" && grep -qi '0e46' "$f"; then
		rules="$f"
		break
	fi
done
if [ -n "$rules" ]; then
	echo "  [ok] udev rules for the PS VR2 and Sense controllers: $rules"
else
	echo "  [!!] no udev rules for the PS VR2 and Sense controllers: the controllers won't be found. Press DriverKit's"
	echo "       Set XR Hardware Rules (Compile Driver tab); or run ./install-deps.sh and turn Bluetooth off and on."
	echo "       Then press PS on each controller"
fi
# SteamVR's high-priority GPU queue (CAP_SYS_NICE on vrcompositor-launcher, SteamVR's own setup step): without it the
# compositor has no async reprojection, so a game's missed frames show as the screen dropping to SteamVR's fallback
# and back, a bright/dark flicker (a user's Arc A750, 2026-11-23: 1134 timeouts in 2 minutes, 0 reprojected).
# Only reported: DriverKit's GPU queue buttons (Compile Driver tab) change it when the user chooses to.
LAUNCHER="$STEAMVR/bin/linux64/vrcompositor-launcher"
GETCAP="$(PATH="$PATH:/usr/sbin:/sbin" command -v getcap)" || GETCAP="" # Debian: not in a user's PATH
if [ -n "$GETCAP" ] && [ -f "$LAUNCHER" ]; then
	if "$GETCAP" "$LAUNCHER" 2>/dev/null | grep -qi cap_sys_nice; then
		echo "  [ok] SteamVR may use a high-priority GPU queue (async reprojection)"
	else
		echo "  [??] SteamVR may not use a high-priority GPU queue: no reprojection, so a game's missed frames flicker"
		echo "       (SteamVR's setup step; DriverKit: Compile Driver tab, SteamVR features, GPU queue: High Priority)"
	fi
fi
# WayVR (https://github.com/wayvr-org/wayvr, GPL-3.0): a separate desktop overlay program the user installs; we only
# start it. WAYVR=1 (DriverKit Settings: Start WayVR with SteamVR) runs `wayvr --openvr --wait` as the user, in this
# graphical session, before SteamVR, as WayVR's README asks (started by SteamVR, inside Steam's runtime, its screens
# don't work), and stops it after SteamVR. The Sense controllers' WayVR bindings come with our plugin.
WAYVR="${WAYVR:-0}"
WAYVR_BIN=""
find_wayvr() {
	if command -v wayvr >/dev/null; then
		command -v wayvr
		return
	fi
	local f
	for f in "$HOME"/Applications/*.AppImage "$HOME"/AppImages/*.AppImage "$HOME"/.local/bin/*.AppImage; do
		case "${f##*/}" in [Ww]ay[Vv][Rr]*) [ -x "$f" ] && { echo "$f"; return; } ;; esac
	done
}
# WayVR's own single-instance pid file ($XDG_RUNTIME_DIR/wayvr.pid): the pid when that WayVR still runs.
wayvr_running_pid() {
	local f="${XDG_RUNTIME_DIR:-/tmp}/wayvr.pid" p
	[ -r "$f" ] || return 1
	p=$(tr -dc 0-9 <"$f")
	[ -n "$p" ] && kill -0 "$p" 2>/dev/null && echo "$p"
}
WAYVR_BIN=$(find_wayvr)
if [ "$WAYVR" = 1 ]; then
	if [ -z "$WAYVR_BIN" ]; then
		echo "  [!!] WayVR (desktop in VR) is on but not installed: Arch: the AUR package wayvr; others: the AppImage from"
		echo "       https://github.com/wayvr-org/wayvr/releases in ~/Applications. SteamVR starts without it."
		WAYVR=0
	else
		echo "  [ok] WayVR: $WAYVR_BIN"
		# Its mouse and keyboard go through /dev/uinput; without access it runs, but clicks and typing do nothing.
		if [ -w /dev/uinput ]; then
			echo "  [ok] WayVR may send mouse and keyboard input (/dev/uinput)"
		else
			echo "  [??] WayVR can't send mouse or keyboard input: no write access to /dev/uinput (WayVR asks for the"
			echo "       input group: sudo usermod -aG input $USER, then log out and in)"
		fi
		if [ -n "${WAYLAND_DISPLAY:-}" ]; then
			# Wayland: screens come through the desktop's screen-cast portal and PipeWire (WayVR picks its own method).
			if command -v busctl >/dev/null; then
				if v=$(busctl --user get-property org.freedesktop.portal.Desktop /org/freedesktop/portal/desktop \
					org.freedesktop.portal.ScreenCast version 2>/dev/null); then
					echo "  [ok] screen-cast portal (version ${v#u }): WayVR asks which screens to show the first time"
				else
					echo "  [??] no screen-cast portal answers (xdg-desktop-portal and your desktop's portal backend):"
					echo "       WayVR can't show your screens"
				fi
			fi
			if [ -S "${XDG_RUNTIME_DIR:-/run/user/$(id -u)}/pipewire-0" ]; then
				echo "  [ok] PipeWire running"
			else
				echo "  [??] PipeWire isn't running: WayVR can't show your screens"
			fi
		elif [ -n "${DISPLAY:-}" ]; then
			echo "  [ok] X11 desktop ($DISPLAY): WayVR's X11 capture (slower, no HiDPI scaling; restart it after display changes)"
		else
			echo "  [??] no Wayland or X11 desktop in this environment: WayVR can't show your screens"
		fi
		if p=$(wayvr_running_pid); then
			echo "  [ok] WayVR already running (pid $p): left as it is, not started again or stopped"
		fi
	fi
elif [ -n "$WAYVR_BIN" ]; then
	echo "  [--] WayVR installed ($WAYVR_BIN); DriverKit Settings: Start WayVR with SteamVR to start it with each session"
fi
echo
echo "== Registering our plugin (Sony's driver disabled for this session)"
trap 'restore_config; controllers_off; declare -F wayvr_stop >/dev/null && wayvr_stop' EXIT
trap 'echo; echo "Interrupted, stopping SteamVR..."; bash "$HERE/tools/stop-steamvr.sh"' INT TERM

openvr_paths start --plugin "$PLUGIN" --steamvr "$STEAMVR" --state "$SESSION" || exit 1

mkdir -p "$LOGDIR"

# SteamVR blocks drivers after a crash ("safe mode"), e.g. after Sony's driver times out. A blocked monado driver
# is silently skipped, so clear that flag for it (SteamVR is closed at this point, so the edit sticks).
VRSETTINGS="$STEAM_CONFIG/steamvr.vrsettings"
if [ -f "$VRSETTINGS" ]; then
	cp -f "$VRSETTINGS" "$LOGDIR/steamvr.vrsettings.backup-$STAMP"
	python3 -I - "$VRSETTINGS" "$DRIVER" <<'EOF'
import json, sys
path = sys.argv[1]
with open(path) as f:
    cfg = json.load(f)
drv = cfg.setdefault(sys.argv[2], {})
if drv.get("blocked_by_safe_mode"):
    print("  unblocked " + sys.argv[2] + " (was blocked by a previous SteamVR safe mode event)")
drv["blocked_by_safe_mode"] = False
drv["enable"] = True
# Refresh rate: SteamVR picks the headset's display mode from its own setting (Video > Refresh Rate,
# steamvr.preferredRefreshRate), not from the driver's rate (PSVR2_REFRESH_HZ). If the two differ, the panel runs at one
# rate while frames are paced and poses predicted for the other: judder. So SteamVR's setting follows ours (REFRESH).
import os
hz = os.environ.get("PSVR2_REFRESH_HZ") or ("119.88" if os.environ.get("REFRESH", "90") == "120" else "89.91")
try:
    hz = float(hz)
except ValueError:
    hz = 89.91
sv = cfg.setdefault("steamvr", {})
old = sv.get("preferredRefreshRate")
sv["preferredRefreshRate"] = hz
if old is None or abs(float(old) - hz) > 0.01:
    print("  SteamVR refresh setting: %s -> %.2f Hz (matches the headset)" % ("unset" if old is None else "%.2f" % float(old), hz))
# Render size: SteamVR gives games the driver's size (SCALE) times its own resolution, which by default it picks by the
# graphics card's speed. At 100%, set by hand, games get the size picked in DriverKit. What was set for single games stays.
if sv.get("supersampleManualOverride") is not True or abs(float(sv.get("supersampleScale", 1.0)) - 1.0) > 0.001:
    print("  SteamVR resolution setting: %s -> 100%% (games get DriverKit's render size)" % (
        "%d%%" % round(float(sv.get("supersampleScale", 1.0)) * 100) if sv.get("supersampleManualOverride") else "automatic"))
    sv["supersampleManualOverride"] = True
    sv["supersampleScale"] = 1.0
# Async reprojection: SteamVR's own default on NVIDIA under Linux is off ("Async: Automatically disabled as default
# based on the detected Vulkan environment" in vrcompositor.txt, RTX 5080). With ASYNC=1 (OVRN_ASYNC=1) the driver asks
# SteamVR for it itself (IVRSettings, ovrn_provider.cpp applyCompositorDefaults) and takes it out again at shutdown.
import os
print("  async reprojection: " + ("asked for by the driver (ASYNC=1)" if os.environ.get("ASYNC", "0") == "1"
                                  else "SteamVR's own setting (ASYNC=0, the default)"))
with open(path, "w") as f:
    json.dump(cfg, f, indent=3)
EOF
fi

# Sense controller render models: link Sony's from the PlayStation VR2 App install into our plugin's resources
# (linked, not copied or committed, they're Sony's files). Without them, SteamVR's Oculus Touch models stand in.
SONY_MODELS="$STEAM_ROOT/steamapps/common/PlayStation VR2 App/SteamVR_Plug-In/resources/rendermodels"
[ -d "$SONY_MODELS" ] || SONY_MODELS="$HOME/.steam/steam/steamapps/common/PlayStation VR2 App/SteamVR_Plug-In/resources/rendermodels"
if [ -d "$SONY_MODELS/playstation_vr2_sense_left" ] && [ -d "$SONY_MODELS/playstation_vr2_sense_right" ]; then
	mkdir -p "$PLUGIN/resources/rendermodels"
	for side in left right; do
		# A compiled install has its own copy (build-driver.sh): keep it.
		[ -d "$PLUGIN/resources/rendermodels/playstation_vr2_sense_$side" ] && [ ! -L "$PLUGIN/resources/rendermodels/playstation_vr2_sense_$side" ] && continue
		ln -sfn "$SONY_MODELS/playstation_vr2_sense_$side" "$PLUGIN/resources/rendermodels/playstation_vr2_sense_$side"
	done
	export OVRD_PSSENSE_RENDER_MODELS=1
	echo "  linked PS VR2 Sense render models from the PlayStation VR2 App"
fi
# Sony's PS VR2 icons (status icons, binding screen pictures), linked the same way.
SONY_ICONS="$(dirname "$SONY_MODELS")/icons"
if [ -f "$SONY_ICONS/playstation_vr2_sense_left.svg" ]; then
	mkdir -p "$PLUGIN/resources/icons"
	if [ ! -d "$PLUGIN/resources/icons/playstation_vr2" ] || [ -L "$PLUGIN/resources/icons/playstation_vr2" ]; then
		ln -sfn "$SONY_ICONS" "$PLUGIN/resources/icons/playstation_vr2"
	fi
	# The driver then gives SteamVR the PS VR2 headset and Sense controller status icons (ovrn_backend_monado.cpp);
	# without it SteamVR shows generic devices.
	export OVRD_PSVR2_SONY_ICONS=1
	echo "  linked PS VR2 icons from the PlayStation VR2 App"
fi

# Room calibration (see ROOM.md): the driver keeps SteamVR's universe 3 for an unanchored session (a 2 m square around
# where you started) and switches to universe 2, your saved room, after a floor capture (left controller on the floor,
# crouch next to it, hold Create 2.5 s). Draw the room in SteamVR's Room Setup once you're in universe 2.
#   ROOM_SETUP=1   open SteamVR's Room Setup as soon as SteamVR is up (tools/vrlaunch, through SteamVR). Before you
#                  accept the traced room, do our floor capture if the room isn't anchored yet (left controller on its
#                  floor mark, crouch, hold Create until the short buzz): it ties the room to that spot so it comes
#                  back in place after a restart (SteamVR's own floor step only sets the floor height). No temporary
#                  square in the session universe meanwhile.
#   ROOM_FORGET=1  delete the saved room anchor before starting (to set the room up again)
#   OVRD_ROOM=0    the previous behaviour: a fixed 2 m play area handed to SteamVR, nothing saved
#   PLAY_AREA=<m>  side of the square play area the driver gives SteamVR (default 2). The saved room gets
#                  it too, so SteamVR's Room Setup isn't needed (a room drawn there is kept).
#   SCALE=<%>      per-eye render size as a percentage of the panel's eye size (default 140 = 2800x2856 as Monado renders for OpenXR; 100 = the panel's 2000x2040; 170 = Sony's 3400x3468)
[ -n "${PLAY_AREA:-}" ] && export OVRD_PLAY_AREA_SIZE="$PLAY_AREA" && echo "  PLAY_AREA=$PLAY_AREA m"
[ -n "${SCALE:-}" ] && export XRT_COMPOSITOR_SCALE_PERCENTAGE="$SCALE" && echo "  SCALE=$SCALE%: per-eye render size"
#   SONY_PROPS=<groups>  report Sony's display properties: "all", or a comma list of throttle, framerate,
#                  syslayer, texindex, supersample, dsc, edid, display, mask (default: none)
[ -n "${SONY_PROPS:-}" ] && export OVRN_SONY_PROPS="$SONY_PROPS" && echo "  SONY_PROPS=$SONY_PROPS: Sony's display properties reported"
if [ "${ROOM_SETUP:-0}" = 1 ]; then
	export OVRD_PLAY_AREA_SIZE=0
	echo "  ROOM_SETUP=1: Room Setup opens once SteamVR is up"
fi
if [ "${ROOM_FORGET:-0}" = 1 ]; then
	rm -f "$HOME/.config/monado/ovrd_room.json" && echo "  ROOM_FORGET=1: deleted the saved room anchor"
fi
# RECORD_SLAM=1: record every raw SLAM record from the headset (for finding its tracking-lost state)
if [ "${RECORD_SLAM:-0}" = 1 ]; then
	export PSVR2_RECORD_SLAM_RAW="$LOGDIR/slamraw-$STAMP.pv2c"
	echo "  RECORD_SLAM=1: raw SLAM records to $PSVR2_RECORD_SLAM_RAW"
fi
# COLOR_CORRECTION=1..100: the PS VR2 colour correction at that strength (percent; sRGB to the panel's wide-gamut
# primaries from its EDID). Off when unset.
if [ -n "${COLOR_CORRECTION:-}" ]; then
	export PSVR2_COLOR_CORRECTION="$COLOR_CORRECTION"
	echo "  COLOR_CORRECTION=$COLOR_CORRECTION: colour correction at ${COLOR_CORRECTION}%"
fi
# RECORD_RELOC=1: turn the headset's RelocPre (room relocalisation) output on, as Sony's driver does, and record it
if [ "${RECORD_RELOC:-0}" = 1 ]; then
	export PSVR2_RECORD_RELOC="$LOGDIR/reloc-$STAMP.pv2c"
	# The head poses (30/s) go with it: relocalisation is checked against them offline.
	export OVRN_PLAYSPACE_TRACE=1
	echo "  RECORD_RELOC=1: RelocPre transfers to $PSVR2_RECORD_RELOC, head poses in the SteamVR log"
fi
# RECORD_ROOM=1: one minute of what the head position's room check works from (pictures, tracking state, motion sensors)
if [ "${RECORD_ROOM:-0}" = 1 ]; then
	export PSVR2_RECORD_ROOM="$LOGDIR/room-$STAMP.pv2r"
	echo "  RECORD_ROOM=1: one minute of the room pictures, tracking state and motion sensors to $PSVR2_RECORD_ROOM (about 130 MB)"
fi
# REFRESH=90 (default) or REFRESH=120: the PS VR2 panel's refresh rate (PSVR2_REFRESH_HZ 89.91 / 119.88). SteamVR and
# Monado direct both pick the display mode to match. XRT_COMPOSITOR_DESIRED_MODE=<index> still forces a mode in Monado.
case "${REFRESH:-90}" in
90) export PSVR2_REFRESH_HZ="${PSVR2_REFRESH_HZ:-89.91}" ;;
120) export PSVR2_REFRESH_HZ="${PSVR2_REFRESH_HZ:-119.88}" ;;
*) echo "  [!!] REFRESH=${REFRESH} not supported (90 or 120), using 90"; export PSVR2_REFRESH_HZ=89.91 ;;
esac
echo "  refresh: ${PSVR2_REFRESH_HZ} Hz (REFRESH=90|120)"
# BASALT=1: Basalt visual-inertial tracking as the referee of the headset's own position (PSVR2_BASALT, see
# psvr2_basalt.h): catches the headset's position jumps in fast turns. Turns on camera mode 0x10 and accelerometer
# fusion. Needs the local Basalt build (../basalt-install, or BASALT_LIB=/path/libbasalt.so).
if [ "${BASALT:-0}" = 1 ]; then
	export PSVR2_BASALT=1
	export VIT_SYSTEM_LIBRARY_PATH="${BASALT_LIB:-$HERE/../basalt-install/lib/libbasalt.so}"
	if [ -f "$VIT_SYSTEM_LIBRARY_PATH" ]; then
		echo "  BASALT=1: Basalt referee on ($VIT_SYSTEM_LIBRARY_PATH)"
	else
		echo "  [!!] BASALT=1 but $VIT_SYSTEM_LIBRARY_PATH is missing: the driver will run without the referee"
	fi
fi
# HAND_TRACKING=1: optical hand tracking from the bottom cameras (Mercury). Hands appear as Index-style controllers
# with skeletons when the Sense controllers are off (turn them off first); pinch = trigger. Right hand only so far.
if [ "${HAND_TRACKING:-0}" = 1 ]; then
	export PSVR2_HAND_TRACKING=1
	echo "  HAND_TRACKING=1: bottom camera hand tracking on (Sense controllers off to use hands)"
fi
# MediaPipe hands (default when hand_landmarks_detector.onnx, gesture_embedder.onnx and canned_gesture_classifier.onnx
# are in ~/.local/share/monado/hand-tracking-models): Mercury reads the fingers with Google's MediaPipe hand landmark
# model and the gestures come from MediaPipe's measurements (pinch = trigger, Closed_Fist = grip; dashboard: open palm
# toward the face, then a fist). MEDIAPIPE_HANDS=0: Mercury's own model and joint gestures, as before.
# GESTURE_DEBUG=1 logs every gesture change with its reason.
if [ "${MEDIAPIPE_HANDS:-1}" = 0 ]; then
	export MERCURY_MEDIAPIPE=0 MERCURY_MEDIAPIPE_GESTURES=0
	echo "  MEDIAPIPE_HANDS=0: Mercury's own finger model and joint gestures"
fi
[ "${GESTURE_DEBUG:-0}" = 1 ] && export OVRN_GESTURE_DEBUG=1
# RECORD_CAMERA=1: record the bottom camera pair continuously (30/s, ~30 MB/s) for the offline hand tracking prototype
# (hands/hand_replay). RECORD_CAMERA_HZ changes the rate.
if [ "${RECORD_CAMERA:-0}" = 1 ]; then
	# PSVR2_RECORD_CAMERA already set: write there (a caller that picked the file, e.g. hands/record_session.py).
	export PSVR2_RECORD_CAMERA="${PSVR2_RECORD_CAMERA:-$LOGDIR/camera-$STAMP.pv2c}"
	export PSVR2_RECORD_CAMERA_HZ="${RECORD_CAMERA_HZ:-30}"
	echo "  RECORD_CAMERA=1: camera transfers to $PSVR2_RECORD_CAMERA at up to ${PSVR2_RECORD_CAMERA_HZ}/s"
fi
# RECORD_HANDS=1 (with HAND_TRACKING=1): record every picture of all four cameras with its time and where the head was, and what
# hand tracking made of it, to try hand tracking changes on later. From when the headset is on and hands are tracked (controllers
# off), for RECORD_HANDS_SECONDS (150). About 6 GB a minute, in logs/. The pictures show the room: they stay on this PC.
if [ "${RECORD_HANDS:-0}" = 1 ]; then
	hands_s="${RECORD_HANDS_SECONDS:-150}"
	hands_need=$((hands_s / 10 + 5)) # GB, with some to spare
	hands_free=$(df -BG --output=avail "$LOGDIR" | tail -1 | tr -dc 0-9)
	if [ "${hands_free:-0}" -lt "$hands_need" ]; then
		echo "RECORD_HANDS=1 needs $hands_need GB in $LOGDIR for $hands_s s, there are ${hands_free:-0}: nothing started (RECORD_HANDS_SECONDS=60 needs 11)"
		exit 1
	fi
	export PSVR2_RECORD_CAMERA="$LOGDIR/hands-$STAMP.pv2c" PSVR2_RECORD_CAMERA_HZ=0 PSVR2_RECORD_CAMERA_SECONDS="$hands_s"
	export PSVR2_RECORD_HT_FRAMES="$LOGDIR/hands-$STAMP.frames.csv"
	echo "  RECORD_HANDS=1: all four cameras for $hands_s s from when the headset is on and hands are tracked, to $PSVR2_RECORD_CAMERA"
fi
# RECORD_IMAGES=1: save a pair of bottom camera images every 2 s (to judge a room relocalizer, ~1 MB each).
if [ "${RECORD_IMAGES:-0}" = 1 ]; then
	export PSVR2_RECORD_IMAGES="$LOGDIR/images-$STAMP"
	mkdir -p "$PSVR2_RECORD_IMAGES"
	echo "  RECORD_IMAGES=1: camera images to $PSVR2_RECORD_IMAGES"
fi

# Inside Steam's container (the normal way, what Steam games need) when the plugin carries its libraries; otherwise,
# or with HOST_STEAMVR=1, on the host as before.
# Default: on the host (2026-11-19: inside the container SteamVR started slowly, didn't find the headset and reported
# "Shared IPC Compositor Init Failed"). IN_CONTAINER=1 tries the container start with the build-steamvr plugin.
if [ "${IN_CONTAINER:-0}" = 1 ] && [ "${HOST_STEAMVR:-0}" != 1 ] && [ -f "$PLUGIN/bin/linux64/libceres.so.4" ]; then
	IN_CONTAINER=1
	unset VALVE_SKIP_RUNTIME_SAFETY
	echo "  SteamVR inside Steam's runtime container (Steam games can connect); plugin $PLUGIN"
else
	IN_CONTAINER=0
	export VALVE_SKIP_RUNTIME_SAFETY=1
	echo "  SteamVR on the host (IN_CONTAINER=1: inside Steam's container, experimental)"
fi
# Log level, the same default as launch-openxr.sh (info). LOG_LEVEL=debug: the full debug logs (controller tracking,
# sensor fusion with a solver report per solve: ~12000 reports / 900k lines a minute in vrserver, 2026-11-18 audit).
LOG_LEVEL="${LOG_LEVEL:-info}"
export XRT_LOG="$LOG_LEVEL"
export PSVR2_LOG="$LOG_LEVEL"
export PSSENSE_LOG="$LOG_LEVEL"
export CONSTELLATION_TRACKER_LOG="$LOG_LEVEL"
echo "  log level: $LOG_LEVEL (LOG_LEVEL=debug for the full debug logs)"
# RECORD_DATASET=1 ./launch-steamvr.sh: record the constellation tracker's input (blobs, camera poses, IMU) for
# offline replay of tracker changes (large files).
if [ "${RECORD_DATASET:-0}" = "1" ]; then
	export CONSTELLATION_TRACKER_DATA_RECORDER_OUTPUT="$LOGDIR/dataset-$(date +%Y%m%d-%H%M%S)"
	echo "Recording the tracker dataset to $CONSTELLATION_TRACKER_DATA_RECORDER_OUTPUT"
fi
export T_LED_SYNC_REFINEMENT_LOG="$LOG_LEVEL"
export T_CONSTELLATION_SENSOR_FUSION_LOG=${FUSION_LOG:-$LOG_LEVEL}
# Head pose: record raw IMU/SLAM for offline replay, and allow A/B against the old behaviour with
# POSE_FILTER=0 ./script.sh
export PSVR2_POSE_FILTER="${POSE_FILTER:-1}"
# TRACKING=0: no measurement at all, to rule it out: no headset/controller recordings, no direct-mode or compositor
# frame logs, no SteamVR-side tools, and the game starts without the frame-timing layer.
if [ "${TRACKING:-0}" = 1 ]; then
	export PSVR2_RECORD_FILE="$LOGDIR/record-$(date +%Y%m%d-%H%M%S)-filter${PSVR2_POSE_FILTER}.csv"
	# The Sense controllers' IMU (gyro, accelerometer, orientation), one CSV per controller, for offline analysis.
	export PSSENSE_RECORD_FILE="$LOGDIR/sense-$STAMP"
else
	unset PSVR2_RECORD_FILE PSSENSE_RECORD_FILE
	# A replay of the tracker's dataset needs the controllers' motion sensors too.
	if [ "${RECORD_DATASET:-0}" = 1 ]; then
		export PSSENSE_RECORD_FILE="${CONSTELLATION_TRACKER_DATA_RECORDER_OUTPUT/dataset-/sense-}"
	fi
	echo "  TRACKING=0: all recordings and frame logs off"
	# POSELOG=1 (below) needs the headset's own recording (raw gyro), and only that one.
	if [ "${POSELOG:-0}" = 1 ]; then
		export PSVR2_RECORD_FILE="$LOGDIR/record-$(date +%Y%m%d-%H%M%S)-filter${PSVR2_POSE_FILTER}.csv"
		echo "  POSELOG=1: headset recording to $PSVR2_RECORD_FILE"
	fi
fi
# JITTER_CHECK=1: record what tells tracking jitter from compositor judder, and analyse it when SteamVR exits:
#   - SteamVR's own head pose 1000 times a second (tools/vrframetiming, steamvr-vrposes-<stamp>.csv)
#   - SteamVR's per-frame timing and the pose the game rendered each frame with (tools/vrframetiming, 30 s summaries)
#   - analysis/steamvr_timeline.py on both: jitter per 30 s, each event labelled tracking / frame timing / prediction
# SLAM corrections are brought in at a smoothly ramped rate that the reported velocity includes (driver default,
# PSVR2_SMOOTH_CORRECTION_MS=30): offline the velocity matched the pose's motion 4-5x better and SteamVR's prediction
# landed closer, with the pose itself no jerkier. SMOOTH_CORRECTION=0 turns it off (the earlier blend).
if [ "${SMOOTH_CORRECTION:-1}" = 0 ]; then
	export PSVR2_SMOOTH_CORRECTION_MS=0
	echo "  SMOOTH_CORRECTION=0: earlier correction blend (velocity without the correction's motion)"
fi
# LINUX_FIXES=0: turn off the VK_LAYER_BNUUY_steamvr_linux_fixes Vulkan layer (installed with Ignition, implicit, so it
# loads into vrcompositor in every session). Since a SteamVR update it only half-applies: it switches the compositor's
# present mode to FIFO_LATEST_READY but can't find WaitForPendingPresent to patch ("WaitForPendingPresent target
# function not resolved" in Steam/logs/vrcompositor-linux.txt, every session since 2026-11-04).
# Off by default (LINUX_FIXES=1 turns it on): on SteamVR 2.19.3 its WaitForPendingPresent patch
# finds nothing, but it still replaces vrcompositor's GPU event queries using struct offsets from an older SteamVR
# build (vrcompositor_patches.cpp), and the user saw clearly more judder with it (2026-11-18 17:44 vs 17:46).
if [ "${LINUX_FIXES:-1}" = 0 ]; then
	export DISABLE_STEAMVR_LINUX_FIXES=1
	echo "  LINUX_FIXES=0: SteamVR Linux fixes layer off (compositor runs SteamVR's own present path)"
fi
# Tracking (off by default, TRACKING=1 turns it on): SteamVR's per-frame timing with the pose the game rendered each frame
# with, and SteamVR's own head pose 1000 times a second (tools/vrframetiming: steamvr-frames-<stamp>.csv,
# steamvr-vrposes-<stamp>.csv). JITTER_CHECK=1 adds SteamVR's pose prediction probe and per-thread CPU sampling.
if [ "${TRACKING:-0}" = 1 ] || [ "${JITTER_CHECK:-0}" = 1 ]; then
	FRAMES_CSV="$LOGDIR/steamvr-frames-$STAMP.csv"
	if [ -x "$HERE/tools/vrframetiming" ]; then
		echo "  tracking: frame timing to $FRAMES_CSV"
	else
		echo "  [!!] tracking: tools/vrframetiming isn't built (see its Build: line)"
	fi
fi

# WayVR supervision: started once SteamVR's compositor runs (wayvr_start below), restarted after 5, 15 and 60 s if it
# dies while SteamVR runs (then left off, with the reason in its log), stopped after SteamVR exits. Not before SteamVR,
# as WayVR's README puts it for its own --wait: with --openvr it connects at once, and OpenVR then starts SteamVR as
# WayVR's child (2026-11-23 22:23: connected 1.5 s after starting, SteamVR's log in WayVR's output). What WayVR's
# README warns against is SteamVR starting WayVR (inside Steam's runtime); here this script starts it, outside it.
# The AppImage variables of DriverKit's own AppImage are taken out: WayVR reads APPIMAGE as its own path.
WAYVR_SUP_PID=""
WAYVR_STOP_FLAG=""
wayvr_supervise() {
	local delays=(5 15 60) n=0 pid rc
	while :; do
		env -u APPIMAGE -u APPDIR -u ARGV0 -u OWD -u PSVR2_DRIVERKIT_FROM_APPIMAGE \
			"$WAYVR_BIN" --openvr --wait --log-to "$WAYVR_LOG" >>"$WAYVR_LOG.out" 2>&1 &
		pid=$!
		echo "$pid" >"$WAYVR_STOP_FLAG.pid"
		wait "$pid"
		rc=$?
		[ -e "$WAYVR_STOP_FLAG" ] && return 0
		if ! pgrep -x vrserver >/dev/null; then
			echo "  WayVR exited (code $rc) as SteamVR ended"
			return 0
		fi
		if [ "$n" -ge ${#delays[@]} ]; then
			echo "  [!!] WayVR stopped (code $rc) for the 4th time; not restarted. Its log: $WAYVR_LOG"
			return 1
		fi
		echo "  [??] WayVR stopped unexpectedly (code $rc); restarting in ${delays[$n]} s (log: $WAYVR_LOG)"
		sleep "${delays[$n]}"
		[ -e "$WAYVR_STOP_FLAG" ] && return 0
		n=$((n + 1))
	done
}
wayvr_stop() {
	[ -n "$WAYVR_SUP_PID" ] || return 0
	: >"$WAYVR_STOP_FLAG"
	local pid i
	pid=$(cat "$WAYVR_STOP_FLAG.pid" 2>/dev/null)
	if [ -n "$pid" ] && kill -0 "$pid" 2>/dev/null; then
		kill -TERM "$pid" 2>/dev/null
		for i in $(seq 1 50); do kill -0 "$pid" 2>/dev/null || break; sleep 0.1; done
		if kill -0 "$pid" 2>/dev/null; then
			kill -KILL "$pid" 2>/dev/null
			echo "  WayVR didn't stop within 5 s; killed"
		else
			echo "  WayVR stopped"
		fi
	fi
	kill "$WAYVR_SUP_PID" 2>/dev/null
	wait "$WAYVR_SUP_PID" 2>/dev/null
	rm -f "$WAYVR_STOP_FLAG" "$WAYVR_STOP_FLAG.pid"
	WAYVR_SUP_PID=""
}
# Once SteamVR runs: wait (up to 60 s) for its compositor, then start WayVR, so it finds SteamVR instead of starting it.
wayvr_start() {
	[ "$WAYVR" = 1 ] || return 0
	if wayvr_running_pid >/dev/null; then
		return 0
	fi
	local i
	for i in $(seq 1 60); do
		pgrep -x vrcompositor >/dev/null && break
		pgrep -x vrserver >/dev/null || return 0
		sleep 1
	done
	if ! pgrep -x vrcompositor >/dev/null; then
		echo "  [??] SteamVR's compositor didn't start within 60 s: WayVR not started"
		return 0
	fi
	WAYVR_LOG="$LOGDIR/wayvr-$STAMP.log"
	WAYVR_STOP_FLAG="$LOGDIR/.wayvr-stop-$STAMP"
	rm -f "$WAYVR_STOP_FLAG"
	wayvr_supervise &
	WAYVR_SUP_PID=$!
	echo "  WayVR started (log: $WAYVR_LOG). Close SteamVR's dashboard (PS button), then press Options (right controller)"
}

# Whether the driver will track hands, decided as it does: the environment (DriverKit's toggle), else the settings file.
hand_tracking_on() {
	case "${PSVR2_HAND_TRACKING:-}" in
	"") grep -qx 'HAND_TRACKING=1' "${XDG_CONFIG_HOME:-$HOME/.config}/PSVR2-DriverKit/settings.conf" 2>/dev/null ;;
	1 | [yYtT]*) return 0 ;;
	*) return 1 ;;
	esac
}

# "Sense controllers as a gamepad for flat games": the driver then needs the hand renderer to know where the laser points.
theater_gamepad_on() {
	case "${OVRN_THEATER_GAMEPAD:-}" in
	"") grep -qx 'THEATER_GAMEPAD=1' "${XDG_CONFIG_HOME:-$HOME/.config}/PSVR2-DriverKit/settings.conf" 2>/dev/null ;;
	0) return 1 ;;
	*) return 0 ;;
	esac
}

# SteamVR's Qt (5.5) was built for OpenSSL 1.0. Started on the host it loads the system's OpenSSL 3 or 4 instead, and
# where /etc/ssl/certs has no hash links (xxxxxxxx.0) it then reads every certificate and crashes: vrmonitor dies a
# second after the start and takes SteamVR with it (probably GitHub issue 4, 2026-11-29). Prints the library path for
# SteamVR: the current one, then a folder with only OpenSSL 1.0, linked from Steam's own LegacySteamRuntime (the whole
# runtime would replace other libraries too). Fails when that isn't there; SteamVR then starts as before.
openssl10_library_path() {
	local dir="${XDG_RUNTIME_DIR:-$LOGDIR}/psvr2-driverkit-openssl1.0" common libs
	for common in "${STEAMVR%/*}" "$STEAM_ROOT/steamapps/common"; do
		libs="$common/LegacySteamRuntime/steam-runtime/lib/x86_64-linux-gnu"
		[ -f "$libs/libssl.so.1.0.0" ] && [ -f "$libs/libcrypto.so.1.0.0" ] || continue
		mkdir -p "$dir" && ln -sfn "$libs/libssl.so.1.0.0" "$libs/libcrypto.so.1.0.0" "$dir/" || return 1
		echo "${LD_LIBRARY_PATH:+$LD_LIBRARY_PATH:}$dir"
		return 0
	done
	return 1
}

echo
echo "== Starting SteamVR (close SteamVR or press Ctrl+C here when done)"
echo "   Hold both Sense controllers in front of the headset after it shows up."
# SteamVR's window needs Qt's xcb, the only platform its own Qt comes with: a desktop that asks every Qt program for
# another one (CachyOS's niri: wayland) would keep it from starting (GitHub issue 5). For SteamVR only.
STEAMVR_ENV=(env)
case "${QT_QPA_PLATFORM:-}" in
"" | xcb | xcb:*) ;;
*)
	STEAMVR_ENV=(env -u QT_QPA_PLATFORM)
	echo "  QT_QPA_PLATFORM=$QT_QPA_PLATFORM: not for SteamVR, its window only works with xcb"
	[ -n "${DISPLAY:-}" ] || echo "  [??] no X11 display (DISPLAY): SteamVR's window needs one (XWayland; on niri: xwayland-satellite)"
	;;
esac

# How SteamVR starts. Normally through Steam (steam://rungameid/250820), exactly as SteamVR's own button does: inside
# Steam's runtime, which SteamVR's desktop view needs (2026-12-09: started directly, outside it, Steam never started
# the desktop stream and the mouse stopped; started from Steam, both worked). Steam's start doesn't carry this
# script's environment, so the driver's settings go in DriverKit's kept settings file (driver-settings.env next to
# settings.conf), which the driver reads at start (ovrn_settings.hpp apply_kept_settings). It is kept, so starting
# SteamVR from Steam alone gets the same settings.
# Recordings and debug logs are per session (file names with this start's time, debug levels), so they never go in
# the kept file: with any of them on, SteamVR is started directly as before, with this environment. STEAMVR_DIRECT=1
# starts directly too.
direct_reasons=""
for v in RECORD_SLAM RECORD_RELOC RECORD_ROOM RECORD_CAMERA RECORD_HANDS RECORD_IMAGES RECORD_DATASET TRACKING POSELOG JITTER_CHECK GESTURE_DEBUG ROOM_SETUP STEAMVR_DIRECT; do
	[ "${!v:-0}" = 1 ] && direct_reasons="$direct_reasons $v=1"
done
[ "$LOG_LEVEL" != info ] && direct_reasons="$direct_reasons LOG_LEVEL=$LOG_LEVEL"
[ -n "${FUSION_LOG:-}" ] && direct_reasons="$direct_reasons FUSION_LOG=$FUSION_LOG"

# The kept settings: this start's driver settings (the variables the driver and Monado read), without the per-session
# ones and without what the driver reads from settings.conf itself (so a setting changed in DriverKit and SteamVR then
# started from Steam alone isn't overridden by an older value here). Not rewritten for Room Setup starts (their play
# area of 0 is for that session only).
write_kept_settings() {
	local dir="${XDG_CONFIG_HOME:-$HOME/.config}/PSVR2-DriverKit" file
	file="$dir/driver-settings.env"
	mkdir -p "$dir" || return 1
	{
		echo "# Written by DriverKit's SteamVR start (launch-steamvr.sh) $(date '+%Y-%m-%d %H:%M:%S'); the SteamVR driver"
		echo "# reads it at every start, from Steam too. Recordings and debug logs are never in it."
		env | LC_ALL=C sort | grep -E '^(PSVR2_|PSSENSE_|OVRN_|OVRD_|XRT_|OXR_|T_CONSTELLATION_|T_LED_|CONSTELLATION_|MERCURY_|VIT_|RECOLOR_)[A-Z0-9_]*=' |
			grep -vE '^[A-Z0-9_]*(RECORD|RECORDER)[A-Z0-9_]*=|^OVRN_(PLAYSPACE_TRACE|GESTURE_DEBUG|BACKEND)=' |
			grep -vE '^[A-Z0-9_]*_LOG=([^i]|i[^n]|in[^f]|inf[^o]|info.)' |
			grep -vE '^(OVRN_CAMERA_MODE|OVRN_CAMERA|OVRN_DIRECT_MODE|OVRN_THEATER_FULL_RATE|OVRN_THEATER_GAMEPAD|PSVR2_HAND_TRACKING|PSVR2_HAND_RATE|PSVR2_HAND_CAMERAS|OVRN_LEGACY_CONTROLLER|OVRN_CAMERA_HALF|RECOLOR_CAMERA|T_CONSTELLATION_HEAD_CALIB_RECALIBRATE|T_CONSTELLATION_JOINT|T_CONSTELLATION_FOUR_LIGHT_RELOCK|T_CONSTELLATION_FIT_BY_ANGLE|T_CONSTELLATION_FAR_FEW_LIGHT|T_LED_SYNC_STAY_LIT|PSSENSE_HIDDEN_HAND|PSSENSE_STICK_[A-Z_]*|PSVR2_DRIVER_LOG_DIR)='
		# The driver's own log file goes here (ovrn_driver_log.hpp): Steam's start doesn't pass this script's output on.
		echo "PSVR2_DRIVER_LOG_DIR=$LOGDIR"
	} >"$file.tmp" && mv -f "$file.tmp" "$file" && echo "  driver settings kept in $file (used by starts from Steam too)"
}
if [ "${ROOM_SETUP:-0}" != 1 ]; then
	write_kept_settings || echo "  [??] couldn't write DriverKit's kept driver settings; a start from Steam uses settings.conf only"
fi

# Runs a command outside this script's environment (which has DriverKit's and this start's variables, e.g.
# VALVE_SKIP_RUNTIME_SAFETY, that must not reach Steam or the SteamVR it starts): as a transient unit of the user's
# systemd (its environment, with the desktop's display variables taken along), else with only the desktop's
# variables. Detached: a Steam started this way outlives this script.
run_clean() {
	local keep=(HOME USER LOGNAME PATH LANG LC_ALL DISPLAY WAYLAND_DISPLAY XAUTHORITY XDG_RUNTIME_DIR XDG_SESSION_TYPE
		XDG_CURRENT_DESKTOP XDG_SESSION_DESKTOP XDG_DATA_DIRS XDG_CONFIG_HOME XDG_DATA_HOME DBUS_SESSION_BUS_ADDRESS)
	local v args=()
	local state
	state="$(systemctl --user is-system-running 2>/dev/null)"
	if command -v systemd-run >/dev/null && { [ "$state" = running ] || [ "$state" = degraded ]; }; then
		for v in "${keep[@]}"; do [ -n "${!v:-}" ] && args+=(-E "$v"); done
		systemd-run --user --quiet --collect "${args[@]}" -- "$@" >>"$LOG" 2>&1 </dev/null && return 0
	fi
	args=()
	for v in "${keep[@]}"; do [ -n "${!v:-}" ] && args+=("$v=${!v}"); done
	env -i "${args[@]}" setsid -f "$@" >>"$LOG" 2>&1 </dev/null
}
# The options in the desktop's menu entry for Steam (steam.desktop in the user's, else the system's applications;
# its Exec line without the program and the %U-style fields), one per line: the player's own, such as -pipewire.
steam_desktop_flags() {
	local d f="" IFS=:
	for d in "${XDG_DATA_HOME:-$HOME/.local/share}" ${XDG_DATA_DIRS:-/usr/local/share:/usr/share}; do
		[ -f "$d/applications/steam.desktop" ] && f="$d/applications/steam.desktop" && break
	done
	[ -n "$f" ] || return 0
	sed -n '/^\[Desktop Entry\]/,/^\[/{s/^Exec=//p}' "$f" | head -1 | tr ' ' '\n' | tail -n +2 | grep -v '^%' | grep -v '^$'
}
# Steam's start of SteamVR: Steam given the link (steam://rungameid/250820). A Steam that isn't running is started
# with it in one go, in the background (-silent: tray only, no window), with the options of its menu entry and
# -pipewire (Steam's desktop capture, which SteamVR's desktop view shows; 2026-12-09: without it "Desktop capture
# unavailable, try running Steam with -pipewire"); Steam starts SteamVR as soon as it's up.
start_through_steam() {
	local url="steam://rungameid/250820" steam_cmd=() flags=() f
	if command -v steam >/dev/null; then
		steam_cmd=(steam)
	elif [ -x "$STEAM_ROOT/steam.sh" ]; then
		steam_cmd=("$STEAM_ROOT/steam.sh")
	fi
	if pgrep -x steam >/dev/null; then
		if [ ${#steam_cmd[@]} -gt 0 ]; then
			run_clean "${steam_cmd[@]}" "$url"
		elif command -v xdg-open >/dev/null; then
			run_clean xdg-open "$url"
		else
			return 1
		fi
		return
	fi
	[ ${#steam_cmd[@]} -gt 0 ] || return 1
	while IFS= read -r f; do flags+=("$f"); done < <(steam_desktop_flags)
	for f in -pipewire -silent; do
		[[ " ${flags[*]} " == *" $f "* ]] || flags+=("$f")
	done
	echo "  starting Steam in the background (${flags[*]}) with SteamVR"
	run_clean "${steam_cmd[@]}" "${flags[@]}" "$url"
}
START_WAIT=60
# Started directly (below), SteamVR's output is this script's, saved as $LOG: no second copy from the driver.
[ "$IN_CONTAINER" = 1 ] || [ -n "$direct_reasons" ] && export PSVR2_DRIVER_LOG_DIR=""
if [ "$IN_CONTAINER" = 1 ]; then
	"${STEAMVR_ENV[@]}" "$STEAMVR/bin/vrstartup.sh" >"$LOG" 2>&1 &
elif [ -z "$direct_reasons" ] && pgrep -x steam >/dev/null && start_through_steam; then
	echo "  SteamVR started through Steam (inside Steam's runtime, as SteamVR's own button does)"
elif [ -z "$direct_reasons" ] && ! pgrep -x steam >/dev/null && start_through_steam; then
	START_WAIT=180 # Steam's own start first (it may update itself)
	echo "  SteamVR started through Steam (up to 3 minutes while Steam starts)"
else
	if [ -n "$direct_reasons" ]; then
		echo "  SteamVR started directly (not through Steam) for this session's recordings/debug logs:$direct_reasons"
		echo "  (SteamVR's desktop view needs a start through Steam: turn those off for it)"
	else
		echo "  [??] Steam couldn't be reached (no steam command or Steam script): SteamVR started directly;"
		echo "       SteamVR's desktop view may not work this way"
	fi
	if STEAMVR_LIBS=$(openssl10_library_path); then
		echo "  OpenSSL 1.0 for SteamVR's window: from Steam's LegacySteamRuntime"
		LD_LIBRARY_PATH="$STEAMVR_LIBS" "${STEAMVR_ENV[@]}" "$STEAMVR/bin/vrstartup.sh" --valve-skip-runtime-safety >"$LOG" 2>&1 &
	else
		echo "  [??] OpenSSL 1.0 not set up (Steam's LegacySteamRuntime): on some distros SteamVR can crash at the start"
		"${STEAMVR_ENV[@]}" "$STEAMVR/bin/vrstartup.sh" --valve-skip-runtime-safety >"$LOG" 2>&1 &
	fi
fi

# Wait for vrserver to appear, then for it to exit.
for _ in $(seq 1 "$START_WAIT"); do
	pgrep -x vrserver >/dev/null && break
	sleep 1
done
if ! pgrep -x vrserver >/dev/null; then
	echo "  vrserver never started; see $LOG and $STEAM_LOGS/vrstartup.txt"
else
	echo "  vrserver running (pid $(pgrep -x vrserver | head -1))"
	wayvr_start
	# 3D hands in SteamVR's dashboard (psvr2-hand-view, next to the plugin's build), whenever hand tracking or the gamepad for
	# flat games is on (it tells the driver where the laser points). It waits
	# for the driver's hands, so it can't start SteamVR, and ends with it. Settings: hand-view.conf in DriverKit's config.
	HAND_VIEW_PID=""
	# HAND_VIEW=veil, shadow, glass, skin, natural, clay, shell or ink: with that profile, unless hand-view.conf picks one (PROFILE=); 0: none.
	case "${HAND_VIEW:-$( { hand_tracking_on || theater_gamepad_on; } && echo 1 || echo 0)}" in
	1) HAND_VIEW_PROFILE=veil ;;
	veil | shadow | glass | skin | natural | clay | shell | ink) HAND_VIEW_PROFILE="$HAND_VIEW" ;;
	0) HAND_VIEW_PROFILE="" ;;
	*)
		HAND_VIEW_PROFILE=""
		echo "  [??] HAND_VIEW=$HAND_VIEW: not 1, veil, shadow, glass, skin, natural, clay, shell or ink; no 3D hands"
		;;
	esac
	if [ -n "$HAND_VIEW_PROFILE" ]; then
		HAND_VIEW_BIN="$BUILD/src/xrt/targets/steamvr_hand_view/psvr2-hand-view"
		if [ -x "$HAND_VIEW_BIN" ]; then
			"$HAND_VIEW_BIN" --profile "$HAND_VIEW_PROFILE" >"$LOGDIR/hand-view-$STAMP.log" 2>&1 &
			HAND_VIEW_PID=$!
			echo "  3D hands, profile $HAND_VIEW_PROFILE (log: $LOGDIR/hand-view-$STAMP.log)"
		else
			echo "  [??] no 3D hands: $HAND_VIEW_BIN isn't built (an older driver build?)"
		fi
	fi
	FT_PID=""
	if [ -n "${FRAMES_CSV:-}" ] && [ -x "$HERE/tools/vrframetiming" ]; then
		"$HERE/tools/vrframetiming" 36000 "$FRAMES_CSV" "$LOGDIR/steamvr-vrposes-$STAMP.csv" \
			2>"$LOGDIR/steamvr-frames-$STAMP-summary.txt" &
		FT_PID=$!
	fi
	# POSELOG=1: what SteamVR hands a game as the head pose, once per refresh (tools/vrposelog, the tool behind the
	# 2026-11-16 comparison with Sony's driver; analysis/jitter/logjitter.py), with the headset's own recording.
	POSELOG_PID=""
	if [ "${POSELOG:-0}" = 1 ] && [ -x "$HERE/tools/vrposelog" ]; then
		# From SteamVR's start on: it only connects to a running SteamVR, and ends with 1 while there is none.
		(
			for _ in $(seq 120); do
				"$HERE/tools/vrposelog" 36000 "$LOGDIR/vrposelog-$STAMP.csv" 2>"$LOGDIR/vrposelog-$STAMP.txt"
				[ $? -eq 1 ] || break
				sleep 0.5
			done
		) &
		POSELOG_PID=$!
		echo "  POSELOG=1: SteamVR's head pose per refresh to $LOGDIR/vrposelog-$STAMP.csv"
	fi
	# GESTURE_PROMPTS=1: spoken gesture prompts (tools/gesture_prompts.py, espeak-ng through the default audio output) with
	# their times, to label a hand tracking recording (RECORD_CAMERA=1) for the offline gesture analysis.
	PROMPTS_PID=""
	if [ "${GESTURE_PROMPTS:-0}" = 1 ] && [ -f "$HERE/tools/gesture_prompts.py" ]; then
		( sleep 20; python3 -I "$HERE/tools/gesture_prompts.py" "$LOGDIR/gesture-labels-$STAMP.csv" ) &
		PROMPTS_PID=$!
		echo "  GESTURE_PROMPTS=1: spoken prompts start 20 s after SteamVR; labels to $LOGDIR/gesture-labels-$STAMP.csv"
	fi
	# HANDLOG=1: what SteamVR hands an app for the headset and the tracked bare hands, once per refresh (tools/vrhandlog),
	# to measure hand jumps in the room against head motion.
	HANDLOG_PID=""
	if [ "${HANDLOG:-0}" = 1 ] && [ -x "$HERE/tools/vrhandlog" ]; then
		( sleep 10; "$HERE/tools/vrhandlog" 36000 "$LOGDIR/vrhandlog-$STAMP.csv" 2>"$LOGDIR/vrhandlog-$STAMP.txt" ) &
		HANDLOG_PID=$!
		echo "  HANDLOG=1: headset and hand poses per refresh to $LOGDIR/vrhandlog-$STAMP.csv"
	fi
	PROBE_PID=""
	if [ "${JITTER_CHECK:-0}" = 1 ] && [ -x "$HERE/tools/vrposeprobe" ]; then
		# SteamVR's own pose prediction at fixed times, independent of any app (analysis/steamvr_probe.py).
		"$HERE/tools/vrposeprobe" 36000 "$LOGDIR/steamvr-probe-$STAMP.csv" 2>/dev/null &
		PROBE_PID=$!
	fi
	CPU_PID=""
	if [ "${JITTER_CHECK:-0}" = 1 ]; then
		# Per-thread CPU use and CPU wait of the game, vrserver (our driver), vrcompositor.
		python3 -I "$HERE/tools/cpusample.py" "$LOGDIR/steamvr-cpu-$STAMP.csv" ${GAME_PROCESS:-wwhd} vrserver vrcompositor \
			2>"$LOGDIR/steamvr-cpu-$STAMP-summary.txt" &
		CPU_PID=$!
	fi
	# GAME=/path/to/openxr-app: start it once the compositor is up, with the OpenXR frame-timing layer
	# (tools/xr_layer frame timing log: each frame's predicted display time and period as SteamVR's OpenXR runtime gives them).
	GAME_PID=""
	if [ -n "${GAME:-}" ]; then
		for _ in $(seq 1 60); do pgrep -x vrcompositor >/dev/null && break; sleep 1; done
		sleep 5
		echo "  starting $GAME with the frame-timing layer (log: $LOGDIR/steamvr-$STAMP-game.txt)"
		# The game's frame-timing layer (call times and poses of each game frame, written by the game's process): with
		# TRACKING=1, and with FRAME_LOG=1 for analysis/sync_check.py. It was on in the smooth OpenXR sessions.
		if [ "${TRACKING:-0}" = 1 ] || [ "${FRAME_LOG:-0}" = 1 ]; then
			"$HERE/tools/xr_layer/run-with-frame-log.sh" "$GAME" >"$LOGDIR/steamvr-$STAMP-game.txt" 2>&1 &
		else
			"$GAME" >"$LOGDIR/steamvr-$STAMP-game.txt" 2>&1 &
		fi
		GAME_PID=$!
	fi
	# ROOM_SETUP=1: open Room Setup once the compositor is up and the devices have settled (2026-11-19: it waited for
	# the floor capture first, but the capture can be done inside Room Setup, before accepting).
	ROOM_SETUP_PID=""
	if [ "${ROOM_SETUP:-0}" = 1 ]; then
		if [ -x "$HERE/tools/vrlaunch" ]; then
			(
				from=$(stat -c %s "$STEAM_LOGS/vrserver.txt" 2>/dev/null || echo 0)
				for _ in $(seq 1 60); do pgrep -x vrcompositor >/dev/null && break; sleep 1; done
				sleep 5
				pgrep -x vrserver >/dev/null || exit 0
				echo "  ROOM_SETUP=1: opening Room Setup"
				"$HERE/tools/vrlaunch" openvr.tool.steamvr_room_setup 2>&1 | grep -v -i breakpad | sed 's/^/  /'
				if ! tail -c +$((from + 1)) "$STEAM_LOGS/vrserver.txt" 2>/dev/null | grep -q "(the saved room)"; then
					echo "  ROOM_SETUP=1: the room isn't anchored yet: before accepting, put the left controller on its"
					echo "               floor mark, crouch next to it and hold Create until the short buzz"
				fi
			) &
			ROOM_SETUP_PID=$!
		else
			echo "  ROOM_SETUP=1: tools/vrlaunch isn't built (see its Build: line); open Room Setup from SteamVR"
		fi
	fi
	while pgrep -x vrserver >/dev/null; do sleep 2; done
	[ -n "$ROOM_SETUP_PID" ] && kill "$ROOM_SETUP_PID" 2>/dev/null
	echo "  SteamVR exited."
	wayvr_stop
	if [ -n "$GAME_PID" ]; then
		wait "$GAME_PID" 2>/dev/null
		echo; echo "== The game's OpenXR frame timing on SteamVR"
		sed -n '/^[0-9]* frames over/,$p' "$LOGDIR/steamvr-$STAMP-game.txt"
	fi
	[ -n "${POSELOG_PID:-}" ] && pkill -x vrposelog 2>/dev/null
	[ -n "${HANDLOG_PID:-}" ] && pkill -x vrhandlog 2>/dev/null
	[ -n "${PROMPTS_PID:-}" ] && pkill -f gesture_prompts.py 2>/dev/null
	for pid in $HAND_VIEW_PID $FT_PID $CPU_PID $PROBE_PID ${POSELOG_PID:-} ${HANDLOG_PID:-}; do
		kill -INT "$pid" 2>/dev/null
		wait "$pid" 2>/dev/null
	done
fi

echo
echo "== Collecting logs"
for f in vrserver.txt vrstartup.txt vrmonitor.txt vrcompositor.txt; do
	[ -f "$STEAM_LOGS/$f" ] && cp -f "$STEAM_LOGS/$f" "$LOGDIR/steamvr-$STAMP-$f"
done
# Each program's own SteamVR log of this session (a game that doesn't reach SteamVR says why there: OpenVR's is
# vrclient_*, OpenXR's xrclient_*), SteamVR's windows left out; and what games get, as it is now.
find "$STEAM_LOGS" -maxdepth 1 \( -name 'vrclient_*.txt' -o -name 'xrclient_*.txt' \) ! -name '*webhelper*' -newermt "@$SESSION_T0" -size -20M 2>/dev/null |
	while IFS= read -r f; do cp -f "$f" "$LOGDIR/steamvr-$STAMP-${f##*/}"; done
echo "  what games got this session:"
openvr_paths check --steamvr "$STEAMVR"
# Started through Steam, Monado's output went to Steam, and the driver wrote it to its own file instead
# (driver-<time>.log in $LOGDIR, ovrn_driver_log.hpp): the newest one of this session becomes the session log.
if [ ! -s "$LOG" ]; then
	DRIVER_LOG=$(find "$LOGDIR" -maxdepth 1 -name 'driver-*.log' -newermt "@$SESSION_T0" -printf '%T@ %p\n' 2>/dev/null | sort -n | tail -1 | cut -d' ' -f2-)
	if [ -n "$DRIVER_LOG" ] && [ -s "$DRIVER_LOG" ]; then
		mv -f "$DRIVER_LOG" "$LOG" && echo "  driver log of this session: $LOG"
	fi
fi
# Monado's output can land in either the launcher log or vrserver.txt, summarize both together.
cat "$LOG" "$LOGDIR/steamvr-$STAMP-vrserver.txt" 2>/dev/null >"$LOGDIR/steamvr-$STAMP-combined.log"
echo "  logs in $LOGDIR/steamvr-$STAMP-*"
# The same in one file, to send along with a report.
(cd "$LOGDIR" && find . -maxdepth 1 \( -name "steamvr-$STAMP*.txt" -o -name "steamvr-$STAMP.log" -o -name 'launcher-steamvr-*.log' -newermt "@$((SESSION_T0 - 60))" \) -print0 |
	tar czf "report-$STAMP.tar.gz" --null -T -) && echo "  all in one file: $LOGDIR/report-$STAMP.tar.gz"
echo

"$HERE/summarize.sh" "$LOGDIR/steamvr-$STAMP-combined.log"

# The poses SteamVR itself reports (tools/vrframetiming), the driver's own pose log having gone with the old plugin.
POSES="$LOGDIR/steamvr-vrposes-$STAMP.csv"
if [ "${JITTER_CHECK:-0}" = 1 ] && [ -s "$POSES" ] && [ -s "${FRAMES_CSV:-}" ]; then
	echo
	echo "== Jitter check (tracking vs frame timing vs prediction)"
	cat "$LOGDIR/steamvr-frames-$STAMP-summary.txt" 2>/dev/null
	echo; echo "CPU per thread:"; cat "$LOGDIR/steamvr-cpu-$STAMP-summary.txt" 2>/dev/null
	python3 -I "$HERE/analysis/steamvr_timeline.py" "$POSES" "$FRAMES_CSV" | tee "$LOGDIR/steamvr-jitter-$STAMP.txt"
	echo; echo "== Frames drawn one refresh early or late (the pose each frame was drawn with)"
	python3 -I "$HERE/analysis/steamvr_frame_shift.py" "$POSES" "$FRAMES_CSV" | tee -a "$LOGDIR/steamvr-jitter-$STAMP.txt"
	if [ -s "$LOGDIR/steamvr-probe-$STAMP.csv" ]; then
		echo; echo "== SteamVR's own pose prediction (vrserver, no app involved)"
		python3 -I "$HERE/analysis/steamvr_probe.py" "$POSES" "$LOGDIR/steamvr-probe-$STAMP.csv" | tee -a "$LOGDIR/steamvr-jitter-$STAMP.txt"
	fi
fi
