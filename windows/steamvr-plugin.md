# The SteamVR plugin on Windows

`driver_monado_psvr2.dll` is the same plugin as on Linux: one code base, with Windows code in guards or in `*_windows`
files. Built with `windows/build-driver.ps1 -SteamVRPlugin` into
`<build>\steamvr-monado-psvr2\bin\win64\`, with the DLLs it needs next to it.

**State: builds, links and passes its offline tests. It has not run in SteamVR on Windows yet.**
Only one program can use the headset at a time: this plugin, `monado-service.exe`, or Sony's plugin.

## Off on Windows

Each says so in SteamVR's log (`vrserver.txt`, lines starting with `ovrn:` or `Room:`) unless noted.

| Off | What you lose | What a Windows version would take |
|---|---|---|
| **Our layer in SteamVR's compositor** (`display_mode_order_layer.c` and the files built with it) | Nothing known: it repairs SteamVR's Vulkan compositor on Linux (frames paced at 90 Hz on a 120 Hz panel, dashboard panels that vanish or crash it, Room View in driver direct mode). Its measuring tools go too: the Room View capture and the count of new pictures per second | Only if the same faults show up on Windows. SteamVR's compositor there is a different program (D3D11), so it would be new work, not a port |
| **Theater feed** (`theater_*.c`) | Flat games on Steam's theater screen run at Steam's own rate instead of the game's | A new capture path (Windows.Graphics.Capture) and a way into SteamVR's compositor |
| **Driver direct mode** (`ovrn_direct_mode.hpp`; off by default on Linux too) | SteamVR's compositor always shows the picture. No Monado compositor in SteamVR, so no recolored cameras in mixed reality games and no passthrough behind OpenXR games. Turned on in DriverKit, it is ignored and the log says so | An implementation of the same OpenVR interface with D3D11 shared textures, plus a way for Monado's compositor to own the headset's display, which is an open problem on Windows |
| **Theater gamepad** (`ovrn_gamepad.hpp`) | The Sense controllers don't act as an Xbox gamepad for flat games on the theater screen | Windows can't make a virtual gamepad without another driver installed (ViGEmBus is the usual one, no longer developed). It also needs the theater feed's signal that a flat game is showing |
| **Disconnecting the controllers when SteamVR closes** (`ovrn_bluetooth.cpp`, BlueZ) | The Sense controllers stay connected after SteamVR closes | A small Windows implementation with the Bluetooth API. Also missing in `monado-service.exe`, which shares the file |
| **Hands and controllers over WayVR** (`psvr2-xr-models`, `xr_main.cpp`) | Nothing on Windows: WayVR is a Linux program. Not built (a line at configure time, none in SteamVR's log) | Nothing to port to |
| **SteamVR's unpublished interfaces and camera clock** (`ovrn_steamvr_internal.hpp`) | See below | A check in SteamVR with the headset |
| **Recolor** (`XRT_FEATURE_RECOLOR_CAMERA`, off by default on Linux too) | No coloured camera picture. Don't turn it on for an MSVC build: it uses GCC's weak symbols | A Windows form of the weak symbols and of its helper program |
| **SteamVR's Linux switches** (SteamVRLinuxFixes layer, `enableLinuxVulkanAsync`) | Nothing: SteamVR on Windows has neither | Nothing to port to |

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
