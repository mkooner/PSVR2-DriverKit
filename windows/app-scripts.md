# The app's scripts on Windows (Phase 11)

PowerShell 5.1 versions of the Linux scripts the DriverKit app uses, directly or through another script. The Linux scripts
are unchanged; these are separate files. What the app expects of them: `driverkit-app.md`.

**Nothing here has run with the real SteamVR, Steam or headset yet.** The tests (`tests\test-app-scripts.ps1`) use stand-ins
for all three. What only the real ones can show is listed under "To check with SteamVR".

## The scripts

| Linux | Windows | In the kit | State |
|---|---|---|---|
| `launch-steamvr.sh` | `launch-steamvr.ps1` | `launch-steamvr.ps1` | written and tested with stand-ins; needs the SteamVR plugin to be of use |
| `tools/stop-steamvr.sh` | `stop-steamvr.ps1` | `tools\stop-steamvr.ps1` | tested with stand-ins |
| `tools/openvr_paths.py` | `openvr_paths.ps1` | `tools\openvr_paths.ps1` | tested; no Python needed. The .py stays Linux's: it looks for `~/.config` and `vrstartup.sh` |
| `launch-openxr.sh` | `launch-openxr.ps1` | `launch-openxr.ps1` | tested with stand-ins |
| `run-test.sh` | `run-test.ps1` | `run-test.ps1` | tested with stand-ins |
| `summarize.sh` | `summarize.ps1` | `summarize.ps1` | works; the same lines as the .sh on the same log |
| `launch-dev.sh` | `launch-dev.ps1` | not needed (developers) | tested with stand-ins; `--record` is `-Record`, `--record-camera` is `-RecordCamera` |
| `install-recolor.sh` | `install-recolor.ps1` | not needed yet | tested with made-up packages; the real downloads weren't tried. Nothing uses them: the recolor program isn't available on Windows yet |
| `tools/cpusample.py` | `cpusample.ps1` | `tools\cpusample.ps1` | works, with less detail (see "Decisions") |
| `tools/gesture_prompts.py` | `gesture_prompts_windows.py` | `tools\`, with `tools\gesture_prompts.py` | works: the same prompts with Windows' voice; needs Python. Speaking aloud wasn't tried |
| `tools/xr_layer/run-with-frame-log.sh` | `run-with-frame-log.ps1` | `tools\` | on branch `windows-port/compare-tools`; `launch-steamvr.ps1` uses it when it is there |
| `analysis/steamvr_*.py`, `sync_check.py`, `xr_frame_log.py`, `jitter/logjitter.py` | the same files | `analysis\` | work unchanged; need Python with numpy |
| `hands/record_session.py` | none | | doesn't exist on Linux either: only planned (`docs/superpowers/plans/2026-12-21-...`) |
| `tools/vr*.cpp` | built by `build-tools.ps1` | `tools\*.exe` | on branch `windows-port/compare-tools`. `vrlaunch` (Room Setup) isn't in its list yet |

Needed next to them, also in the kit's `tools\`: `driverkit-common.ps1`, `send-console.ps1`.
`build-driver.sh`, `install-deps.sh` and the AppImage have no version here: Windows users get ready-made binaries.

Exit codes are Linux's. Two are new: `launch-steamvr.ps1 -Restore` gives 3 while SteamVR runs (Linux: 0), and
`openvr_paths.ps1 end` the same. `launch-steamvr.ps1` gives 1 if SteamVR's configuration couldn't be put back.

## Our driver and Sony's

Only one program can use the headset, and SteamVR loads every driver that is registered and switched on. SteamVR has a
switch for each: `"driver_playstation_vr2": {"enable": false}` in `steamvr.vrsettings`, the one under Settings > Startup /
Shutdown > Manage Add-Ons. A driver that is off isn't loaded at all (vrserver.exe has the message "Not loading driver %s
because it is disabled in settings").

What `launch-steamvr.ps1` does, through `openvr_paths.ps1`:

1. Refuses while SteamVR runs: SteamVR writes its settings when it closes.
2. Writes `openvrpaths.vrpath.psvr2-driverkit-session` first: both files as they were, and each value it will change.
3. Puts our driver first on SteamVR's list. The others stay registered but are switched off, as Linux takes them off the
   list. Refresh rate and resolution are set for our driver.
4. When SteamVR has ended: a file nobody else touched goes back byte for byte. Otherwise only our values are taken back; what
   the player, SteamVR or another program changed stays. A "blocked by safe mode" that SteamVR put on Sony's driver after a
   crash in our session is taken back too, as Sony's driver wasn't running.

If the script is killed, a hidden PowerShell that waits for that does step 4 once SteamVR has ended. If the PC goes off, the
next start does it, or `launch-steamvr.ps1 -Restore`. **Until then Sony's driver is off**, and can be switched on in SteamVR
under Manage Add-Ons.

Other ways, not used:

| Way | For | Against |
|---|---|---|
| Take Sony's off the list (as Linux) | one file instead of two | after a power cut Sony's is gone from SteamVR altogether, and can't be switched on there |
| Both registered for good, the player switches in Manage Add-Ons | nothing to put back | easy to have both on, and then neither works reliably |
| SteamVR's `forcedDriver` | one setting | Sony's driver would still be loaded and could open the headset |
| SteamVR's `vrpathreg.exe adddriver` | SteamVR's own tool | can't put a list back exactly, and it has a link in it that tells SteamVR about new drivers, which may start it. The scripts only use its `finddriver`, to check that it finds our driver |

On Linux SteamVR's refresh rate and resolution stay as DriverKit set them. Here they go back, so Sony's driver has the player's own.

## Settings

"Script" is what these scripts do with it (tested). "Driver": **now** = read by the Windows driver in OpenXR mode today;
**plugin** = the code is shared, works once the SteamVR plugin runs; **not yet** = the Windows driver can't, and the script says so.

| Setting | Script | Driver |
|---|---|---|
| `REFRESH`, `PSVR2_REFRESH_HZ`, `SCALE`, `XRT_COMPOSITOR_SCALE_PERCENTAGE` | passed on; SteamVR's own setting follows | now; plugin for SteamVR |
| `PLAY_AREA`, `ROOM_SETUP`, `ROOM_FORGET`, `OVRD_ROOM` | done; the room is `%LOCALAPPDATA%\monado\ovrd_room.json` | plugin |
| `HAND_TRACKING`, `PSVR2_HAND_TRACKING`, `MEDIAPIPE_HANDS`, `GESTURE_DEBUG` | passed on | now; plugin for SteamVR |
| `HAND_VIEW` | starts `psvr2-hand-view.exe` | plugin |
| `OVRN_LEGACY_CONTROLLER`, `OVRN_CAMERA_MODE`, `OVRN_CAMERA_HALF`, `SONY_PROPS`, `COLOR_CORRECTION` | passed on | plugin |
| `T_CONSTELLATION_HEAD_CALIB_RECALIBRATE`, other `T_*`, `PSVR2_*`, `PSSENSE_*` | passed on | now; plugin for SteamVR |
| `POSE_FILTER`, `SMOOTH_CORRECTION` | done | now; plugin for SteamVR |
| `RECORD_SLAM`, `RECORD_RELOC`, `RECORD_CAMERA`(`_HZ`), `RECORD_HANDS`(`_SECONDS`), `RECORD_IMAGES`, `RECORD_DATASET`, `TRACKING` | file names as on Linux; SteamVR is started directly | plugin |
| `LOG_LEVEL`, `FUSION_LOG` | done | plugin |
| `POSELOG`, `HANDLOG`, `JITTER_CHECK`, `GAME`, `GAME_PROCESS`, `FRAME_LOG`, `GESTURE_PROMPTS`(`_SET`) | done; a tool that isn't in the kit is named | plugin |
| `CONTROLLERS_OFF` | disconnects the Sense controllers through Windows' Bluetooth | not tried on real controllers |
| Sony's controller models and icons | linked (junctions) from the PlayStation VR2 App | plugin |
| `STOP_WAIT`, `TERM_WAIT`, `STEAMVR_DIR`, `STEAM_ROOT`, `MONADO_BUILD`, `VR_PATHREG_OVERRIDE`, `STEAMVR_DIRECT` | as on Linux | |
| `OVRN_THEATER_GAMEPAD` | passed on, said to be missing | not yet |
| `OVRN_DIRECT_MODE` | the same | not yet |
| `RECOLOR_CAMERA`, `RECOLOR_*` | the same | not yet |
| `BASALT`, `BASALT_LIB` | the same (`psvr2_basalt_none.c`) | not yet |

With SteamVR started through Steam, the driver finds these in `driver-settings.env`, as on Linux. The driver always writes its
own log file (`PSVR2_DRIVER_LOG_DIR`), also when SteamVR is started directly: Windows gives a script none of SteamVR's output.

**Left out on Windows, decided by the user (2026-12-24):** compiling and installing dependencies, udev rules, the GPU queue
(setcap), `LINUX_FIXES`, `ASYNC`, `WAYVR`, Controller Models in WayVR, the Proton VR setup, and Steam's Linux container
(`IN_CONTAINER`, `HOST_STEAMVR`, `STEAMVR_BUILD`). The scripts don't take these.

## Decisions for the user

Also only on Linux, but not decided yet:

| What Linux does | Why Windows has nothing like it | Options |
|---|---|---|
| Sets SteamVR as the user's OpenXR runtime for the session | Windows has one runtime for the whole PC, which only an administrator can change | (a) as now: check and say how to set it in SteamVR; (b) a button in the app that asks for administrator rights |
| `cpusample.py` measures how long threads waited for a CPU | Windows only gives that to an administrator's trace | (a) as now: CPU use, and how often a thread was found waiting; (b) a trace with administrator rights |
| `summarize.sh` counts bluetoothd's write errors | Linux's Bluetooth service | leave out; the driver's own count of failed sends is in the summary |
| Works around SteamVR's Qt: OpenSSL 1.0, `QT_QPA_PLATFORM` | faults of SteamVR for Linux | leave out |
| Starts Steam with its menu entry's options and `-pipewire` | Linux's desktop capture | leave out |
| Offers to stop `ignition_server.exe` | Sony's driver under Wine | leave out; here Sony's app being open is mentioned |
| `BASALT` | the Basalt library isn't built for Windows | (a) keep "not available yet"; (b) leave out; (c) port it |

## To check with SteamVR

With the plugin, in the hardware session. Each can fail in a way the stand-ins can't show.

1. Sony's driver isn't loaded in our session, and works as before afterwards. (`launch-steamvr.ps1` reads this from
   SteamVR's log and warns.)
2. SteamVR's window closes SteamVR properly when asked by `stop-steamvr.ps1`, also minimised and with a game running.
3. A direct start (`vrstartup.exe`) hands the recordings' settings on to the driver.
4. `steam.exe steam://rungameid/250820` starts SteamVR with Steam running and not running.
5. The Sense controllers disconnect at the end.

## Tests

`tests\test-app-scripts.ps1` (about 6 minutes; `-Only <name>` for one): no SteamVR, Steam, headset or driver needed. It copies
the scripts to a folder with spaces in its name, in the kit's and in the repository's layout, and starts them as the app does.
`LOCALAPPDATA` and Steam's folders are redirected, and it checks that this PC's own two files weren't touched. With Git Bash it
compares `summarize.ps1` with `summarize.sh`; with Python and numpy it runs the analyses on made-up recordings.
