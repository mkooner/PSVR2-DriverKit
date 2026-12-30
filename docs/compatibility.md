# PSVR2 compatibility on Linux, macOS and Windows: hardware, GPUs, distributions and features

What PSVR2-DriverKit supports. "Works" means people use it; "expected" means it should work but hasn't been tried yet.
Everything here is about Linux, except [macOS](#macos) and [Windows 11](#windows-11).

Repository: <https://github.com/mkooner/PSVR2-DriverKit> · Doesn't work on yours?
[Bug report](https://github.com/mkooner/PSVR2-DriverKit/issues/new?template=bug_report.yml)

## Hardware

| Device | Status |
|---|---|
| PlayStation VR2 headset | Supported |
| Sony PS VR2 PC adapter | Required (DisplayPort + USB) |
| PS VR2 Sense controllers (Bluetooth) | Supported |
| Original PlayStation VR (PS4) | Not supported by this project (Monado has its own driver) |

## GPUs

| GPU | Status |
|---|---|
| NVIDIA | Works (RTX 4070 and RTX 5080, open kernel module) |
| AMD (Mesa RADV) | Works (RX 6800 and RX 9070 XT) |
| Intel Arc (Mesa ANV) | Works with limits (A750 and A770): **no async reprojection**; Room View can crash SteamVR's compositor, so set Headset cameras to `off` |

## Desktops

| Desktop | Status |
|---|---|
| GNOME Wayland | Works |
| KDE Plasma Wayland | Works |
| niri | Works |
| Sway, Hyprland | Expected (DRM leasing); untested |
| X11 | Works (new; not confirmed with a headset yet, [tell us how it goes](https://github.com/mkooner/PSVR2-DriverKit/issues/new/choose)) |

See [Wayland](psvr2-wayland.md).

## Distributions

`install-deps.sh` installs packages on Arch-based (pacman), Debian-based (apt) and Fedora-based (dnf) systems.
Used on CachyOS, Fedora and Bazzite. Hand tracking needs Debian 13, Ubuntu 25.04, Fedora 43 or newer, or an
Arch-based system (onnxruntime packages).

## Features on Linux

| Feature | SteamVR | OpenXR (Monado) | Status |
|---|---|---|---|
| Headset 6DoF tracking | ✓ | ✓ | Stable |
| Distortion correction, IPD dial | ✓ | ✓ | Stable |
| Sense controllers 6DoF | ✓ | ✓ | Stable (drops in bright sunlight) |
| Buttons, sticks, triggers, touch, finger distance | ✓ | ✓ | Stable |
| Haptics | ✓ | ✓ | Stable |
| Finger skeleton from controller sensors | ✓ | – | Stable |
| Eye tracking | ✓ | ✓ | Stable |
| Room View passthrough, wall camera | ✓ | – | Stable (not on Intel Arc) |
| Camera passthrough on Monado (WayVR, over games) | – | ✓ | Works, off by default |
| Room setup in the headset | ✓ | – | Stable |
| Bare-hand tracking | ✓ | ✓ | Works; on by default in SteamVR, off on Monado; best in a clear area |
| Colour for the camera picture in mixed reality games (Recolor camera) | ✓ | ✓ | Experimental, off by default |
| Desktop in VR (WayVR) | ✓ | ✓ | Stable |
| Async reprojection | GPU-dependent | Monado's own | Not on Intel Arc |

## macOS

A preview build (early access), since version 0.7.

| | Status |
|---|---|
| Macs | M4 chip or newer, macOS 15 or newer |
| Picture | USB-C with DisplayPort 1.4 output; the Mac has to send 4000 × 2040 at 90 Hz. The MacBook Neo can't: it runs the app with the simulated headset |
| Cameras (hand and controller tracking) | Another port with USB 3 |
| PC VR games: DirectX 10 and 11, Vulkan | Supported |
| Games in Alloy | Supported; open Alloy from our app |
| CrossOver | Opens from our app; if a game doesn't reach the headset, start its `.exe` in our app |
| SteamVR games through Xrizer | Experimental |
| DirectX 12, OpenGL, games with anti-cheat | Not in VR yet |
| Head tracking, Sense controllers, hand and eye tracking, passthrough | Supported, the same driver as on Linux |
| SteamVR, WayVR, Recolor camera, gamepad for flat games | Not available |

On macOS 15, DirectX games need another version of DXMT than the recommended one. See
[installing it on macOS](psvr2-installation.md#macos).

## Windows 11

Since version 0.6. Used on one PC so far, with an NVIDIA RTX 5080.

| | Status |
|---|---|
| NVIDIA | Works |
| AMD, Intel | Untested; [testers welcome](../windows/testing-amd-intel.md) |
| SteamVR: headset, both Sense controllers, hand tracking, Room View | Works |
| OpenXR games on Monado, without SteamVR | Works; one game so far |
| Camera passthrough and sky on Monado | New, on by default, little tested so far |
| Calibrate eyes | Not tried with a headset yet |
| Recolor camera, gamepad for flat games, Xrizer, WayVR, Direct mode in SteamVR | Not available yet |

You need Sony's PlayStation VR2 App from Steam there: it brings the headset's USB driver. See
[installing it on Windows 11](psvr2-installation.md#windows-11).

[Troubleshooting](troubleshooting.md) · [FAQ](faq.md)
