# The SteamVR plugin on Windows

`driver_monado_psvr2.dll` is the same plugin as on Linux: one code base, with Windows code in guards or in `*_windows`
files. `windows/build-driver.ps1 -SteamVRPlugin -Install` makes this install folder, which `launch-steamvr.ps1`, the
DriverKit app and `package.ps1` use:

```
<install>\
  bin\                               monado-service.exe, openxr_monado.dll and their DLLs, onnxruntime.dll 1.32
    psvr2-hand-view.exe              the 3D hands in SteamVR
    psvr2-eye-calibration.exe        the eye tracking calibration
  steamvr-monado-psvr2\              the folder SteamVR is told about
    driver.vrdrivermanifest
    resources\                       input profiles, icons, texts
    bin\win64\                       driver_monado_psvr2.dll and every DLL it needs, onnxruntime.dll 1.32 among them
```

A build folder has the same `steamvr-monado-psvr2\`; the two programs are in
`src\xrt\targets\steamvr_hand_view\` there.

**State, 2026-12-24.** It runs in the real SteamVR on one PC (Windows 11, NVIDIA graphics card, headset at 4000x2040 and 89.91 Hz).

| | |
|---|---|
| Seen by a user in the headset | the picture, a game with both Sense controllers, hand tracking, see-through (Room View) |
| Tests | 95 of 96 pass; `tests_joint_estimator` fails, on Linux too |
| Not tried with the headset on yet | the hand tracking changes of 2026-12-23/24, and the newest rule for the head's position (below) |
| Open | with Room View on, controllers and dashboard seem to move when the head moves (below) |

Only one program can use the headset at a time: this plugin, `monado-service.exe`, or Sony's plugin.

## Left out of the Windows build

Decided by the user on 2026-12-24. Linux keeps all of it. Nothing about it is logged on Windows.

| Left out | Why |
|---|---|
| Display mode order layer (`display_mode_order_layer.c`, `ovrn_mode_order.hpp`) | Works around how SteamVR's Linux compositor picks a display mode, from inside its Vulkan calls; SteamVR's Windows compositor uses D3D11 |
| Texture repair (`renderer_fix.c`) | Patches faults in one build of SteamVR's Linux compositor |
| Facet event queries (`facet_event_query.c`, `ovrn_facet_find.h`, `ovrn_facet_file.hpp`) | Patches SteamVR's Linux compositor (an ELF file), only for driver direct mode |
| Picture counter (`overlay_rate.c`) | A measurement read from that compositor's Vulkan calls |
| Room View capture (`room_view_capture.c`) | A measurement of that compositor's Vulkan camera shaders |
| Theater feed (`theater_feed.c`, `theater_capture.c`, `theater_portal.c`) | Captures the game's window from X11 or PipeWire and draws it inside that compositor |
| Hands and controllers over WayVR (`xr_main.cpp`, the program `psvr2-xr-models`) | WayVR is a Linux program |
| SteamVRLinuxFixes switch (`DISABLE_STEAMVR_LINUX_FIXES`, DriverKit's LINUX_FIXES) | Turns off a Vulkan layer that only SteamVR on Linux has |
| Async reprojection switch (`enableLinuxVulkanAsync`, DriverKit's ASYNC) | A setting of SteamVR on Linux; its Windows programs don't have the name |

Does SteamVR on Windows have the problems the last pieces solve?

- **Room View with the Facet renderer: not in this stage.** The missing event queries only matter in driver direct mode,
  also on Linux: without it SteamVR draws with its standard renderer (if a user turned `useFacetRenderer` on by hand, the
  plugin turns it off for the session, on Windows too). If direct mode is ported it has to be looked at again. SteamVR's
  Windows compositor knows the `useFacetRenderer` setting, but not the class name or the "NOIMPL" text the Linux fault was
  found by. That hints at different code and proves nothing.
- **Flat games held to 30 pictures a second: not known.** Our notes are all from Linux. The limit comes from Steam's client,
  not from SteamVR's compositor, so Windows may have it too. To find out: a 60 fps flat game on the theater screen.

## Not available on Windows yet

For the user to decide. Each writes one line to SteamVR's log (`vrserver.txt`, lines starting with `ovrn:`) when its
setting is on.

| Part | What you lose | What a Windows version would take |
|---|---|---|
| **Driver direct mode** (`ovrn_direct_mode.hpp`; off by default on Linux too) | SteamVR's compositor always shows the picture. No Monado compositor in SteamVR, so no recolored cameras in mixed reality games and no passthrough behind OpenXR games | An implementation of the same OpenVR interface with D3D11 shared textures, plus a way for Monado's compositor to own the headset's display, which is an open problem on Windows: `monado-service.exe` has code for it, but no picture in the headset yet (`headset-display.md`) |
| **Theater gamepad** (`ovrn_gamepad.hpp`; off by default) | The Sense controllers don't act as an Xbox gamepad for flat games on the theater screen | Windows can't make a virtual gamepad without another driver installed (ViGEmBus is the usual one, no longer developed). It also needs another way to know that a flat game is showing: on Linux the theater feed tells |
| **Disconnecting the controllers when SteamVR closes** (`ovrn_bluetooth.cpp`; no setting, always on) | The Sense controllers stay connected; one line for each at the end | A small Windows implementation with the Bluetooth API. Also missing in `monado-service.exe`, which shares the file |
| **SteamVR's unpublished interfaces and camera clock** (`ovrn_steamvr_internal.hpp`) | Nothing: used, after a check in each session, see below | Done. The camera clock was measured in SteamVR on 2026-12-24: the pictures' times are right |

## Looks like Linux only, not decided

Found during the port. None of it was left out without a decision; this is what each does on Windows now.

| Part | On Windows now |
|---|---|
| Watching SteamVR's transfer buffer (`ovrn_ring_log.hpp`) | Works, but SteamVR's Windows compositor has neither the message nor the abort it looks for, so it finds nothing |
| Theater screen watcher (`ovrn_theater_screen.hpp`, reads `/proc`) | Built, never used: only the gamepad asks it |
| Direct mode's own parts (`ovrn_steamvr_sync.hpp`, `ovrn_vk_wait.hpp`, `ovrn_xr_link.h`, `ovrn_frame_recorder.hpp`) | Not built, with direct mode |
| Recolor (`XRT_FEATURE_RECOLOR_CAMERA`, off by default) | Can't be turned on in an MSVC build yet: it uses GCC's weak symbols |

## SteamVR's unpublished interfaces

`IVRBlockQueue_005` and `IVRPaths_001` are how the plugin gives SteamVR the camera pictures it draws Room View from, and
how it reads the playspace after you draw it. Valve doesn't document them; their use was worked out with SteamVR on Linux.
They are used on Windows too, but if a layout differed in some SteamVR, a camera picture could be written over vrserver's
own memory. So the plugin checks them once per session, before the first use (`ovrn_steamvr_check_windows.hpp`). Each step
only runs if the one before was right:

1. **Look, call nothing.** The object SteamVR gives must be readable, and its function table and the functions we use must
   lie in one loaded module, the functions executable (`VirtualQuery`).
2. **A queue of our own**, under a name that nobody reads. The same path name must give the same number twice and another
   name another one; a value set on the queue must come back with its type and size, also when the buffer is too small for
   it. Everything SteamVR writes to is surrounded by a pattern that must stay as it was.
3. **Its blocks.** Windows is asked whether a whole picture is writable in each, and none may lie over another. Nothing is
   written to them.

Step 2 has to call the functions, so another order of them under the same version name could still do harm there.

The log says `ovrn: check of SteamVR's unpublished interfaces: all right, ...` or `NOT used:` with the reason. Not used:

- Room View may stay without a picture (the published camera interface is still offered);
- a playspace drawn in SteamVR isn't saved by the plugin, so it is not put back in the next session.

`STEAMVR_INTERNAL=0` in `%LOCALAPPDATA%\PSVR2-DriverKit\settings.conf`, or `OVRN_STEAMVR_INTERNAL=0`, turns them off.
With `OVRN_BACKEND=sim` the check runs without the headset. Passed in the real SteamVR on 2026-12-24.

## Head position and cameras: different from Linux

Windows only; the Linux build is unchanged.

- **Controllers are placed with the head where it was at the picture** (`psvr2_head_at_windows.h`). The headset's position
  arrives about 24 ms late. With the newest one the controllers went along with a moving head, by up to 3 cm. Now it is
  carried on to the picture's time with the gyro and the head's speed. The accelerometer tells a head that speeds up or
  slows down from the headset correcting its own position. `PSVR2_TRACKER_HEAD_AT=0` is the way it was. Judged on
  recordings; the accelerometer part hasn't been tried with the headset on.
- **SteamVR gets the see-through cameras' place at the front of the visor** (`ovrn_camera_place_windows.hpp`), 11.3 cm in front
  of the eyes and 1.6 cm below, not level with them. The user saw no difference.

**Room View and near things.** With Room View on, controllers and dashboard seem to move when the head moves; with it off they
don't. Likely, but calculated and not proven: SteamVR draws the camera picture at one distance, so near things in it slide
against what is drawn. The two changes above don't cure that. SteamVR's Room View is used in its 2D form.

**The headset's own position wanders** by about 2 cm in one recording, mostly a slow drift. No sign that Windows causes it.

## Finding the headset's display

SteamVR on Windows looks for the display by the numbers in its EDID. The plugin gives them
(`Prop_EdidVendorID_Int32`, `Prop_EdidProductID_Int32`), read from the EDID Windows has of the display, now or from
earlier. Without one it gives the PS VR2's known numbers, `Vid=0xD94D Pid=0xC207`. The log says which.

## 3D hands and eye calibration

Nothing in the plugin starts `psvr2-hand-view.exe`: `launch-steamvr.ps1` does, after vrserver is up, as `launch-steamvr.sh`
does on Linux. SteamVR started another way shows no 3D hands. The program waits for the driver's hands, never starts
SteamVR, and ends with it.

`psvr2-eye-calibration.exe --runtime <OpenXR manifest>` is started by the DriverKit app, with SteamVR or monado-service
running. It says how it goes on its output, a line each; exit code 0: saved, 3: it was as good without, 1: it didn't work.
While it measures, the player's calibration is put aside (`psvr2-eye-calibration.txt.before`). To stop it, send Ctrl+C or
Ctrl+Break to its console and wait for it to end: it puts the calibration back first. It does so too when its console is
closed. Ended by force, or when the user logs off or shuts Windows down meanwhile (Windows tells a program like this one
nothing then), it can't: the next start of the program puts it back.

Which of the two depends on how it was started. With `CREATE_NEW_PROCESS_GROUP` Ctrl+C doesn't reach it, only Ctrl+Break. The
DriverKit app starts it that way and stops it with Ctrl+Break; **that hasn't been tried yet**. Without that flag Ctrl+C works,
the way the scripts do it for other programs (`Send-Console`, `CtrlC`). Never use `DETACHED_PROCESS`: without a console neither
arrives.

## What it shares with SteamVR's other drivers

All drivers run in SteamVR's `vrserver.exe`, and Windows loads one DLL per name for all of them.

- **libusb-1.0.dll:** ours is 1.0.30, PSVR2 Toolkit brings 1.0.29. Whoever is loaded first serves both. The log says which
  one we got (`ovrn: libusb 1.0.30 from ...`).
- **onnxruntime.dll:** loaded by its full path beside our DLL, so no other one gets in the way.
- **Visual C++ runtime (`msvcp140.dll`):** 14.40 or later. The compiler this is built with makes `std::mutex` in a way
  older ones crash on. Installed with "Microsoft Visual C++ 2015-2022 Redistributable (x64)".

## Files

A path in a text file is UTF-8, in memory it is in Windows' ANSI code page. A user name with letters outside that code
page (a Cyrillic name on an English Windows) isn't supported: settings, calibrations and the playspace aren't found, and
the log says so.

| Linux | Windows |
|---|---|
| `$XDG_CONFIG_HOME` or `~/.config`, then `PSVR2-DriverKit/` or `monado/` | `%LOCALAPPDATA%\PSVR2-DriverKit\` and `%LOCALAPPDATA%\monado\` |
| `$XDG_CONFIG_HOME/openvr/openvrpaths.vrpath` | `%LOCALAPPDATA%\openvr\openvrpaths.vrpath` |
| `$XDG_RUNTIME_DIR/monado-room-command` | `%TEMP%\monado-room-command` (plain ASCII text) |

## Tests

`tests_ovrn_*`, `tests_hand_view` and `tests_xr_models`, plus three only for Windows: `tests_ovrn_windows` (EDID, struct
layout, files and paths, timers), `tests_onnx_loader_windows` (which onnxruntime.dll is loaded) and
`tests_ovrn_driver_windows`, which loads the DLL with a fake SteamVR (`ovrn_driver_harness`), draws the hand renderer's
snapshot and stops the eye calibration in every way.

The harness's modes that don't run on Windows, or not by themselves:

| Mode | On Windows |
|---|---|
| `--gamepad`, `--gamepad-off` | Skipped: there is no theater gamepad |
| `--no-headset` | Not run by the tests: it lets Monado look for the real headset and controllers |
| `--monado`, `--room` | Hidden, `tests_ovrn_driver_windows.exe "[monado]"`: the headset is simulated, but Monado asks Windows for the Sense controllers when it starts, and paired ones are listed even when they are off |
| `--real` | Never by the tests, as on Linux: it opens the headset |
