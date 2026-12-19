# PSVR2 with OpenXR on Linux (Monado, without SteamVR)

PSVR2-DriverKit's `monado/` directory is a fork of [Monado](https://monado.freedesktop.org/), the open-source OpenXR
runtime, with this project's PS VR2 headset and Sense controller drivers. Native Linux OpenXR apps can run on it
directly through `monado-service`, without SteamVR.

Repository: <https://github.com/mkooner/PSVR2-DriverKit>

## What OpenXR apps get

| | Status |
|---|---|
| Headset 6DoF tracking, distortion, IPD | Stable |
| Sense controllers: 6DoF, inputs, haptics | Stable |
| Eye gaze (`XR_EXT_eye_gaze_interaction`) | Stable |
| Bare-hand tracking | Works (driver compiled with hand tracking) |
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
- **Monado:** native Linux OpenXR apps without SteamVR, for example development or testing.

Only one of them can use the headset at a time.

## Limitations

- Native Linux OpenXR apps only. Windows games run through Proton and SteamVR instead.
- Passthrough is off by default; `XR_FB_passthrough` isn't supported.

[Installation](psvr2-installation.md) · [SteamVR](psvr2-steamvr-linux.md) · [Troubleshooting](troubleshooting.md)
