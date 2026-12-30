# PSVR2 with OpenXR on Linux (Monado, without SteamVR)

PSVR2-DriverKit's `monado/` directory is a fork of [Monado](https://monado.freedesktop.org/), the open-source OpenXR
runtime, with this project's PS VR2 headset and Sense controller drivers. Native Linux OpenXR apps can run on it
directly through `monado-service`, without SteamVR.

On macOS and Windows 11 it's the same service, for games started from DriverKit: see installing it on
[macOS](psvr2-installation.md#macos) and on [Windows](psvr2-installation.md#windows-11). This page is about Linux.

Repository: <https://github.com/mkooner/PSVR2-DriverKit>

## What OpenXR apps get

| | Status |
|---|---|
| Headset 6DoF tracking, distortion, IPD | Stable |
| Sense controllers: 6DoF, inputs, haptics | Stable |
| Eye gaze (`XR_EXT_eye_gaze_interaction`) | Stable |
| Bare-hand tracking | Works, off by default (driver compiled with hand tracking) |
| Camera passthrough (WayVR, over games, alpha-blending apps) | Works, off by default. See [passthrough](psvr2-passthrough.md#monado) |

## Run an OpenXR app

**From DriverKit:** Launcher tab → **Start Monado OpenXR**, then pick the app with **Browse...**, or drop it
on the tab, and press **Launch app**. OpenXR games started from Steam find it too: while it runs it is the system's active
OpenXR runtime (put back when it stops).

**Settings for one app:** **App Settings**, next to Stop app, gives an app its own render size, which goes before the Render
size slider, and the arguments Launch app starts it with. Add apps by dropping them in or with Browse..., then press
**Save**. A new size is used the next time the app starts. Windows games (`.exe`) work too, also when Steam starts them; set
their arguments where you start them.

**OpenVR (SteamVR) games on Monado:** these need [Xrizer](https://github.com/Supreeeme/xrizer), which runs OpenVR
games on an OpenXR runtime. Install it, then in the Launcher tab click **Detect Xrizer** and check **Use Xrizer**
(off by default; it can only be checked once Xrizer is found). While Monado OpenXR runs, Xrizer is then first in
OpenVR's runtime list (`~/.config/openvr/openvrpaths.vrpath`), so those games start on Monado from Steam with no
launch options; the list is put back as it was when Monado stops. Detect Xrizer looks in OpenVR's runtime list,
`VR_OVERRIDE`, the usual install folders and a cargo build's `target/release` or `target/debug`, and searches the
home folder for a folder named like Xrizer (the release zip unpacked anywhere).

**Windows OpenXR games (Proton) on Monado:** start them from Steam as usual while Monado OpenXR runs, with any Proton.
Valve's Proton, and builds based on it such as proton-cachyos, turns on its OpenXR support only after its VR setup has had
answers from an OpenVR runtime, and with only Monado running nothing answered: the game found no OpenXR runtime. While
Monado OpenXR runs, DriverKit puts its Proton VR setup (`proton-vr-setup` in the build folder) first in OpenVR's runtime
list. It answers only those setup questions, so Proton then hands the game to Monado. It runs no OpenVR games; those need
Xrizer, which is used instead when **Use Xrizer** is on. GE-Proton and UMU-Proton reach Monado without it, through a change
of their own. The list is put back as it was when Monado stops. New, not confirmed with a headset yet: tell us how it goes.

**From a terminal:**
```
~/.local/share/PSVR2-DriverKit/kit/launch-openxr.sh /path/to/openxr-app [arguments]
```
The script checks that nothing else holds the headset (SteamVR, another monado-service), starts our
`monado-service`, and runs the app with `XR_RUNTIME_JSON` pointing at our build's runtime manifest. It stops the
service when the app exits and keeps the log in `logs/`.

**When monado-service stops**, the Sense controllers are disconnected and turn off, as when SteamVR closes. Press their PS
buttons to use them again. If the service is killed or crashes, they stay on.

**By hand:** start `monado-service` from the build, then run the app with
`XR_RUNTIME_JSON=<build>/openxr_monado-dev.json`.

## SteamVR or Monado?

- **SteamVR:** SteamVR games, Windows games through Proton, Room View and the wall camera, SteamVR's room setup.
- **Monado:** native Linux OpenXR apps and Windows OpenXR games through Proton, without SteamVR.

Only one of them can use the headset at a time.

## Limitations

- OpenXR apps and games only. OpenVR (SteamVR) games need Xrizer, or SteamVR.
- Passthrough is off by default; `XR_FB_passthrough` isn't supported.

[Installation](psvr2-installation.md) · [SteamVR](psvr2-steamvr-linux.md) · [Troubleshooting](troubleshooting.md)
