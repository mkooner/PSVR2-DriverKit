# The DriverKit app on Windows (Phase 11)

The app is `launcher-gui/`. On Linux nothing about it changes; everything here is behind `cfg(windows)`, in
`launcher-gui/src/win/`, or in `windows/`.

Status words: **works** (done, tested without a headset), **SteamVR** (done or prepared in the app, works once our SteamVR
plugin runs on Windows), **driver** (the app does its part, the driver's part is Linux only so far), **none** (nothing like it
on Windows; the user decides).

## 1. Interface: what the app expects from the scripts

For the scripts' branch (`windows-port/app-scripts`). Started as
`powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass -File <script> <arguments>`, without a window, stdin
closed, stdout and stderr together in the log named here. A script that can't do its job says why in its last line
starting with `ERROR` or `  [!!]` and exits with something other than 0.

### Where

The **kit** is `<install folder>\kit` (`PSVR2_KIT` in `driver.env`, "Launch scripts and logs" in Settings). `package.ps1`
fills it; the paths in it are Linux's:

| In the kit | From the repository |
|---|---|
| `launch-steamvr.ps1`, `launch-openxr.ps1`, `run-test.ps1`, `summarize.ps1` | `windows\` |
| `tools\stop-steamvr.ps1` | `windows\stop-steamvr.ps1` |
| `tools\openvr_paths.py`, `tools\cpusample.py`, `tools\gesture_prompts.py` | `tools\` |
| `tools\vrlaunch.exe` and the other OpenVR tools | built from `tools\*.cpp` |
| `analysis\steamvr_frame_shift.py`, `steamvr_probe.py`, `steamvr_timeline.py` | `analysis\` |
| `logs\` | made by the app and the scripts |

`package.ps1` takes what is there and lists what is missing, so scripts can arrive one by one.

### What the app starts

| Script | When | Arguments | Environment, on top of the app's | Output | The app relies on |
|---|---|---|---|---|---|
| `kit\launch-steamvr.ps1` | Start SteamVR | none | every SteamVR line of section 3 as `KEY=value`; `MONADO_BUILD`; `STEAM_ROOT` and `STEAMVR_DIR` if set in Settings | `kit\logs\launcher-steamvr-<yyyyMMdd-HHmmss>.log` | it runs as long as SteamVR does, then takes the registration back, summarizes and exits |
| the same | Set Custom Play Area (legacy), SteamVR closed | none | also `ROOM_SETUP=1` | the same | Room Setup opens once SteamVR is up |
| `kit\tools\stop-steamvr.ps1` | Stop SteamVR | none | none (`STOP_WAIT`, `TERM_WAIT` are for a terminal) | not kept | exit 0: SteamVR is closed; 1: it couldn't be |
| `kit\tools\vrlaunch.exe` | Set Custom Play Area (legacy), SteamVR running | `openvr.tool.steamvr_room_setup` | none | not kept | |

**One difference from Linux:** there the app stops SteamVR with Ctrl+C's signal to `launch-steamvr.sh`, which stops SteamVR
and cleans up. A script without a window can't be sent that on Windows. So Stop SteamVR always runs `stop-steamvr.ps1`, and
`launch-steamvr.ps1` has to notice by itself that SteamVR has ended (however that happened) and then do its cleaning up.

Not started by the app, for a terminal only: `launch-openxr.ps1`, `run-test.ps1`, `summarize.ps1`, `launch-steamvr.ps1
-Restore`. The app starts and stops monado-service, its OpenXR apps and the eye calibration itself. `install-deps.sh`,
`install-recolor.sh` and `build-driver.sh` get no counterpart in the app: the Driver tab does what applies (section 4).

### Files both sides use

All in `%LOCALAPPDATA%\PSVR2-DriverKit\` unless a path is given. Text, UTF-8 without BOM; read both `\n` and `\r\n`.

| File | Written by | Read by | Contents |
|---|---|---|---|
| `settings.json` | app | app | the app's own settings; scripts leave it alone |
| `settings.conf` | app, on every save | SteamVR plugin, `launch-steamvr.ps1` | `KEY=value`: `HAND_TRACKING`, `LEGACY_CONTROLLER`, `CAMERA_HALF`, `CAMERA`, `DIRECT_MODE`, `CAMERA_RECALIBRATE`, `RECOLOR`, `THEATER_GAMEPAD` (0 or 1, except the second and fourth) |
| `driver-settings.env` | `launch-steamvr.ps1` before each start (as `write_kept_settings` in the .sh); the app changes only `PSVR2_REFRESH_HZ` and `XRT_COMPOSITOR_SCALE_PERCENTAGE` in it | SteamVR plugin | `KEY=value` |
| `driver.env` | app, on install | scripts, app | `KEY="value"`, below |
| `steamvr.vrsettings.before-psvr2` | app | app | backup for Undo |
| `<kit>\logs\` | both | user, `summarize.ps1` | names as on Linux: `launcher-steamvr-*`, `steamvr-*`, `monado-*` |
| `%LOCALAPPDATA%\monado\app_render_sizes.json` | app | monado-service | `docs/per-app-render-size.md` |
| `%LOCALAPPDATA%\monado\psvr2-eye-calibration.txt` | eye calibration | driver | |
| `%LOCALAPPDATA%\monado\hand-tracking-models\` | app | driver | the models |
| `%LOCALAPPDATA%\openvr\openvrpaths.vrpath` | SteamVR; app (Register), `openvr_paths.py` | all | `$VR_PATHREG_OVERRIDE` goes before it |

`driver.env` on Windows:

| Key | Value | Linux |
|---|---|---|
| `PSVR2_DRIVERKIT_HOME` | the install folder | same |
| `MONADO_BUILD` | the install folder: `bin\monado-service.exe` and `openxr_monado.json` are in it | the build folder |
| `PSVR2_PLUGIN` | `<install folder>\steamvr-monado-psvr2`, only if it is there | same meaning |
| `PSVR2_KIT` | `<install folder>\kit` | same |
| `SOURCE_COMMIT`, `SOURCE_DATE`, `SOURCE_REF` | of the build in the package; `SOURCE_REF` is `v<version>` | same |
| `HAND_TRACKING_BUILT` | `1` | same |
| `RECOLOR_BUILT` | `0` | same |
| `DRIVERKIT_VERSION` | the package's version | Windows only |

`MONADO_SOURCE` isn't written: there is no source in a package. Values have single backslashes: they aren't escaped, so a
script must not hand the file to something that reads backslashes as escapes.
