# PSVR2 eye tracking on Linux

PSVR2-DriverKit reads the PlayStation VR2's built-in eye tracking and passes it on, both to SteamVR games and to
OpenXR apps on Monado.

It's also in the macOS preview build, for OpenXR apps, and in the Windows 11 version, where nobody has confirmed it yet. See
[compatibility](compatibility.md#features-on-linux-macos-and-windows).

Repository: <https://github.com/mkooner/PSVR2-DriverKit>

## Where gaze goes

| Runtime | Interface | Status |
|---|---|---|
| SteamVR | SteamVR's eye-tracking input on the headset | Stable |
| OpenXR (Monado) | `XR_EXT_eye_gaze_interaction` | Stable |

No setup is needed: it's on whenever the driver runs. Apps and games have to support eye tracking themselves, for
example for foveated rendering or eye contact on avatars.

To fit it to your own eyes, use **Calibrate eyes** in DriverKit's Settings tab. It's optional and takes about 30 seconds.

## Limitations

- Only apps that read SteamVR's or OpenXR's eye-gaze input use it.

[SteamVR](psvr2-steamvr-linux.md) · [OpenXR](psvr2-openxr-linux.md) · [Compatibility](compatibility.md)
