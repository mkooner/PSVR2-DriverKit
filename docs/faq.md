# PSVR2 on Linux: frequently asked questions

Repository: <https://github.com/mkooner/PSVR2-DriverKit>

### Does the PlayStation VR2 work on Linux?
Yes. PSVR2-DriverKit runs the headset and the Sense controllers natively on Linux, with SteamVR and with OpenXR apps
on Monado. See [what works](compatibility.md).

### Do I need Windows, Wine or Sony's PC driver?
No. The driver is native Linux code: Monado's PS VR2 drivers plus our own SteamVR driver. Sony's **PC adapter** is
still needed to connect the headset. Sony's free **PlayStation VR2 App** is optional: when installed, its controller
models and icons are copied so SteamVR shows the real controllers.

### Do the Sense controllers have 6DoF tracking?
Yes. The headset's cameras track the controllers' LEDs, fused with their motion sensors. All inputs, the touch
sensors and haptics work too. See [Sense controllers](psvr2-sense-controllers.md).

### Does eye tracking work?
Yes, in SteamVR (its eye-tracking input) and in OpenXR (`XR_EXT_eye_gaze_interaction`). Calibrate eyes
in DriverKit's Settings tab fits it to your own eyes. See [eye tracking](psvr2-eye-tracking.md).

### Is there passthrough?
In SteamVR: Room View and the camera near your play-area walls. On Monado: your room behind WayVR or over a game
(off by default). See [passthrough](psvr2-passthrough.md).

### Does it work on Wayland?
Yes, on desktops with DRM leasing, such as GNOME, KDE Plasma and niri. See [Wayland](psvr2-wayland.md).

### Can I play Windows VR games?
Yes, through Proton and SteamVR, if the game supports OpenVR or OpenXR. UMU-Proton works best for VR.

### Which GPUs work?
NVIDIA and AMD cards work. Intel Arc runs, without async reprojection. See [compatibility](compatibility.md).

### Is hand tracking supported?
Yes: bare-hand tracking with the headset's cameras (Monado's Mercury tracker and MediaPipe's hand model) while a
controller is off. Compiled in and on by default in SteamVR; turn it off in DriverKit's Settings tab. Known
limitations: background clutter (shelves, cables, busy patterns) and background noise (people or things moving behind
you, flickering lights, a dim room's grainy camera picture) make it less reliable, so use a clear, well-lit area.

### How is this different from other PS VR2 Linux projects?
See the [project comparison](PROJECT_COMPARISON.md).

### Is it free?
Yes. It's under the Boost Software License 1.0, like Monado, except for the hand tracking parts from Meta's UmeTrack:
those are CC BY-NC 4.0, for non-commercial use only.

### How do I report a problem?
[Open an issue](https://github.com/mkooner/PSVR2-DriverKit/issues/new/choose) and attach your
logs (required; the form says where they are). See [troubleshooting](troubleshooting.md#getting-logs).
