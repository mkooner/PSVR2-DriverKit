# The DriverKit app on Windows (Phase 11)

The app is `launcher-gui/`. On Linux nothing about it changes; everything here is behind `cfg(windows)`, in
`launcher-gui/src/win/`, or in `windows/`.

Checked on 2026-12-24 on Windows 11 with Rust 1.99, without a headset: Monado's simulated one, and Khronos' hello_xr.

Windows: only NVIDIA graphics cards are supported for now. The code for AMD and Intel is in, but has never run on such a card;
testers are welcome (`testing-amd-intel.md`). On an NVIDIA card both have shown a game in the headset: SteamVR with our driver, and
our own service (Start Monado OpenXR; since 2026-12-25, section 5, J). What a tester can check: `README.md`.

Status words: **works** (done, tested without a headset), **SteamVR** (done in the app; our SteamVR plugin
runs on Windows, but this hasn't been tried from the app with the real SteamVR yet), **driver** (the app does its part, the
driver's part is Linux only so far), **none** (nothing like it
on Windows; the user decides).

## 1. Interface: what the app expects from the scripts

The scripts themselves are described in `app-scripts.md`. The app starts them as
`powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass -File <script> <arguments>`, without a window, stdin
closed, stdout and stderr together in the log named here. A script that can't do its job says why in its last line
starting with `ERROR` or `  [!!]` and exits with something other than 0.

### Where

**The app uses the driver in the folder it is in itself**, and no other (the user's decision, 2026-12-24): there have to be
`bin\monado-service.exe`, `bin\headset-visibility.exe`, `openxr_monado.json`, `steamvr-monado-psvr2\` (with `driver.vrdrivermanifest` and
`bin\win64\driver_monado_psvr2.dll`) and `kit\`, as `package.ps1` lays them out. So an unpacked zip works without installing,
and an installed copy uses its own files. What `driver.env` or older settings name doesn't count for it, and it doesn't look in a
build's folders. If something isn't there, it says which file, and that the whole package has to be unpacked together. A
`PSVR2-DriverKit.exe` straight from `cargo build` has nothing beside it: put it into an install folder to use it.

The **kit** is `kit\` beside the app; the app's logs are in its `logs\`. (A script that is started in a terminal takes its own
folder for the kit, and the driver from `MONADO_BUILD` or `driver.env`.) `package.ps1` fills it; the paths in it are Linux's:

| In the kit | From the repository |
|---|---|
| `launch-steamvr.ps1`, `launch-openxr.ps1`, `run-test.ps1`, `summarize.ps1` | `windows\` |
| `tools\`: `stop-steamvr.ps1`, `driverkit-common.ps1`, `send-console.ps1`, `openvr_paths.ps1`, `cpusample.ps1`, `gesture_prompts_windows.py` | `windows\` |
| `tools\gesture_prompts.py` | `tools\` |
| `tools\`: `vrlaunch.exe`, `vrframetiming.exe`, `vrposelog.exe`, `vrposeprobe.exe`, `vrhandlog.exe` | built from `tools\*.cpp` by `build-driver.ps1 -SteamVRPlugin`, into `kit\tools` of the install folder. They use the `openvr_api.dll` of the SteamVR that is installed (`tools\vr_windows.hpp`), so none is in the package |
| `analysis\steamvr_frame_shift.py`, `steamvr_probe.py`, `steamvr_timeline.py` | `analysis\` |
| `README.md`, `ROOM.md` | the same |
| `testing-amd-intel.md` | `windows\` |
| `logs\` | made by the app and the scripts |

`package.ps1` makes no package unless all of this is there, the SteamVR plugin, the models and the app too, and names what is
missing (`-Check` only looks; `-ScriptsDir` takes the scripts from another folder than `windows\`).

### What the app starts

| Script | When | Arguments | Environment, on top of the app's | Output | The app relies on |
|---|---|---|---|---|---|
| `kit\launch-steamvr.ps1` | Start SteamVR | none | every SteamVR line of section 3 as `KEY=value`; `MONADO_BUILD`; `STEAM_ROOT` and `STEAMVR_DIR` if set in Settings | `kit\logs\launcher-steamvr-<yyyyMMdd-HHmmss>.log` | it runs as long as SteamVR does, then takes the registration back, summarizes and exits |
| the same | the app's start, and before Uninstall, if a session was cut off: there is an `openvrpaths.vrpath.psvr2-driverkit-session` (or `.copy`), and SteamVR is closed | `-Restore` | none | its last `[!!]` line is shown | exit 0 and the record gone: all is back; 3: SteamVR or another start runs, tried again every 30 s until the app ends; else it couldn't. A damaged record gets the name `<record>.unreadable-<yyyyMMdd-HHmmss>`, later `.dealt-with-...`: while there is an `.unreadable-` one, the app shows the steps by hand at every start, and Uninstall shows them before anything goes |
| the same | Set Custom Play Area (legacy), SteamVR closed | none | also `ROOM_SETUP=1` | the same | Room Setup opens once SteamVR is up |
| `kit\tools\stop-steamvr.ps1` | Stop SteamVR | none | none (`STOP_WAIT`, `TERM_WAIT` are for a terminal) | `kit\logs\launcher-stop-steamvr.log`, only the last time's | it can take 5 minutes: the Launcher tab says meanwhile that it waits, with the last line. Exit 0: this user's SteamVR is closed (if one still runs, the app says that it's another user's); else it isn't, and the last `[!!]` line is shown |
| `kit\tools\vrlaunch.exe` | Set Custom Play Area (legacy), SteamVR running | `openvr.tool.steamvr_room_setup` | none | `kit\logs\launcher-room-setup.log`, only the last time's | it can take 15 s, while SteamVR is busy. Exit 0: SteamVR is opening Room Setup; else it isn't, and all that the program said is shown |

**One difference from Linux:** there the app stops SteamVR with Ctrl+C's signal to `launch-steamvr.sh`, which stops SteamVR
and cleans up. A script without a window can't be sent that on Windows. So Stop SteamVR always runs `stop-steamvr.ps1`, and
`launch-steamvr.ps1` has to notice by itself that SteamVR has ended (however that happened) and then do its cleaning up.

When the app itself writes the headset modes into SteamVR's settings, it first waits until no such record is there, and holds
the scripts' two locks (`openvrpaths.vrpath.psvr2-driverkit-session.running` and `.lock`, `src/win/steamvr.rs`) meanwhile.
Register, Unregister, Turn on PS VR2 features and Undo hold them too; while they can't, they change nothing and say why: SteamVR
runs, or its setup is being put back.

**Register** asks first when another PS VR2 driver is on SteamVR's list: Sony's (PSVR2 Toolkit is in its folder), or another copy
of ours (the user's decision, 2026-12-24). It names each with its folder; "Unregister it and register ours" takes them off the
list and deletes nothing, Cancel changes nothing. With that yes the list is read again, in the same turn as it's written: with a
driver on it that wasn't shown, it asks again. They're known by folder, whatever its spelling, or by the name in
`driver.vrdrivermanifest` (`playstation_vr2`, `monado_psvr2`); other add-ons stay and aren't mentioned. What was taken off is noted for
Uninstall ("Setup and Uninstall" in section 4); Unregister only takes our driver off, every copy of it, known in the same way. It reads the list again afterwards and says so if ours is still on it.
A start of SteamVR by the scripts doesn't undo it: it puts the list back as it was before that start, which is after Register, and
until a cut-off session is put back Register waits. Only with a damaged record (`.unreadable-`) the next start may take our driver off
again, if the copy of the list from before that session hasn't got it (`Repair-Lost` in `openvr_paths.ps1`): so Register refuses
then, and says what to do.

Not started by the app, for a terminal only: `launch-openxr.ps1`, `run-test.ps1`, `summarize.ps1`. The app starts and stops monado-service, its OpenXR apps and the eye calibration itself. `install-deps.sh`,
`install-recolor.sh` and `build-driver.sh` get no counterpart in the app: the Driver tab does what applies (section 4).

### Files both sides use

All in `%LOCALAPPDATA%\PSVR2-DriverKit\` unless a path is given. Text, UTF-8 without BOM; read both `\n` and `\r\n`.

| File | Written by | Read by | Contents |
|---|---|---|---|
| `settings.json` | app | app | the app's own settings; scripts leave it alone |
| `settings.conf` | app, on every save | SteamVR plugin, `launch-steamvr.ps1` | `KEY=value`: `HAND_TRACKING`, `LEGACY_CONTROLLER`, `CAMERA_HALF`, `CAMERA`, `DIRECT_MODE`, `CAMERA_RECALIBRATE`, `RECOLOR`, `THEATER_GAMEPAD` (0 or 1, except the second and fourth), `PSVR2_HAND_RATE` (60 or 30), `PSVR2_HAND_CAMERAS` (4 or 2). Saving keeps a `STEAMVR_INTERNAL=` line written by hand, and no other |
| `driver-settings.env` | `launch-steamvr.ps1` before each start (as `write_kept_settings` in the .sh); the app changes only `PSVR2_REFRESH_HZ` and `XRT_COMPOSITOR_SCALE_PERCENTAGE` in it | SteamVR plugin | `KEY=value` |
| `driver.env` | app, on install | scripts started in a terminal; the app only says on the Driver tab when it names another folder than its own | `KEY="value"`, below |
| `steamvr.vrsettings.before-psvr2` | app | app | backup for Undo |
| `steamvr-before-driverkit.json` | app: Register, and before each change of SteamVR's settings | Uninstall | how SteamVR was before us (section 4) |
| `<kit>\logs\` | both | user, `summarize.ps1` | names as on Linux: `launcher-steamvr-*`, `steamvr-*`, `monado-*`. The app's `report-*.txt` for testers too: Uninstall keeps or removes them with the logs |
| `%LOCALAPPDATA%\monado\app_render_sizes.json` | app | monado-service | `docs/per-app-render-size.md` |
| `%LOCALAPPDATA%\monado\psvr2-eye-calibration.txt` | eye calibration | driver | |
| `%LOCALAPPDATA%\monado\hand-tracking-models\` | app | driver | the models |
| `%LOCALAPPDATA%\openvr\openvrpaths.vrpath` | SteamVR; app (Register), `openvr_paths.ps1` | all | `$VR_PATHREG_OVERRIDE` goes before it |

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

## 2. The app's functions

"Linux" is what the app uses there; "Windows" what it uses instead (`launcher-gui/src/win/`).

| Function | Linux | Windows | Status |
|---|---|---|---|
| Headset present | `/sys/bus/usb/devices` | list of connected USB devices (cfgmgr32), nothing is opened | works |
| Controllers paired, connected | `bluetoothctl`, `/sys/class/bluetooth` | Windows' list of paired Bluetooth devices | works |
| Controllers' battery | hidraw, `/sys/class/hidraw` | HID; the same reports and checks | written; reading a real controller not tried yet |
| SteamVR, monado-service running | `pgrep` | list of processes | works |
| Settings, their folder | `~/.config/PSVR2-DriverKit` | `%LOCALAPPDATA%\PSVR2-DriverKit` | works |
| Start, stop monado-service | process, `SIGINT`; ends with DriverKit when its stdin closes | the same way: its stdin is closed, also by Windows when DriverKit crashes, and at log-off. A service from before 2026-12-25 gets a key press | works with the simulated headset |
| monado-service that can't use the headset | in its log | in its log; the app also says it. Launch app waits for the service's first try, and doesn't start the app if that failed; pressed again it does, as only an app makes the service try again. The warning goes once a try worked. Both are read from the log's INFO lines: with `XRT_LOG` set quieter than `info`, every Launch app waits its full 20 s for nothing (a try that failed is still noticed), and the warning stays | works. With a hidden display it says to press Stop, then Start, which switches the headset over again: the app starts the service only once Windows has the display, so that is a later try after it was hidden again |
| The headset's display on an NVIDIA card | nothing to do | `bin\headset-visibility.exe` shows it to Windows before monado-service starts, and hides it again when that has ended, also after a crash of any of them (`headset.rs`, `headset_visibility.c`). Its log is `headset-<time>.log` beside the service's. It calls functions NVIDIA doesn't document; it's our own clean-room implementation, with values found by testing | After hiding it, the program takes the display as SteamVR does and gives it back, and the app says whether that worked. Showing and hiding worked on a real headset on 2026-12-25, but SteamVR then got no picture until a restart; the output is switched off since, and the check added. Both are tested with stand-ins only |
| Launch, stop an OpenXR app | `XR_RUNTIME_JSON`, `SIGTERM` | the same variable; its window is closed, or Ctrl+Break if it has none | works |
| An app's arguments | split as a shell does | handed over as typed | works |
| Monado as the active OpenXR runtime while it runs | `~/.config/openxr/1/active_runtime.json` | for all users, in the registry, administrators only: shown, not changed | decision A |
| Render size while Monado runs | `monado-ctl` | `bin\monado-ctl.exe`, the same program: games started from then on have the new size | written, not tried yet |
| App Settings: render size of one app | `app_render_sizes.json`, by the file the process runs (`/proc`) | the file is written; the service only looks at the path on Linux (`ipc_server_app_sizes.c`); the pop-up says so | driver |
| App Settings: arguments; dropped files; paste | Wayland code of our own, X11 | the window library does it | works |
| One DriverKit at a time | Unix socket | named pipe, this user only | works |
| Tray icon | StatusNotifierItem | notification area, in the size for its screen's scaling | works |
| Icon | `assets/icon`: simple drawing up to 32 pixels, detailed above | the same pictures (`psvr2-driverkit.ico`, `-tray.ico`; `make-icons.py --check` compares them) in the program, window, taskbar, Alt+Tab, tray, Start menu, Installed apps | works |
| Menu entry | `.desktop` file, by `build-driver.sh` | Start menu entry and a line in Installed apps, for this user, by the Driver tab's install; Uninstall takes them away | tested in stand-ins for both; see section 6 |
| Detect Steam | known folders | registry (read), then the same library list | works |
| Compile Driver tab | `build-driver.sh`, `install-deps.sh`, `install-recolor.sh` | **Driver** tab, section 4 | works |
| Start, stop SteamVR; Room Setup (legacy) | `launch-steamvr.sh`, `stop-steamvr.sh`, `vrlaunch` | the same with `.ps1` (section 1) | SteamVR |
| Set Default, Set Custom Play Area | `chaperone_info.vrchap` | the same file | SteamVR |
| Register, Unregister | `openvrpaths.vrpath`; other PS VR2 drivers are taken off without asking | the same file in `%LOCALAPPDATA%\openvr`; Register asks first (section 1) | SteamVR |
| PS VR2 features, Undo | `steamvr.vrsettings` | the same file | SteamVR |
| Headset modes into SteamVR's settings | `steamvr.vrsettings` | the same; not touched before our plugin is beside the app, as Sony's driver uses that file now | SteamVR |
| Eye calibration | `psvr2-eye-calibration` | the same program, `bin\psvr2-eye-calibration.exe`, built with the SteamVR part. Stopped with Ctrl+Break, which it takes as it does Ctrl+C | SteamVR; not tried with a headset yet |
| `--status`, `--check`, `--screenshot`, `--background` | | the same; the tab is `driver` | works |
| Xrizer | `bin/linux64/vrclient.so`, OpenVR's runtime list | shown as not available yet | decision B |

Left out on Windows, decided by the user on 2026-12-24: everything about compiling, Set XR Hardware Rules (udev), the GPU
queue (`CAP_SYS_NICE`), `LINUX_FIXES`, `ASYNC`, starting WayVR with its bindings and wrist display, Controller Models, the
Proton VR setup.

## 3. Every setting

On Linux they reach the driver as environment variables of what the app starts, and for the SteamVR plugin also through
`settings.conf` and `driver-settings.env`, so that a start from Steam has them. On Windows it's the same, in
`%LOCALAPPDATA%\PSVR2-DriverKit`.

### SteamVR (the plugin runs; not tried from the app yet)

| Setting | Variable from the app | What carries it on | Windows |
|---|---|---|---|
| Refresh rate | `PSVR2_REFRESH_HZ` | `driver-settings.env`; SteamVR's `preferredRefreshRate` | same |
| Render size per eye | `XRT_COMPOSITOR_SCALE_PERCENTAGE` | `driver-settings.env` | same |
| Async reprojection | `ASYNC` | script: `OVRN_ASYNC`, `enableLinuxVulkanAsync` | left out |
| SteamVRLinuxFixes layer | `LINUX_FIXES` | script: `OVRN_LINUX_FIXES` | left out |
| Default play area | `PLAY_AREA` | script: `OVRD_PLAY_AREA_SIZE` | same |
| Legacy games' controllers | `OVRN_LEGACY_CONTROLLER` | plugin; `LEGACY_CONTROLLER` in `settings.conf` | same |
| Gamepad for flat games | `OVRN_THEATER_GAMEPAD` | plugin; `THEATER_GAMEPAD`; also `/dev/shm/psvr2-sense-gamepad` for the udev rule | shown as not available yet; decision C |
| Lighter camera picture | `OVRN_CAMERA_HALF` | plugin; `CAMERA_HALF` | same |
| Headset cameras in SteamVR | `OVRN_CAMERA_MODE` | plugin; `CAMERA` | same |
| Start WayVR | `WAYVR` | script | left out |
| Direct mode | `OVRN_DIRECT_MODE` | plugin; `DIRECT_MODE` | shown as not available yet; decision C |
| Record controller dataset | `RECORD_DATASET` | script: recording variables, into `kit\logs` | same |
| Record headset SLAM | `RECORD_SLAM` | script: `PSVR2_RECORD_SLAM_RAW` | same |
| Record camera images | `RECORD_CAMERA` | script: `PSVR2_RECORD_CAMERA`, `PSVR2_RECORD_CAMERA_HZ` | same |
| Hand tracking | `PSVR2_HAND_TRACKING` | plugin; `HAND_TRACKING` | same |
| Hand tracking: rate, cameras (two dropdowns in its row) | `PSVR2_HAND_RATE`, `PSVR2_HAND_CAMERAS` | plugin (`apply_hand_modes`); the same names in `settings.conf` | same; `launch-steamvr.ps1` leaves both out of `driver-settings.env`, as the `.sh` does |
| Recolor camera | `RECOLOR_CAMERA` | plugin; `RECOLOR`; the `psvr2-recolor` program | shown as not available yet; decision C |
| Recalibrate cameras | `T_CONSTELLATION_HEAD_CALIB_RECALIBRATE` | plugin; `CAMERA_RECALIBRATE` | same |

### OpenXR (monado-service)

"Reaches it" means monado-service gets the variable and the code that reads it is in the Windows build. What it does in the
headset is for the hardware session.

| Setting | Variable | Read by | Windows |
|---|---|---|---|
| Refresh rate | `PSVR2_REFRESH_HZ` | `psvr2.c` | reaches it |
| Render size per eye | `XRT_COMPOSITOR_SCALE_PERCENTAGE` | `comp_settings.c` | reaches it; a running service gets it through `monado-ctl` |
| Start WayVR | `WAYVR` | the app | left out |
| Camera passthrough | `PSVR2_PASSTHROUGH` | `target_builder_psvr2.c` | reaches it; on by default, and works without WayVR: the sky while no game runs, the headset's function button for the room |
| Passthrough sky | `PSVR2_SKYBOX` | `comp_passthrough.c` | reaches it |
| Controller Models | `PSVR2_CONTROLLER_MODELS` | `models_program_windows.c` | reaches it; on by default: `bin\psvr2-xr-models.exe` shows the controllers, or the hands, over the sky while no game runs. Not without Camera passthrough |
| Hand tracking | `PSVR2_HAND_TRACKING` | `psvr2.c` | reaches it; Mercury's models are downloaded when it's first used |
| Hand tracking: rate, cameras (two dropdowns in its row) | `PSVR2_HAND_RATE`, `PSVR2_HAND_CAMERAS` | `psvr2_hand_tracking.c` | reach it; its log says which it uses |
| Recolor camera | `RECOLOR_CAMERA` | `comp_recolor.c`, only in a recolor build | shown as not available yet; decision C |
| Recalibrate cameras | `T_CONSTELLATION_HEAD_CALIB_RECALIBRATE` | constellation tracker | reaches it |
| Log lines | `XRT_LOG`, `PSVR2_LOG`, `CONSTELLATION_TRACKER_LOG` = `info` | | reaches it |

### The app's own (`settings.json`)

| Setting | Windows |
|---|---|
| Keep running when the window is closed | works |
| Steam; SteamVR (folders) | works |
| Launch scripts and logs; Driver (folders) | not on Windows: always the app's own folder. Old values in `settings.json` are ignored, and overwritten with that folder at the next save |
| Install location | works; `%LOCALAPPDATA%\Programs\PSVR2-DriverKit` by default |
| Hand tracking, recolor and version to compile | not used: nothing is compiled |
| Use Xrizer | decision B |
| Per app: render size | driver (section 2) |
| Per app: arguments | works |

## 4. The Driver tab and the package

`windows\package.ps1` makes the package from an install folder of `build-driver.ps1`, the app, the models and the kit. Its
`package.json` has the version, the commit and every file's SHA-256; `windows-release.json` beside the zip says which version
is the latest. The app is built with the C++ runtime inside, so that it starts, and can say what's missing, on any PC.

| In the tab | What it does |
|---|---|
| Install, Install this version | checks the package the app came in, copies it to the install location, checks each copy, removes files only the old version had, puts the models in place, writes `driver.env`. The app that did it goes on with the driver in its own folder: the installed one is used by the installed app (Start menu) |
| Use it where it is | the same without copying |
| Repair, Check files | the same again: only missing or changed files are written. An app running from the install folder has no second copy, so it only checks; its zip repairs |
| Install from a zip | a downloaded package |
| Uninstall | closes DriverKit and opens the window that asks ("Setup and Uninstall" below); the same as from Installed apps |
| Check for Updates, Update | `windows-release.json`, then the zip, both from GitHub's latest release over https, checked by size and SHA-256 before anything is replaced |
| What Windows needs | below |
| Hand tracking models | downloads Mercury's two (no licence stated, so not in the package) from the addresses and with the hashes in `build-driver.sh` |

Nothing in it needs an administrator. In the registry it only writes its own line for Installed apps
(`HKCU\Software\Microsoft\Windows\CurrentVersion\Uninstall\PSVR2-DriverKit`). While monado-service or SteamVR runs, it
changes nothing. The log is `install.log` beside the settings.

**Whose files:** installing, repairing, updating and uninstalling only write over or delete files `package.json` names, only
remove folders that are empty and ours, and don't follow links. It refuses a folder with other files (what Uninstall leaves while
the app still runs from there isn't one), and a file of the user's that has a name of ours. **All or nothing:** new files are put in `.psvr2-driverkit-work-*` beside the old ones and checked, then swapped;
if that is interrupted, the next start puts the old ones back or finishes. Its list has every file's SHA-256: a file that is
another by then, because a package was unpacked there by hand, stays. A second DriverKit, such as one with `--screenshot`,
leaves all that to the one that runs. What comes after the files (models, `driver.env`, Start
menu, Installed apps) is done as far as it goes, and the app says what is missing. Meanwhile Start Monado and Quit wait.
Leftovers of a crash (`*.part` downloads, `unpacked-*` folders) are deleted at the next start, by the names the app gave them.

### Setup and Uninstall

`windows\installer\make-installer.ps1 -PackageDir <package.ps1's -OutDir>` makes `PSVR2-DriverKit-<version>-Windows-Setup.exe`: the
package's own app with the package's zip after its end. Started like that, the app is the setup (`src/win/setup.rs`), so it looks
the same, installs with the same code as the Driver tab, and needs neither an administrator nor the Visual C++ libraries. One window:
the folder, a line that says Sony's driver will be switched off if it's on, Install, and at the end Open DriverKit. It checks the zip
(size, SHA-256) before it writes anything. Installing over an older one is the same. If SteamVR isn't there, the files are installed
and it says to register later. While SteamVR, monado-service or DriverKit runs, it says what to close and Install can't be pressed.

Uninstall has one window too: one question, and a tick to keep the settings and logs. It takes away our files (what
`package.json` lists), the models we put in place, `driver.env`, the Start menu entry and the line in Installed apps, and puts SteamVR
back as it was before us (`src/win/before.rs`). The app and `package.json` go last: cut off before that, it can be done again. What
Register took off SteamVR's list and what a setting was before we changed it is noted in `steamvr-before-driverkit.json` before the
change; an update doesn't overwrite it. A setting that somebody changed after us stays as it is, and the window says so.

| What we change outside our folder | By | Put back |
|---|---|---|
| `openvrpaths.vrpath`: Sony's driver off the list, ours on it | Register | Uninstall: ours off, Sony's in its old place if its folder is still there |
| `steamvr.vrsettings`: `preferredRefreshRate`, `supersampleManualOverride`, `supersampleScale` | app; the refresh rate also by our driver | Uninstall |
| `steamvr.vrsettings`, `camera`: `enableCamera`, `roomView`, `roomViewStyle`, `enableCameraForCollisionBounds` | Turn on PS VR2 features | Undo, or Uninstall |
| `steamvr.vrsettings`: other drivers on or off, the modes; `openvrpaths.vrpath`: its order | `launch-steamvr.ps1`, for a session | the script at the end; after a cut-off session the next start of the app, or Uninstall |
| `steamvr.vrsettings`: `useFacetRenderer`; `background`, `environmentMode`, `showFloor` | our driver, for a session | the driver at the end; after a cut-off session its next start, or Uninstall |
| `steamvr.vrsettings`: the section `driver_monado_psvr2` | SteamVR, script, driver | Uninstall removes it |
| `chaperone_info.vrchap`: the rooms with our driver's numbers (5022, 5023) | Set Default Play Area removes a room drawn with our driver, after a copy in `kit\logs` | not touched by Uninstall: other drivers don't use them |
| `%LOCALAPPDATA%\monado\`: the models; calibrations, the room, sizes per app | app, driver | models: Uninstall, with a file of the same name from before. The rest goes with the settings, if the tick is taken out |
| Start menu, Installed apps | install | Uninstall |

| Check | How, without opening anything | What to do |
|---|---|---|
| Headset driver | the driver Windows has on the seven interfaces we open is WinUSB; also with the headset unplugged | PlayStation VR2 App from Steam (2580190) |
| Visual C++ libraries | beside the driver, else in Windows | Repair, or Microsoft's installer |
| Graphics driver | Windows' own Vulkan loader lists a graphics card | new graphics driver. If none of the listed cards is from NVIDIA, a note says that they aren't supported yet; it stops neither Install nor Start |
| Controllers | Bluetooth is on, both are paired | Windows' Bluetooth settings |

### Against `build-driver.sh`

| It does on Linux | On Windows |
|---|---|
| downloads the source, or a release (`--ref`) | the package is a release; no nightly, as nothing builds it |
| `driver.env`, `settings.conf` for a first compile | the app writes both |
| kit, OpenVR tools (`vr*.cpp`) | `package.ps1`; `build-driver.ps1` builds the five tools the app and its scripts start |
| a new DriverKit app, then asks to reload | in the package; the app asks to reload |
| OpenXR layer (`tools/xr_layer`: passthrough for games on SteamVR, frame log) | missing. A layer is found through the registry (`HKCU` is enough) or `XR_API_LAYER_PATH` |
| Sony's render models and icons from the PlayStation VR2 App | `launch-steamvr.ps1` links them from an installed PlayStation VR2 App at each start (junctions) |
| loads the driver once as a test | `launch-steamvr.ps1` does it before each start; if a library is missing or the driver's start-up fails, SteamVR isn't started |
| menu entry | the Driver tab's install |

`build-driver.ps1` writes none of `driver.env`, kit or app, always builds hand tracking, and never recolor. It stays for
developers.

### What's in the package, for the notices

`package.ps1` writes `licenses\NOTICES.txt` and the texts, and stops at a DLL it knows no licence for, and at a crate or a part
of Monado without its text. It also stops when a file has the builder's user name or folders in it: `build-driver.ps1` and
the app's build leave them out, and in vcpkg's DLLs, which name them in messages, they're written over with `*`.

| Part | Licence |
|---|---|
| PSVR2-DriverKit, Monado | BSL-1.0; Monado's `src/external` also MIT, Zlib, Apache-2.0, BSD and others (`monado/LICENSES`) |
| ONNX Runtime 1.32.0 | MIT, with its third-party notices |
| Visual C++ runtime | Microsoft's terms for Visual Studio 2022, Distributable Code |
| vcpkg DLLs | abseil, ceres' dependencies, opencv, metis, pthreads, vulkan-loader: Apache-2.0; ceres, gflags, glog, protobuf, libwebp, hidapi: BSD; libjpeg-turbo: IJG and BSD; cjson: MIT; libpng, tiff, liblzma, zlib, SDL2: their own free ones; **libusb: LGPL-2.1**, fine as a DLL of its own with its source named |
| UmeTrack models | **CC BY-NC 4.0: the package may not be sold or used commercially** |
| MediaPipe models | Apache-2.0 |
| Pictures of the headset and controllers in the app | CC BY-SA 4.0 and CC BY 4.0, with their authors (`pictures.txt`); the app's icon is our own |
| Rust crates in the app | MIT, Apache-2.0, BSD, Zlib, ISC, Unicode, font licences: listed one by one in `rust-crates.txt` |

This is a list, not legal advice.

## 5. Open, for the user

**A. Monado as the PC's active OpenXR runtime.** On Linux the app does it for as long as Monado runs. On Windows it is one
value for all users (`HKLM\SOFTWARE\Khronos\OpenXR\1`, now SteamVR's), which needs an administrator each time.
1. As now: only shown. Apps started from DriverKit reach Monado, others need `XR_RUNTIME_JSON`.
2. A button "Use Monado for all OpenXR apps" and one to put the old one back, each with Windows' question for an administrator.
3. Automatic at start and stop, with that question twice a session.
Recommended: 2. Steam's OpenXR games need it, and it happens only when asked for.

**B. Xrizer**, OpenVR (SteamVR) games on Monado. 1. Leave it out. 2. OpenComposite in its place, which does this on Windows.
3. Wait for Xrizer. Recommended: decide after the SteamVR plugin works, as those games then run on SteamVR; if still wanted, 2.

**C. Gamepad, Direct mode, Recolor:** shown as not available yet. Each needs work in the driver first: a virtual gamepad on
Windows needs a driver of its own; Direct mode needs work in the plugin, which on Windows leaves the display to SteamVR; Recolor
a port of `psvr2-recolor`. The plugin runs now, so this can be decided: `steamvr-plugin.md` says what each would take.

**D. Installer.** Decided by the user on 2026-12-25: our own setup program, no installer maker, as simple as it can be: unpack, the
folder the user wants, register. Made (section 4, "Setup and Uninstall").

**E. Signing.** Unsigned, SmartScreen warns at the first start of every new version. 1. Unsigned, with a line in the README.
2. Microsoft's Trusted Signing, about 10 dollars a month, for eligible people and companies; check that you are. 3. A
certificate from a dealer, some hundred dollars a year, on a key stick or in a cloud. Recommended: 1 for testers, 2 before a
public release. Signing also says who made an update; the hash alone only says it arrived whole.

**F. Where updates come from.** 1. GitHub releases, as prepared; the release has to be marked latest and have the zip and
`windows-release.json`. Linux and Windows then share a release, or a Linux-only one has to carry the Windows files along.
2. A separate `windows-latest` release. 3. winget, later. Recommended: 1.

**G. A monado-service that doesn't end.** Linux's app kills it after 12 seconds. Here the app says so after 30 and offers "End
it by force", as the headset's display and the controllers can stay on after that. Alternative: kill after a time as on
Linux. Recommended: as now.

**H. The driver's part** of what the app already does its part of. `monado-ctl` is there now, and so is the eye calibration
program: that one still needs a try with a headset on. Left: per-app render sizes by path (`ipc_server_app_sizes.c`; by the
app's OpenXR name they work). Recommended: do it.

**I. Also Linux-shaped, found on the way; nothing was removed:** installing the OpenXR layer (section 4). It gives games on
SteamVR the passthrough. 1. Port `xr_layer.c` and let the installer register it for the user (`HKCU`). 2. Leave it out.
Recommended: 1; not done yet.

**J. "Start Monado OpenXR" with a real headset.** Decided by the user on 2026-12-24: monado-service works on its own and never
needs SteamVR, as on Linux; an app, SteamVR included, only comes in when it's launched on Monado's OpenXR. It isn't the "Direct
mode" of the settings, which is the SteamVR plugin's and stays as it is.

monado-service only shows pictures on the headset's own display. On NVIDIA cards (`comp_window_direct_mswin.c`) NVIDIA's driver
hides that display from Windows, so the app has it shown for as long as the service runs (section 2). On 2026-12-25 a game (Wind
Waker VR), started from the app, was shown that way in a real PS VR2 at 4000x2040, once at 90 and once at 120 Hz, on an RTX 5080
with driver 621.01. No other card or driver version has been tried. The code for AMD and Intel (`comp_window_direct_mswin_core.c`) is
compiled and its tests pass, but it has never run with a headset on such a card.
On a PC with two cards the switch is left out if Windows lists the headset already; if NVIDIA's driver knows no headset, but it's
on and there is another maker's card, the service starts without the switch. For testers (`testing-amd-intel.md`) the app makes one
file from the last run's logs, `report-<time>.txt`, without user name, serial number and Bluetooth addresses
(`src/win/report.rs`). If there is no picture, the app says so after the start, with
the driver's reason (`no_picture` in `texts.rs`; a test feeds it every reason in the driver's source, with the lines that follow
it there). It leaves out what is meant for a terminal. Before the start it claims nothing. Open:
1. Leave it at that.
2. Also a "Test without a picture" that starts the service with `XRT_COMPOSITOR_NULL=true`: tracking, controllers and the log
   work, the headset stays dark. For finding faults, not for playing.
3. A window on the monitor (`XRT_COMPOSITOR_FORCE_MSWIN=true`): the headset stays dark. Not tried with the headset.
Recommended: 1; the variables can be set in a terminal.

## 6. Tests

`cargo test` in `launcher-gui`, with `LOCALAPPDATA`, `APPDATA`, `TEMP` and `USERPROFILE` pointed at an empty folder. Tests that
start the app's main part have a profile of their own anyway, and see no headset, controllers or SteamVR. Five run
only when asked for: `DRIVERKIT_TEST_BUILD=<package>` (and `DRIVERKIT_TEST_APP`, `DRIVERKIT_TEST_ARGS`) with
`a_real_service_and_app -- --ignored` and `the_service_never_stays_alone -- --ignored`: start and end monado-service with
Monado's simulated headset (no window, and a real headset that is plugged in isn't opened); and
`DRIVERKIT_TEST_PACKAGES=<folder with windows-release.json>` with `a_real_package -- --ignored`. The other two take
`DRIVERKIT_TEST_BUILD` as well, a package or an install folder: `a_real_service_takes_a_render_size -- --ignored` (`monado-ctl` and
the simulated headset) and `the_openvr_tools_without_steamvr -- --ignored`, which with `DRIVERKIT_TEST_STEAMVR=<SteamVR's folder>`
also shows that they never start it (SteamVR closed; about a minute).

On 2026-12-24, at `21edd76`: 116 passed. Of the five that have to be run by themselves, `a_real_service_takes_a_render_size` and
`the_openvr_tools_without_steamvr` passed with a driver built from the same source.

`DRIVERKIT_TEST_PROFILE=<folder>` gives a built app or setup a Start menu and a registry file in that folder instead of the user's;
with `LOCALAPPDATA`, `USERPROFILE`, `TEMP` and `USERNAME` set as well, the real setup can be tried without touching the PC.

`DRIVERKIT_UPDATES` makes Check for Updates look in a folder or at a server on this PC.

**To be proven from the user's own terminal or Explorer.** Programs started by the Claude app write `%LOCALAPPDATA%`, `%APPDATA%`
and `HKCU` into a private copy only it sees, and the tests use an empty profile and a registry file of their own. So these have
only been shown there, not on the real folders:

| What | How to see it |
|---|---|
| Install from the zip into `%LOCALAPPDATA%\Programs\PSVR2-DriverKit` | the folder is there in Explorer, Check files says all is right |
| Start menu entry | in the Start menu, with the icon; pinned, it and the window are one button |
| Line in Installed apps, and its Uninstall | in Settings, Apps; it opens the window that asks |
| `settings.json`, `settings.conf`, `driver.env`, `install.log` | in `%LOCALAPPDATA%\PSVR2-DriverKit`; scripts started from a normal terminal read them |
| Hand tracking models | in `%LOCALAPPDATA%\monado\hand-tracking-models`; monado-service started from a normal terminal finds them |
| Repair, update, and uninstall: a file of one's own stays, everything of ours goes, the app itself too once closed | in Explorer and Settings |
| Register and Unregister (`%LOCALAPPDATA%\openvr`), PS VR2 features and Undo (Steam's folder) | possible now, not done yet: from an installed package, with the real SteamVR closed |
| Log off with the service running | it ends cleanly (last lines of its log); only shown with the messages Windows sends |

Linux: the app is only marked with `cfg(unix)` and `cfg(windows)`. To check that it stays the same there, on any PC:
`rustup target add x86_64-unknown-linux-gnu`, then compare `cargo rustc --target x86_64-unknown-linux-gnu --profile check --
-Zunpretty=expanded` (with `RUSTC_BOOTSTRAP=1`) of `main` and the branch: only line numbers and blank lines may differ. On
Windows the build scripts of `psm` and `x11-dl` ask for a Linux C compiler and `pkg-config`; stand-ins that make empty files
are enough, as nothing is linked.

## 7. Linux's scripts: what the app uses of them

| Script | Used by |
|---|---|
| `tools/openvr_paths.py` | only `launch-steamvr.sh` and `build-driver.sh` run it; the app has the same rules in Rust |
| `run-test.sh`, `launch-openxr.sh` | nothing runs them; they are for a terminal |
| `hands/record_session.py`, `analysis/sync_check.py`, `analysis/jitter/logjitter.py` | only named in comments of `launch-steamvr.sh`, not run by it |
| `tools/vrlaunch.cpp` | the app; the other OpenVR tools and `tools/xr_layer/` by the scripts; `mount-calib.py` and the rest aren't used by the app |
| `bundle_libs.py` | Linux only; also its search for Steam's runtime in `build-driver.sh` |
