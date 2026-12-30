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

## Features on Linux, macOS and Windows

macOS is a preview build, and on Windows 11 the driver has been used on one PC so far. The website says
[what each status means](https://mkooner.github.io/PSVR2-DriverKit/features/#what-the-statuses-mean).

<!-- features: written by "python3 site/build.py --docs" from site/features.json. Change that file, not this table. -->

| Feature | Linux | macOS (preview) | Windows 11 |
|---|---|---|---|
| **Games and apps** | | | |
| [SteamVR, with our own driver](psvr2-steamvr-linux.md) | Fully supported | Not supported | Supported with limitations. Used on one PC so far. |
| [OpenXR on Monado](psvr2-openxr-linux.md) | Fully supported | Supported in the preview | Supported with limitations. One game so far. |
| Windows VR games | Supported with limitations. Through Proton in SteamVR. OpenXR games on Monado are untested. | Supported in the preview. Through Wine, with DirectX 10, DirectX 11 or Vulkan. | Not needed. They run by themselves. |
| SteamVR games without SteamVR | Experimental. Off by default. You install Xrizer yourself. | Experimental. The app downloads Xrizer. | Not supported |
| [Settings for one app](per-app-render-size.md) | Fully supported | Supported in the preview | Not supported. Render size is the same for all apps. |
| **Headset** | | | |
| 6DoF head tracking | Fully supported | Supported in the preview | Supported with limitations |
| Lens correction | Fully supported | Supported in the preview | Supported with limitations |
| 90 and 120 Hz | Fully supported | Supported in the preview. If the Mac can send that rate. | Supported with limitations |
| Eye-distance dial and wear sensor | Fully supported | Supported in the preview | Implemented but untested |
| [Eye tracking](psvr2-eye-tracking.md) | Fully supported | Supported in the preview | Implemented but untested |
| Skipping what you can't see | Planned | Not supported | Not supported |
| **Sense controllers** | | | |
| [6DoF controller tracking](psvr2-sense-controllers.md) | Fully supported. Bright sunlight interrupts it. | Supported in the preview. Needs a USB 3 port. | Supported with limitations |
| Buttons, sticks and triggers | Fully supported | Supported in the preview | Supported with limitations |
| Vibration | Fully supported | Supported in the preview | Supported with limitations |
| Touch and finger sensors | Fully supported | Supported in the preview | Implemented but untested |
| Adaptive triggers | Not supported. Only a simple on/off force for OpenXR apps that ask for it, untested. | Not supported | Not supported |
| Layouts for older SteamVR games | Fully supported | Not supported | Implemented but untested |
| Gamepad for flat games | Experimental. New, off by default. | Not supported | Not supported |
| **Hands, room and desktop** | | | |
| [Hand tracking](../README.md#hand-tracking) | Supported with limitations. Best in a clear, well-lit space. | Supported in the preview. Off by default. | Supported with limitations. Best in a clear, well-lit space. |
| [Room View in SteamVR](psvr2-passthrough.md) | Fully supported. Not on Intel Arc. | Not supported | Supported with limitations |
| [Passthrough on Monado](psvr2-passthrough.md#monado) | Fully supported. Off by default. Used with WayVR. | Supported in the preview. On by default. | Experimental. New, on by default. |
| [Colour passthrough](psvr2-passthrough.md#recolor-camera-experimental-linux) | Experimental. Off by default. | Not supported | Not supported |
| Room setup in the headset | Fully supported | Not supported | Supported with limitations |
| Finding your saved play area | Experimental | Not supported | Experimental |
| [Desktop in VR](psvr2-wayland.md#your-desktop-inside-vr-wayvr) | Fully supported. Off by default. | Not supported | Not supported |

<!-- /features -->

## SteamVR and OpenXR on Linux

| Feature | SteamVR | OpenXR (Monado) | Good to know |
|---|---|---|---|
| Headset 6DoF tracking, lens correction, IPD dial | ✓ | ✓ | |
| Sense controllers 6DoF, all inputs, haptics | ✓ | ✓ | Tracking drops in bright sunlight |
| Finger skeleton from controller sensors | ✓ | – | |
| Eye tracking | ✓ | ✓ | |
| Room View passthrough, wall camera | ✓ | – | Not on Intel Arc |
| Camera passthrough on Monado (WayVR, over games) | – | ✓ | Off by default |
| Room setup in the headset | ✓ | – | |
| Bare-hand tracking | ✓ | ✓ | On by default in SteamVR, off on Monado; best in a clear area |
| Colour for the camera picture in mixed reality games (Recolor camera) | ✓ | ✓ | Experimental, off by default |
| Desktop in VR (WayVR) | ✓ | ✓ | |
| Async reprojection | GPU-dependent | Monado's own | Not on Intel Arc |

## macOS

A preview build (early access), since version 0.7.

| | Status |
|---|---|
| Macs | M4 chip or newer, macOS 15 or newer |
| Picture | USB-C with DisplayPort 1.4 output; the Mac has to send 4000 × 2040 at 90 Hz. The MacBook Neo can't: it runs the app with the simulated headset |
| Cameras (hand and controller tracking) | Another port with USB 3 |
| PC VR games: DirectX 10 and 11, Vulkan | Supported in the preview |
| Games in Alloy | Supported in the preview; open Alloy from our app |
| CrossOver | Opens from our app; if a game doesn't reach the headset, start its `.exe` in our app |
| SteamVR games through Xrizer | Experimental |
| DirectX 12, OpenGL, games with anti-cheat | Not supported in VR |
| Head tracking, Sense controllers, hand and eye tracking, passthrough | Supported in the preview, the same driver as on Linux |
| SteamVR, WayVR, Recolor camera, gamepad for flat games | Not supported |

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
