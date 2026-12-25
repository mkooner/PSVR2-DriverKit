# The app's scripts on Windows (Phase 11)

PowerShell 5.1 versions of the Linux scripts the DriverKit app uses, directly or through another script. The Linux scripts
are unchanged; these are separate files. What the app expects of them: `driverkit-app.md`.

`launch-steamvr.ps1` has run several real SteamVR sessions with the headset and put Sony's driver back afterwards, started with a
developer's script from a copy on `C:`, not yet from the installed app. The tests (`tests\test-app-scripts.ps1`) use stand-ins for
SteamVR, Steam and the headset. What only the real ones can show is listed under "To check with SteamVR".

## If SteamVR or Sony's driver isn't as before

While DriverKit runs SteamVR, it switches Sony's PS VR2 driver off and puts everything back when SteamVR closes. If the PC lost
power or was logged off in between, that may not have happened yet: the headset then doesn't work with Sony's app, or
SteamVR's settings look different. Nothing is lost. Try these in order, with **SteamVR closed**:

1. **Let DriverKit do it.** Press the Windows key, type `powershell`, press Enter. Copy this line into the window and press Enter:

   ```
   powershell -NoProfile -ExecutionPolicy Bypass -File "$env:LOCALAPPDATA\Programs\PSVR2-DriverKit\kit\launch-steamvr.ps1" -Restore
   ```

   (If DriverKit is installed in another folder, put that one in.) "Restored" twice means all is back. No answer means there was
   nothing to put back. If it names a file with `.unreadable-` in its name, DriverKit's note of what to put back was damaged: go
   on with step 2 or 3.
2. **Set it in SteamVR.** Start SteamVR from Steam and open its Settings, with Advanced Settings on Show.
   - Startup / Shutdown, Manage Add-Ons: switch `playstation_vr2` on and `monado_psvr2` off. DriverKit switches **every** other
     add-on off, not only Sony's: switch on what else you use. Which ones those were is in the newest
     `kit\logs\launcher-steamvr-*.log`, in the lines "switched off for this session".
   - Video: set Refresh Rate and Render Resolution as you had them. DriverKit sets 90 or 120 Hz and 100% for its session; the
     same log says what they were ("SteamVR refresh setting", "SteamVR resolution setting"; "unset" and "automatic" mean that
     you hadn't set any).
   - Restart SteamVR.
3. **Put the files back yourself.** At every start DriverKit copies SteamVR's files into `kit\logs`:

   | Copy in `kit\logs` | Belongs in | Its name there |
   |---|---|---|
   | `steamvr.vrsettings.backup-<date>-<time>` | Steam's folder, `config` (usually `C:\Program Files (x86)\Steam\config`) | `steamvr.vrsettings` |
   | `openvrpaths.vrpath.backup-<date>-<time>` | `%LOCALAPPDATA%\openvr` (type that into Explorer's address bar) | `openvrpaths.vrpath` |
   | `chaperone_info.vrchap.backup-<date>-<time>` | Steam's folder, `config` | `chaperone_info.vrchap` |

   The first two bring back add-ons, refresh rate and resolution. The third is the room setup (play area). DriverKit never puts
   that one back: only do it if your play area is wrong afterwards. If there is no such copy, SteamVR had no room setup of its
   own at that time. Sony's driver keeps its play area in a separate file (`config\playstation_vr2`), which DriverKit leaves alone.

   Close SteamVR, rename the file that is there (for example to `old-steamvr.vrsettings`), copy the backup in, and give it the
   name in the last column. Take the newest copy from before the trouble began. After the first two, delete every file whose name
   starts with `openvrpaths.vrpath.psvr2-driverkit-session` from `%LOCALAPPDATA%\openvr`, or DriverKit takes its changes out once
   more.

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
| `tools/xr_layer/run-with-frame-log.sh` | `run-with-frame-log.ps1` | `tools\` | not in the repository; `launch-steamvr.ps1` uses it when it is in the kit |
| `analysis/steamvr_*.py`, `sync_check.py`, `xr_frame_log.py`, `jitter/logjitter.py` | the same files | `analysis\` | work unchanged; need Python with numpy |
| `hands/record_session.py` | none | | doesn't exist on Linux either: only planned (`docs/superpowers/plans/2026-12-21-...`) |
| `tools/vr*.cpp` | the same files, built as `.exe` | `tools\*.exe` | `build-driver.ps1 -SteamVRPlugin` builds the five the app and the scripts start, `vrlaunch` (Room Setup) included, into `kit\tools` of the install folder; `launch-steamvr.ps1` names those that aren't in the kit |

This file isn't in the kit. When the scripts can't put SteamVR's setup back, they print the steps of "If SteamVR or Sony's driver
isn't as before" themselves.

Needed next to them, also in the kit's `tools\`: `driverkit-common.ps1`, `send-console.ps1`.
`build-driver.sh`, `install-deps.sh` and the AppImage have no version here: Windows users get ready-made binaries.

**For the app's `package.ps1`**, everything the kit needs:

| In the kit | From |
|---|---|
| `launch-steamvr.ps1`, `launch-openxr.ps1`, `run-test.ps1`, `summarize.ps1` | `windows\` |
| `tools\driverkit-common.ps1`, `tools\send-console.ps1`, `tools\openvr_paths.ps1`, `tools\stop-steamvr.ps1` | `windows\`; without these four `launch-steamvr.ps1` stops with an error |
| `tools\cpusample.ps1`, `tools\gesture_prompts_windows.py` | `windows\` |
| `tools\gesture_prompts.py` | `tools\` |
| `analysis\steamvr_timeline.py`, `steamvr_frame_shift.py`, `steamvr_probe.py` | `analysis\` |
| `tools\vrlaunch.exe`, `vrframetiming.exe`, `vrposelog.exe`, `vrposeprobe.exe`, `vrhandlog.exe` | built from `tools\*.cpp` by `build-driver.ps1 -SteamVRPlugin`; one that isn't there is named in the log |
| `tools\run-with-frame-log.ps1` and what it needs | not in the repository; only for `FRAME_LOG` and `TRACKING` with a game, which starts without it otherwise |

`tools\openvr_paths.py` and `tools\cpusample.py` aren't used on Windows.

Exit codes are Linux's, with these additions. `launch-steamvr.ps1` gives 1 when SteamVR never started or its setup couldn't be
changed or put back; the last line, `[!!]`, says which. `-Restore` gives 3 while SteamVR or another start runs, and 2 if
something couldn't be put back yet, or if a record was damaged and no start has dealt with that since (Linux: always 0).
`stop-steamvr.ps1` gives 1 while a SteamVR still runs, also one that it leaves open because it may be the player's own.

## Our driver and Sony's

Only one program can use the headset, and SteamVR loads every driver that is registered and switched on. SteamVR has a
switch for each: `"driver_playstation_vr2": {"enable": false}` in `steamvr.vrsettings`, the one under Settings > Startup /
Shutdown > Manage Add-Ons. A driver that is off isn't loaded at all (vrserver.exe has the message "Not loading driver %s
because it is disabled in settings").

What `launch-steamvr.ps1` does, through `openvr_paths.ps1`:

1. Refuses while SteamVR runs, starts or restarts (SteamVR writes its settings when it closes), also for another user who is
   signed in on this PC (it says that this user has to close it or sign out), and while another start of it isn't finished.
   `vrstartup` and `restarthelper` only count from the folder `vrserver.exe` is in: other programs can have these names.
2. Copies both files, and the room setup, to `logs\`. Then writes `openvrpaths.vrpath.psvr2-driverkit-session`, twice: both
   files as they were, and each value it will change.
3. Puts our driver first on SteamVR's list. The others stay registered but are switched off, as Linux takes them off the
   list. Refresh rate and resolution are set for our driver.
4. When SteamVR has ended, and has stayed closed for 10 seconds (its Restart button closes it for a moment): a file nobody
   else touched goes back byte for byte. Otherwise only our values are taken back; what the player, SteamVR or another program changed stays. A "blocked by safe mode" that SteamVR put on Sony's driver after a
   crash in our session is taken back too, as Sony's driver wasn't running. Our own driver's switch also goes back to what
   the player had.
5. If a file is empty, damaged, gone, or was made anew by SteamVR (without the player's settings), the whole old file is put
   back. What was there is kept beside it as `*.psvr2-replaced-<time>`.
6. Looks again whether SteamVR runs, before the record is deleted. One that was started while the files were being put back has
   read our values and writes them again when it closes, so then the record is kept and step 4 is done again after that.

**Ctrl+C** closes only the SteamVR that this start brought up. If the player has closed that and started SteamVR again before step 4,
theirs stays open, and the setup goes back when it closes. While Steam is still starting SteamVR, Ctrl+C waits until it is up,
then closes it. If SteamVR doesn't close, the script says so and waits; a second Ctrl+C leaves it, and the setup goes back in the
background once SteamVR has closed.

**After a restart** a SteamVR counts as this start's if a program of the old one has started it, which Windows knows. SteamVR's
`restarthelper.exe` seems to do that itself (by the Windows and Qt functions it uses; not seen running yet). If Steam started it, it
can't be told from one that the player started. Then Ctrl+C leaves it open, says so, and keeps the record: Sony's driver stays off
until it closes, and is put back then.

**`stop-steamvr.ps1`** by itself (the app's Stop button) closes the SteamVR that runs, whoever started it, and says which. While
SteamVR is still being started by DriverKit, or restarts, it asks that start to close it once it is up, and waits for that. When that
start has ended, a SteamVR that runs then may be one the player has just started: it is left open, and the script says so and gives
1. (If the start was killed or doesn't end in time, only a SteamVR whose log says that it runs our driver is closed.)

Only a SteamVR that runs our driver alone is ended by force when it doesn't close. With Sony's driver in it, also beside ours and
also after Ctrl+C, it is asked to close and given `STOP_WAIT` seconds, as Sony's driver may be saving its room map; if it is still
there, the script says so and gives 1. Which drivers run is read from SteamVR's log. If that names neither for 5 seconds,
SteamVR isn't ended by force either: the script says so, and that the player can close it in its own window.

**If the record and its copy are both damaged**, nothing is changed and the steps by hand are printed. The next start works. What
is still as the damaged session set it isn't taken for the player's choice: it goes back, after that session, to what the copies in
`logs\` from before it say. Without copies the other drivers are switched on, and refresh rate and resolution stay as they are.
Every change is said, and which copy it comes from: that session's own if the damaged record still tells when it began, else the
newest older one. The refresh rate only goes back if it is the one that session set (if that can't be read: 89.91 or 119.88). If our
driver was switched off since, someone has set the drivers, and SteamVR's driver list is left alone. Until a start has done this,
`-Restore` names the damaged file (`*.unreadable-<time>`) and gives 2.

For a player who switched SteamVR's Facet renderer on by hand (`useFacetRenderer`), our driver switches it off for the session
and on again when SteamVR closes. After a crash it can't, but its note in its own section is still there, and step 4 does it.

If Steam's `config` folder isn't there (its drive isn't connected), nothing is called restored: the
record is kept until the folder is back.

A file or record that is in use or can't be read is tried again, never thrown away. If only the record's second copy is left,
that is used. Who does step 4 when the script can't:

| What happened | Who puts it back |
|---|---|
| The script crashed, its window was closed, Task Manager | a hidden PowerShell that waits for that, once SteamVR has closed; it tries until it is done (`logs\restore-*.log`) |
| `taskkill /T` (the script with everything it started), log-off, power cut | the next start, or `-Restore`: that PowerShell is gone too |

**Until then Sony's driver is off.** The app could run `-Restore` when it starts and finds the record.

Other ways, not used:

| Way | For | Against |
|---|---|---|
| Take Sony's off the list (as Linux) | one file instead of two | after a power cut Sony's is gone from SteamVR altogether, and can't be switched on there |
| Both registered for good, the player switches in Manage Add-Ons | nothing to put back | easy to have both on, and then neither works reliably |
| SteamVR's `forcedDriver` | one setting | Sony's driver would still be loaded and could open the headset |
| SteamVR's `vrpathreg.exe adddriver` | SteamVR's own tool | can't put a list back exactly, and it has a link in it that tells SteamVR about new drivers, which may start it. The scripts only use its `finddriver`, to check that it finds our driver |

## Settings

"Script" is what these scripts do with it (tested). "Driver": **now** = read by the Windows driver in OpenXR mode today;
**plugin** = the code is shared, works once the SteamVR plugin runs; **not yet** = the Windows driver can't, and the script says so.

| Setting | Script | Driver |
|---|---|---|
| `REFRESH`, `PSVR2_REFRESH_HZ`, `SCALE`, `XRT_COMPOSITOR_SCALE_PERCENTAGE` | passed on; SteamVR's own setting follows | now; plugin for SteamVR |
| `PLAY_AREA`, `ROOM_SETUP`, `ROOM_FORGET`, `OVRD_ROOM` | done; the room is `%LOCALAPPDATA%\monado\ovrd_room.json` | plugin |
| `HAND_TRACKING`, `PSVR2_HAND_TRACKING`, `PSVR2_HAND_RATE`, `PSVR2_HAND_CAMERAS` | passed on; not to a SteamVR started through Steam (see below) | now; plugin for SteamVR |
| `MEDIAPIPE_HANDS`, `GESTURE_DEBUG` | passed on | now; plugin for SteamVR |
| `HAND_VIEW` | starts `bin\psvr2-hand-view.exe` once SteamVR runs, with Linux's conditions; it ends with SteamVR, else with Ctrl+C, else by force after 10 s | plugin |
| `OVRN_LEGACY_CONTROLLER`, `OVRN_CAMERA_MODE`, `OVRN_CAMERA_HALF`, `SONY_PROPS`, `COLOR_CORRECTION` | passed on | plugin |
| `T_CONSTELLATION_HEAD_CALIB_RECALIBRATE`, other `T_*`, `PSVR2_*`, `PSSENSE_*` | passed on | now; plugin for SteamVR |
| `POSE_FILTER`, `SMOOTH_CORRECTION` | done | now; plugin for SteamVR |
| `RECORD_SLAM`, `RECORD_RELOC`, `RECORD_ROOM` (also with a file `record-room` in the logs), `RECORD_CAMERA`(`_HZ`), `RECORD_HANDS`(`_SECONDS`), `RECORD_IMAGES`, `RECORD_DATASET`, `TRACKING` | file names as on Linux; SteamVR is started directly | plugin |
| `LOG_LEVEL`, `FUSION_LOG` | done | plugin |
| `POSELOG`, `HANDLOG`, `JITTER_CHECK`, `GAME`, `GAME_PROCESS`, `FRAME_LOG`, `GESTURE_PROMPTS`(`_SET`) | done; a tool that isn't in the kit is named | plugin |
| `CONTROLLERS_OFF` | disconnects the Sense controllers through Windows' Bluetooth | not tried on real controllers |
| Sony's controller models and icons | linked (junctions) from the PlayStation VR2 App | plugin |
| `OVRN_STEAMVR_INTERNAL` (only on Windows) | passed on; not to a SteamVR started through Steam (`STEAMVR_INTERNAL` in `settings.conf` counts there) | plugin |
| `STOP_WAIT`, `TERM_WAIT`, `STEAMVR_DIR`, `STEAM_ROOT`, `MONADO_BUILD`, `VR_PATHREG_OVERRIDE`, `STEAMVR_DIRECT` | as on Linux | |
| `OVRN_THEATER_GAMEPAD` | passed on, said to be missing | not yet |
| `OVRN_DIRECT_MODE` | the same | not yet |
| `RECOLOR_CAMERA`, `RECOLOR_*` | the same | not yet |
| `BASALT`, `BASALT_LIB` | the same (`psvr2_basalt_none.c`) | not yet |

With SteamVR started through Steam, the driver finds these in `driver-settings.env`, as on Linux.

**Hand tracking set by the caller doesn't reach a SteamVR started through Steam.** That is so on Linux too, on purpose. What
DriverKit's Settings tab writes to `settings.conf` is read from there by the driver itself and never put in `driver-settings.env`,
so that a setting changed in the app also counts when SteamVR is started from Steam alone. This goes for `PSVR2_HAND_TRACKING`,
`PSVR2_HAND_RATE`, `PSVR2_HAND_CAMERAS`, `OVRN_LEGACY_CONTROLLER`, `OVRN_CAMERA_MODE`, `OVRN_CAMERA_HALF`, `OVRN_DIRECT_MODE`,
`OVRN_THEATER_GAMEPAD`, `OVRN_STEAMVR_INTERNAL`, `RECOLOR_CAMERA`, the head calibration and the tracking switches. To use one from a terminal: put it in
`settings.conf` (`HAND_TRACKING=1`), or set `STEAMVR_DIRECT=1` as well, which starts SteamVR with the caller's settings.
The script's line "HAND_TRACKING=1: bottom camera hand tracking on" appears in both cases, as on Linux.

The driver always writes its
own log file (`PSVR2_DRIVER_LOG_DIR`), also when SteamVR is started directly: Windows gives a script none of SteamVR's output.

**Left out on Windows, decided by the user (2026-12-24):** compiling and installing dependencies, udev rules, the GPU queue
(setcap), `LINUX_FIXES`, `ASYNC`, `WAYVR`, Controller Models in WayVR, the Proton VR setup, Steam's Linux container
(`IN_CONTAINER`, `HOST_STEAMVR`, `STEAMVR_BUILD`), the count of bluetoothd's errors in the summary, the workarounds for
SteamVR's window on Linux (OpenSSL 1.0, `QT_QPA_PLATFORM`), Steam's `-pipewire` and menu options, and stopping
`ignition_server`. The scripts don't take or do these.

## Other differences from Linux

| | Linux | Windows |
|---|---|---|
| Refresh rate and resolution in SteamVR | stay as DriverKit set them | go back after the session |
| `check`: variables that keep games from SteamVR | those the running Steam was started with | those saved for the user and the PC, which Steam gets when it starts; one set only for a running Steam isn't seen |
| `run-test` | `MONADO_BUILD`, else `../trial/build` | also `driver.env`, as the other scripts: users have no `trial\build` |
| Ending SteamVR | by force if it doesn't close, always | only one that runs our driver |
| Ending `monado-service` | by force after 12 s (`run-test`: 10 s) | after 30 s, as the app: ended by force it leaves the headset and controllers on |
| SteamVR's output in a direct start | the script's log | Windows gives none; the driver writes its own log file |
| A driver whose test load says a library is missing or its start-up fails | the first stops the start, the second is only reported | both stop it: SteamVR would fail the same way |

## Decisions for the user

Also only on Linux, but not decided yet:

| What Linux does | Why Windows has nothing like it | Options |
|---|---|---|
| Sets SteamVR as the user's OpenXR runtime for the session | Windows has one runtime for the whole PC, which only an administrator can change | (a) as now: check and say how to set it in SteamVR; (b) a button in the app that asks for administrator rights |
| `cpusample.py` measures how long threads waited for a CPU | Windows only gives that to an administrator's trace | (a) as now: CPU use, and how often a thread was found waiting; (b) a trace with administrator rights |
| `BASALT` | the Basalt library isn't built for Windows | (a) keep "not available yet"; (b) leave out; (c) port it |

## To check with SteamVR

**Nobody is asked to run one of these commands before that exact command has been seen to work in a normal PowerShell window**
(not in a shell of the Claude app, see below), with the installed DriverKit. The stand-ins don't prove any of them:

| Command | What only the real programs show |
|---|---|
| `launch-steamvr.ps1` | our driver is loaded and Sony's isn't (it reads this from SteamVR's log and warns); after closing SteamVR both files are as before and Sony's app works |
| the same, with Steam running and not running | `steam.exe steam://rungameid/250820` starts SteamVR both times |
| the same with `LOG_LEVEL=debug` or a recording | a direct start (`vrstartup.exe`) hands the settings on to the driver |
| the same with `ROOM_SETUP=1`, `HAND_VIEW=1`, `JITTER_CHECK=1` | `vrlaunch`, `psvr2-hand-view` and the recording tools work and end with SteamVR |
| closing its window while SteamVR runs | the hidden PowerShell puts the setup back once SteamVR has closed |
| SteamVR restarting by itself (its Restart button, or after switching an add-on) | the session goes on: the script keeps waiting, our driver is loaded again, and the setup is put back only once SteamVR has closed for good. Not known yet: for how long nothing of SteamVR runs in between (the scripts allow 10 s), and whether `restarthelper` or Steam starts the new one: Ctrl+C after a restart closes it only in the first case |
| Ctrl+C right after "SteamVR started through Steam" | SteamVR comes up, is closed properly (not "ended by force"), and the setup is back |
| `launch-steamvr.ps1 -Restore`, as written under "If SteamVR or Sony's driver isn't as before" | it finds the installed DriverKit and says "Restored" twice after a session that was cut off |
| the steps with Manage Add-Ons there | the names in SteamVR's settings are still these |
| `stop-steamvr.ps1` | SteamVR's window closes SteamVR properly, also minimised and with a game running |
| `CONTROLLERS_OFF` | the Sense controllers disconnect at the end |
| `launch-openxr.ps1 <app>`, `run-test.ps1` | need no SteamVR, but the real `monado-service` and headset |
| `install-recolor.ps1` | the real downloads |

**Not from a shell of the Claude app.** Windows gives that app, and every program it starts, a private copy of
`%LOCALAPPDATA%`, `%APPDATA%` and `HKCU` for what they write. `launch-steamvr.ps1` started there would write SteamVR's driver
list into the private copy, but SteamVR's settings (in Steam's folder) for real. A SteamVR started by the user's Steam then
finds Sony's driver off and ours not registered. So before they change anything, the start and `-Restore` make a file next to
the driver list, ask Windows for its real path, delete it, and refuse if that is somewhere else. (Tested with a folder that
Windows resolves the same way; not yet from the Claude app itself.)

## Tests

`tests\test-app-scripts.ps1` (about 35 minutes one after the other, 11 in four groups side by side; `-Only "<name>,<name>"` for
some, by parts of their names; `launch-openxr` alone, as it measures CPU): no SteamVR, Steam, headset or driver needed. It copies
the scripts to a folder with spaces in its name, in the kit's and in the repository's layout, and starts them as the app does.
`LOCALAPPDATA` and Steam's folders are redirected (into `%TEMP%`), and it checks that this PC's own two files weren't touched. With Git Bash it
compares `summarize.ps1` with `summarize.sh`; with Python and numpy it runs the analyses on made-up recordings.
