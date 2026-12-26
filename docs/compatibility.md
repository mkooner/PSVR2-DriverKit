# PSVR2 compatibility on Linux and Windows: hardware, GPUs, distributions and features

What PSVR2-DriverKit supports. "Works" means people use it; "expected" means it should work but hasn't been tried yet.
Everything here is about Linux, except [Windows 11](#windows-11).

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

[Troubleshooting](troubleshooting.md) · [FAQ](faq.md)
