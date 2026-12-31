# PSVR2 with SteamVR on Linux

PSVR2-DriverKit includes a native SteamVR driver for the PlayStation VR2 (`steamvr-monado-psvr2`). Once it's
registered, Steam starts SteamVR with the PS VR2 like any other headset, from the Library or from a VR game. The
SteamVR driver is built from Monado's PS VR2 and Sense drivers, and runs inside Steam's runtime container: the
libraries that container lacks are bundled with it.

On Windows 11 the same driver runs in SteamVR too: see [installing it there](psvr2-installation.md#windows-11). There's no
SteamVR on macOS: [games run on Monado there](psvr2-installation.md#macos). This page is about Linux.

Repository: <https://github.com/mkooner/PSVR2-DriverKit>

## Set it up

1. Install and compile with the [installation guide](psvr2-installation.md).
2. DriverKit → Compile Driver tab → **Register our driver**. This takes any other registered PS VR2 driver off
   SteamVR's list, because two drivers can't both run the headset.
3. **Turn on PS VR2 features** (once, SteamVR closed) for Room View and the wall camera.
4. Start SteamVR from Steam.

Or start it from DriverKit → Launcher → **Start SteamVR**. That runs `launch-steamvr.sh`, which first checks the
setup and reports in its pre-flight list: udev rules, controller Bluetooth connections, the high-priority GPU queue,
and whether another program holds the headset. It also collects and summarizes the logs when SteamVR exits.

## What SteamVR gets

- **The headset:** 6DoF tracking, lens distortion, the IPD from the dial, the wear sensor, and the function button
  (Room View). Eye tracking goes to SteamVR's eye-tracking input.
- **The Sense controllers:** 6DoF tracking, every button, stick, trigger and grip, the touch and finger-distance
  sensors, haptics, a hand skeleton for games that animate fingers, and the PS button for the dashboard.
- **Bindings:** PS VR2 input profiles, SteamVR dashboard bindings, and layouts for older games without SteamVR Input:
  shown as Oculus Touch by default, or Vive, Index or native PS VR2 (Settings → Legacy games' controllers).
- **Room setup in the headset:** draw your play area from the dashboard's Playspace menu.
- **Room View** and the camera view near the play-area walls. See [passthrough](psvr2-passthrough.md).

## Settings worth knowing

Refresh rate and render size are in the Launcher tab's **Headset Modes**, for SteamVR and Monado alike:

| Setting | Default | What it does |
|---|---|---|
| Refresh rate | 90 Hz | 90 or 120 Hz. SteamVR's own refresh rate is set to match. |
| Render size per eye | 100% | 50 to 200% of the panel's 2000×2040 per eye. Lower it on slower GPUs. SteamVR's own resolution is set to 100% so games get this size; a game's own resolution in SteamVR still applies. |

SteamVR uses a change from its next start. Monado uses a new render size for the next game you start, without a
restart (games already open keep theirs); a new refresh rate needs Monado restarted.

The others are in DriverKit's Settings tab. The SteamVR driver reads them when SteamVR starts:

| Setting | Default | What it does |
|---|---|---|
| Legacy games' controllers | touch | What games without SteamVR Input see: touch, vive, knuckles or native. |
| Headset cameras in SteamVR | on | `on`, `noimages` or `off` (for Intel Arc, see [troubleshooting](troubleshooting.md)). |
| Lighter camera picture | off | Half-size camera picture for slower PCs. |
| Hand tracking | on | While a controller is off. Needs a driver compiled with hand tracking (the default). |
| Hand tracking: rate | 60 fps | 30 fps uses less of the processor; fast hands are followed less exactly. |
| Hand tracking: cameras | 4 cameras | 4 cameras: the bottom pair does most of it, and the top pair joins in when a hand goes up and to the side. 2 cameras: only ever the bottom pair, as while passthrough is on; raised hands are lost sooner. |
| Sense controllers as a gamepad | off | Off: normal VR controllers everywhere; on Steam's theater screen the laser is the mouse and the trigger clicks. On: while a flat game is on that screen they're its gamepad, and click the dashboard's buttons only while the laser is on them; PS is always SteamVR's. Options is the menu button; hold L1 and R1 and move the right stick for the D-pad. The gamepad is only there while a flat game is on that screen; VR games always get the VR controllers. The two gamepads Linux itself makes of the controllers are hidden either way; that needs Set XR Hardware Rules pressed once (Compile Driver tab), then the controllers off and on. After changing this setting: restart SteamVR. |
| Start WayVR with SteamVR | off | Desktop in VR, see [Wayland](psvr2-wayland.md). |

## Windows games through Proton

Proton games that support OpenVR or OpenXR through SteamVR run as usual. For the best results in VR, use
[UMU-Proton](https://github.com/Open-Wine-Components/umu-proton). Start SteamVR first, then the game.

## Flat games in Steam's theater screen

Steam shows a non-VR game there at 30 pictures a second and holds the game itself to that. With our driver a 60 fps game runs
and shows at 60, up to the headset's refresh rate. This is for X11 games, which Proton games are by default; Wayland games stay
at Steam's 30. Tested on NVIDIA. To play them with the Sense controllers, see "Sense controllers as a gamepad" above.

## Limitations

- **Async reprojection** needs SteamVR's compositor to get a high-priority GPU queue: set DriverKit's
  GPU queue to High Priority. It isn't available on Intel Arc GPUs, so late frames there are shown again unreprojected.
- **SteamVR's own Desktop panel** in the dashboard is blank on Wayland
  ([SteamVR bug](https://github.com/ValveSoftware/SteamVR-for-Linux/issues/693)); see [Wayland](psvr2-wayland.md).
- The headset's own tracking resets once in the first 10–30 s, and the controllers take about 5 s to start tracking.

[Troubleshooting](troubleshooting.md) · [Compatibility](compatibility.md) · [FAQ](faq.md)
