# The SteamVR plugin on Windows

`driver_monado_psvr2.dll` is the same plugin as on Linux: one code base, with Windows code in guards or in `*_windows`
files. Built with `windows/build-driver.ps1 -SteamVRPlugin` into
`<build>\steamvr-monado-psvr2\bin\win64\`, with the DLLs it needs next to it.

**State: builds, links and passes its offline tests. It has not run in SteamVR on Windows yet.**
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
| **Driver direct mode** (`ovrn_direct_mode.hpp`; off by default on Linux too) | SteamVR's compositor always shows the picture. No Monado compositor in SteamVR, so no recolored cameras in mixed reality games and no passthrough behind OpenXR games | An implementation of the same OpenVR interface with D3D11 shared textures, plus a way for Monado's compositor to own the headset's display, which is an open problem on Windows |
| **Theater gamepad** (`ovrn_gamepad.hpp`; off by default) | The Sense controllers don't act as an Xbox gamepad for flat games on the theater screen | Windows can't make a virtual gamepad without another driver installed (ViGEmBus is the usual one, no longer developed). It also needs another way to know that a flat game is showing: on Linux the theater feed tells |
| **Disconnecting the controllers when SteamVR closes** (`ovrn_bluetooth.cpp`; no setting, always on) | The Sense controllers stay connected; one line for each at the end | A small Windows implementation with the Bluetooth API. Also missing in `monado-service.exe`, which shares the file |
| **SteamVR's unpublished interfaces and camera clock** (`ovrn_steamvr_internal.hpp`) | See below. Its line is always there, as it's off unless asked for | A check in SteamVR with the headset |

## Looks like Linux only, not decided

Found during the port. None of it was left out without a decision; this is what each does on Windows now.

| Part | On Windows now |
|---|---|
| SteamVRLinuxFixes switch (`DISABLE_STEAMVR_LINUX_FIXES`, DriverKit's LINUX_FIXES) | Same code as on Linux: sets a variable nothing on Windows reads |
| SteamVR async reprojection (`enableLinuxVulkanAsync`, DriverKit's ASYNC) | Not written, as SteamVR's Windows programs don't have the name; one log line when it's on |
| Watching SteamVR's transfer buffer (`ovrn_ring_log.hpp`) | Works, but SteamVR's Windows compositor has neither the message nor the abort it looks for, so it finds nothing |
| Theater screen watcher (`ovrn_theater_screen.hpp`, reads `/proc`) | Built, never used: only the gamepad asks it |
| Direct mode's own parts (`ovrn_steamvr_sync.hpp`, `ovrn_vk_wait.hpp`, `ovrn_xr_link.h`, `ovrn_frame_recorder.hpp`) | Not built, with direct mode |
| Recolor (`XRT_FEATURE_RECOLOR_CAMERA`, off by default) | Can't be turned on in an MSVC build yet: it uses GCC's weak symbols |

## SteamVR's unpublished interfaces

`IVRBlockQueue_005` and `IVRPaths_001` are how the plugin gives SteamVR the camera pictures it draws Room View from, and
how it reads the playspace after you draw it. Their use was worked out with SteamVR on Linux, so they are off here until
they have been checked. While they are off:

- Room View may stay without a picture (the published camera interface is still offered, without a capture time);
- **a playspace drawn in SteamVR isn't saved by the plugin**, so it is not put back in the next session;
- each session starts with the plugin's default 2 x 2 m square, not with a room drawn earlier for another headset driver
  (as on Linux until the room is recognised, which needs a saved playspace).

`STEAMVR_INTERNAL=1` in `%LOCALAPPDATA%\PSVR2-DriverKit\settings.conf`, or `OVRN_STEAMVR_INTERNAL=1`, turns them on.
Both names are in the Windows `vrserver.exe`, and the layouts used here came from PSVR2Toolkit, a Windows program.

## Finding the headset's display

SteamVR on Windows looks for the display by the numbers in its EDID. The plugin gives them
(`Prop_EdidVendorID_Int32`, `Prop_EdidProductID_Int32`), read from the EDID Windows has of the display, now or from
earlier. Without one it gives the PS VR2's known numbers, `Vid=0xD94D Pid=0xC207`. The log says which.

## Files

| Linux | Windows |
|---|---|
| `$XDG_CONFIG_HOME` or `~/.config`, then `PSVR2-DriverKit/` or `monado/` | `%LOCALAPPDATA%\PSVR2-DriverKit\` and `%LOCALAPPDATA%\monado\` |
| `$XDG_CONFIG_HOME/openvr/openvrpaths.vrpath` | `%LOCALAPPDATA%\openvr\openvrpaths.vrpath` |
| `$XDG_RUNTIME_DIR/monado-room-command` | `%TEMP%\monado-room-command` (plain ASCII text) |

## Tests

`tests_ovrn_*`, `tests_hand_view` and `tests_xr_models`, plus two only for Windows: `tests_ovrn_windows` (EDID, struct
layout, replacing a file, timers) and `tests_ovrn_driver_windows`, which loads the DLL with a fake SteamVR.
`tests_ovrn_driver_windows.exe "[monado]"` does that with Monado's simulated headset too. It is hidden because Monado
asks Windows for the Sense controllers when it starts.
