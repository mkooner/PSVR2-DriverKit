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
| Eye gaze (`XR_EXT_eye_gaze_interaction`) | Works, no per-user calibration |
| Bare-hand tracking | Experimental (driver compiled with hand tracking) |
| Camera passthrough (WayVR, over games, alpha-blending apps) | Experimental, off by default. See [passthrough](psvr2-passthrough.md#monado-experimental) |

## Run an OpenXR app

**From DriverKit:** Launcher tab → **Start monado-service**, then **Launch app** and pick the app.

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
- Passthrough is experimental and off by default; `XR_FB_passthrough` isn't supported.

[Installation](psvr2-installation.md) · [SteamVR](psvr2-steamvr-linux.md) · [Troubleshooting](troubleshooting.md)
