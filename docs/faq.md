# PSVR2 on Linux: frequently asked questions

Repository: <https://github.com/mkooner/PSVR2-DriverKit>

### Does the PlayStation VR2 work on Linux?
Yes. PSVR2-DriverKit runs the headset and the Sense controllers natively on Linux, with SteamVR and with OpenXR apps
on Monado. See [what works](compatibility.md).

### Does it run on a Mac?
Yes, as a preview build (early access) since version 0.7: on Macs with an M4 chip or newer and macOS 15 or newer, with OpenXR and without SteamVR. For VR the Mac has
to send the headset 4000 × 2040 at 90 Hz. See [installing it on macOS](psvr2-installation.md#macos).

### Can I play PC VR games on a Mac?
You can start them from the app: download its Windows PCVR Tools, press Start Monado OpenXR, then pick the game's `.exe` under Direct
Windows Executable. Games in Alloy work too when you open Alloy from our app. DirectX 10, DirectX 11 and Vulkan games are supported;
DirectX 12, OpenGL and anti-cheat games don't work in VR yet. See [the steps](psvr2-installation.md#play-pc-vr-games).

### Does it run on Windows?
Yes, since version 0.6, on Windows 11 with an NVIDIA card: SteamVR games with both Sense controllers, and OpenXR games without
SteamVR. It's new there and has been used on one PC so far. AMD and Intel cards are untested; testers are welcome. See
[installing it on Windows 11](psvr2-installation.md#windows-11).

### Do I need Windows, Wine or Sony's PC driver on Linux?
No. The driver is native Linux code: Monado's PS VR2 drivers plus our own SteamVR driver. Sony's **PC adapter** is
still needed to connect the headset. Sony's free **PlayStation VR2 App** is optional: when installed, its controller
models and icons are copied so SteamVR shows the real controllers. On Windows you do need that app: it brings the headset's
USB driver.

### Do the Sense controllers have 6DoF tracking?
Yes. The headset's cameras track the controllers' LEDs, fused with their motion sensors. All inputs, the touch
sensors and haptics work too. See [Sense controllers](psvr2-sense-controllers.md).

### Does eye tracking work?
Yes, in SteamVR (its eye-tracking input) and in OpenXR (`XR_EXT_eye_gaze_interaction`). Calibrate eyes
in DriverKit's Settings tab fits it to your own eyes. See [eye tracking](psvr2-eye-tracking.md).

### Is there passthrough?
In SteamVR: Room View and the camera near your play-area walls. On Monado: your room behind WayVR or over a game
(off by default on Linux). See [passthrough](psvr2-passthrough.md).

### Does it work on Wayland?
Yes, on desktops with DRM leasing, such as GNOME, KDE Plasma and niri. See [Wayland](psvr2-wayland.md).

### Can I play Windows VR games on Linux?
Yes, through Proton and SteamVR, if the game supports OpenVR or OpenXR. UMU-Proton works best for VR.

### Which GPUs work?
On Linux, NVIDIA and AMD cards work, and Intel Arc runs, without async reprojection. On the Mac you need an M4 chip or newer. On Windows, only NVIDIA has been tried. See [compatibility](compatibility.md).

### Is hand tracking supported?
Yes: bare-hand tracking with the headset's cameras (Meta's UmeTrack, Monado's Mercury tracker and Google's MediaPipe) while
a controller is off. Included and on by default in SteamVR; turn it off in DriverKit's Settings tab. Since version 0.6 every
finger is followed in 3D, hands are lost or mixed up less often, and there are fewer false clicks. A hand can still slide off for a
moment and jump. Known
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
