# PSVR2-DriverKit – PlayStation VR2 Driver for Linux and Windows

**PSVR2-DriverKit is an open-source driver and management toolkit for the Sony PlayStation VR2 headset and Sense
controllers on Linux and, since version 0.6, Windows 11, based on [Monado](https://monado.freedesktop.org/).** It extends
Monado's PS VR2 headset and Sense controller drivers, and adds a native SteamVR driver built on them. It runs SteamVR games
and native OpenXR apps, with 6DoF headset and controller tracking, eye tracking, Room View passthrough and haptics. The
PSVR2-DriverKit app installs, registers and launches everything, and on Linux compiles it too.

On Linux everything runs as native Linux code: no Windows, Wine or Sony Windows driver underneath. On Windows it's the same
driver, ready-made; it's newer there and has been used on one PC so far. The same Monado-based PS VR2 and Sense drivers
serve both SteamVR games and native OpenXR apps.

**[Join our Discord server](https://discord.gg/hBH6unnwT)** to ask questions, get help or talk to us.

**[Download the latest release](https://github.com/mkooner/PSVR2-DriverKit/releases/latest)** ·
**[Website: PSVR2 driver documentation](https://mkooner.github.io/PSVR2-DriverKit/)** ·
[Installation guide](docs/psvr2-installation.md) · [Windows](#windows-11) · [Compatibility](docs/compatibility.md) ·
[Troubleshooting](docs/troubleshooting.md) · [Report a problem](https://github.com/mkooner/PSVR2-DriverKit/issues/new/choose)

![PSVR2-DriverKit, Compile Driver tab](docs/images/driverkit-compile.png)

## New in version 0.6

- **Windows 11:** SteamVR games with both Sense controllers, and OpenXR games without SteamVR, on NVIDIA cards. See
  [Windows 11](#windows-11).
- **Better hand tracking,** on Linux and Windows: every finger is followed in 3D, hands are lost or mixed up less often, and
  there are fewer false clicks. See [Hand tracking](#hand-tracking).
- **A steadier view:** positions that the headset itself marks as not tracked are left out, and a slow slide of its
  position is taken out again.
- **Controllers stay in place when you move your head.** They could go along with it by up to 3 cm.
- **Room recognition** needs less light and leaves your monitor out of the saved map. It's still experimental. **Draw your
  play area once more after updating:** a map saved by an older version has to be made again.

All changes: [release notes](https://github.com/mkooner/PSVR2-DriverKit/releases).

## Features

The table is for Linux. What works on Windows, and what isn't there yet, is under [Windows 11](#windows-11).

| Feature | Status |
|---|---|
| Native SteamVR driver, registered with Steam, runs in Steam's runtime container | Stable |
| OpenXR apps on Monado (`monado-service`) without SteamVR | Stable |
| Headset 6DoF tracking (the headset's inside-out tracking + our pose filter) | Stable |
| Lens distortion correction, IPD from the headset's dial, wear sensor | Stable |
| Sense controllers: 6DoF (camera LED tracking + motion sensors) | Stable (drops in bright sunlight) |
| Sense controllers: all buttons, sticks, triggers, capacitive touch, finger-distance sensors | Stable |
| Haptics | Stable |
| Hand skeleton from the controllers' touch and distance sensors | Stable |
| Room View passthrough and the camera near play-area walls (SteamVR) | Stable (not on Intel Arc) |
| Camera passthrough on Monado: your room behind WayVR or over a game | Works, off by default |
| Recolor camera: colour for the camera picture in Mixed Reality games | Experimental, off by default |
| Room setup in the headset (SteamVR Playspace menu) | Stable |
| Eye tracking (SteamVR and OpenXR `XR_EXT_eye_gaze_interaction`) | Stable |
| Bare-hand tracking (Meta's UmeTrack, Monado's Mercury, MediaPipe) | Works, on by default in SteamVR; best in a clear area |
| Your desktop in VR through [WayVR](https://github.com/wayvr-org/wayvr) | Stable, off by default |
| PSVR2-DriverKit app: install, compile, register, launch, settings, device status | Stable |

### Headset
- **6DoF head tracking** from the headset's own inside-out tracking, smoothed by our pose filter. Positions the headset marks
  as not tracked are left out, and a slow slide of its position is taken out.
- **Display:** distortion correction, IPD from the headset's dial.
- **Wear sensor:** SteamVR knows when the headset is on your head.
- **Function button** (under the visor): opens Room View in SteamVR; on Monado with WayVR, switches camera passthrough.
- **Passthrough cameras:** Room View in SteamVR, the full camera picture; the camera view near your play-area walls.
- **Eye tracking:** for OpenXR apps (`XR_EXT_eye_gaze_interaction`) and for SteamVR games (SteamVR's eye-tracking
  input). Calibrate eyes in DriverKit's Settings tab fits it to your own eyes. See [eye tracking](docs/psvr2-eye-tracking.md).

### Sense controllers
- **6DoF tracking:** the controllers' LEDs, tracked by the headset's cameras, fused with their motion sensors.
- **Every input:** all buttons, sticks, triggers and the grip; the touch sensors on the trigger, grip, stick and face
  buttons; the finger-distance sensors.
- **Haptics.**
- **Finger tracking:** a hand skeleton driven by the Sense's touch and distance sensors, for games that animate hands.
- **PS button:** opens the SteamVR dashboard. See [Sense controllers](docs/psvr2-sense-controllers.md).

### Hand tracking
- **Bare-hand tracking** with the headset's cameras while a Sense controller is off: Monado's Mercury finds the hands,
  Meta's UmeTrack follows them and their fingers in 3D, MediaPipe checks them and reads the gestures. The two bottom cameras
  do most of it; the top two join in when a hand goes up and to the side, except while the camera picture is shown (Room View,
  passthrough). On by default in SteamVR, off by default on Monado; DriverKit's Settings tab switches it. It uses several
  CPU cores while it runs.
- **Better since 0.6,** on Linux and Windows:
  - Hands are followed better in a dim room.
  - Hands low in front of you or out to the side are no longer cut off.
  - When the driver is in doubt, it holds a hand in its place for a moment instead of letting it fly off.
  - Left and right are mixed up less, and a fist is lost less often.
  - A lost hand is looked for in more places, and the other hand goes on undisturbed meanwhile.
  - Hands shake less, and their distance is more accurate.
  - Fewer false clicks, and pinching with one finger after another counts as separate clicks.
- **Rate and cameras** (Settings tab): 60 or 30 pictures a second, four cameras or two. Less of either saves CPU time.
- **Finger tracking** in SteamVR games: a pinch (the thumb on any finger) as the trigger, a closed hand as the grip.
  The headset's button opens the dashboard, where the index pinch clicks.
- On Linux it's compiled in by default (Compile Hand Tracking on DriverKit's Compile Driver tab); a distribution without
  onnxruntime gets the driver without it. On Windows it's always included.
- **Known limitations:** background clutter and background noise make tracking less reliable. Clutter (shelves,
  cables, plants, busy patterns) behind or around your hands can be mistaken for fingers or hide where a hand ends;
  noise (people or things moving behind you, flickering lights, a dim room's grainy camera picture) confuses it too.
  Use a clear, well-lit area with a plain background for the best results. Hands can also be lost in very fast
  movements or at the edge of the cameras' view. A hand can still slide off for a moment and jump; we don't know the cause yet.

### Recolor camera (experimental, Linux)
- **Colour for the camera picture in Mixed Reality games:** an AI model (DDColor-Tiny) colours the headset's
  black-and-white camera picture for games that show your room behind or around them. It isn't used for the default
  passthrough (SteamVR's Room View, the room behind WayVR).
- **Any GPU:** the model runs on your graphics card through ONNX Runtime's WebGPU plugin (Vulkan), on AMD, Intel or
  NVIDIA, x86_64 only.
- **Off by default:** tick Compile Camera Recolor on DriverKit's Compile Driver tab, press Install dependencies (it also
  downloads ONNX Runtime, the WebGPU plugin and the model into `~/.local/share/PSVR2-DriverKit/recolor`, about 290 MB,
  each checked against its SHA-256), compile, then turn on Recolor camera in the Settings tab. In SteamVR it needs
  Direct mode on.

### SteamVR integration
- **A native SteamVR driver.** Registered with Steam, so Steam starts SteamVR with it like any headset, from the
  Library or from a game.
- **Runs inside Steam's runtime container.** The libraries Steam's runtime lacks are bundled with the driver.
- **PS VR2 input profiles and bindings:** Sense controller bindings for SteamVR and for older games.
- **Room setup in the headset:** draw your play area from the dashboard's Playspace menu, like Steam Frame.
- **Room View and the wall camera,** switched on with one button in DriverKit.
- **Flat games in Steam's theater screen at their own frame rate:** Steam shows a non-VR game there at 30 pictures a second
  and holds the game itself to that; here a 60 fps game runs and shows at 60, up to the headset's refresh rate. For X11
  games, which Proton games are by default; Wayland games stay at Steam's 30. Tested on NVIDIA.
- **The Sense controllers as one gamepad for flat games** on that screen, off by default (Settings tab). Off, they're normal
  VR controllers there too: the laser is the mouse and the trigger clicks. On, they play the flat game, and click the
  dashboard's buttons only while the laser is on them: both sticks, all buttons, L2/R2 as analog triggers, Options as the menu button (Start), Create as Back;
  hold L1 and R1 and move the right stick for the D-pad. The gamepad is only there while a flat game is on that screen; VR
  games always get the VR controllers. Press Set XR Hardware Rules once after updating (it asks for your
  password); after that turning it on or off needs none, only PS on both controllers and a restart of SteamVR.
- **The PS VR2 and Sense controller models and icons** in SteamVR, when Sony's PlayStation VR2 App is installed (see
  the install guide).

### Desktop in VR (with WayVR)
- **Your Linux desktop inside SteamVR,** on Wayland and X11, through
  [WayVR](https://github.com/wayvr-org/wayvr), a separate overlay program you install yourself (Arch: the AUR package
  `wayvr`; other distributions: its AppImage in `~/Applications`). It isn't part of this repository.
- **Sense controller bindings for WayVR come with the driver:** Options (right controller) shows or hides its overlays,
  L2/R2 click (touch shows the pointer), L1/R1 grab (move; grab + trigger + stick resizes), the sticks scroll, and
  touching Triangle/Circle or Square/Cross while clicking gives a right or middle click.
- **Started with SteamVR:** turn on Start WayVR with SteamVR in DriverKit's Settings tab. DriverKit then starts WayVR
  once SteamVR's compositor runs, restarts it if it stops unexpectedly, and stops it after SteamVR. Close SteamVR's
  dashboard (PS button), then press Options (right controller). The first time, your desktop asks which screen to share.
- **Works with SteamVR or Monado.** For Monado: Settings → Monado section → Start WayVR with monado-service starts
  WayVR on our OpenXR runtime with monado-service.

### OpenXR with Monado
- **Native OpenXR apps run directly on Monado's runtime** (monado-service), without SteamVR. See
  [OpenXR on Linux](docs/psvr2-openxr-linux.md).

### PSVR2-DriverKit app
- **Compile Driver tab:** installs the build packages, downloads this repository and builds everything into one
  folder. It can also register the driver with SteamVR, turn on SteamVR's camera features, and set SteamVR's
  GPU queue priority.
- **Launcher tab:** start and stop SteamVR with the driver; set the play area; start Monado OpenXR and launch
  OpenXR apps, with Xrizer for OpenVR (SteamVR) games if you have it. App Settings gives an app a render size of its own.
- **Settings tab:** driver options.
- **Device status:** headset and controllers.
- **On Windows** a Driver tab takes the place of Compile Driver: nothing has to be compiled there.

## Supported hardware

- **PlayStation VR2 headset** with **Sony's PS VR2 PC adapter** (DisplayPort + USB).
- **PS VR2 Sense controllers** over Bluetooth.
- A Linux PC with a free DisplayPort output. GPUs: NVIDIA and AMD work; Intel Arc runs with limits. See
  the [compatibility matrix](docs/compatibility.md).
- Or a Windows 11 PC with an NVIDIA card and a free DisplayPort output. AMD and Intel cards are untested there.

## Compatibility

| | Status |
|---|---|
| SteamVR on Linux (native Steam, not Flatpak or Snap) | Supported |
| Monado / OpenXR | Supported (this repository's fork) |
| GNOME, KDE Plasma and niri on Wayland | Works |
| X11 | Works (new; not confirmed with a headset yet, [tell us how it goes](https://github.com/mkooner/PSVR2-DriverKit/issues/new/choose)) |
| Sway / Hyprland Wayland | Expected (DRM leasing); untested |
| Arch-, Debian-, Fedora-based distributions | Automatic package install; used on CachyOS, Fedora and Bazzite |
| NVIDIA on Linux | Works |
| Intel Arc on Linux | Runs; no async reprojection; Room View can crash SteamVR (set Headset cameras to `off`) |
| AMD on Linux | Works |
| Windows 11 with an NVIDIA card | Works; used on one PC so far (RTX 5080). See [Windows 11](#windows-11) |
| Windows 11 with an AMD or Intel card | Untested, testers welcome |

Full details: [docs/compatibility.md](docs/compatibility.md).

## Installation

These are the steps for Linux; for Windows see [Windows 11](#windows-11). Full guide for both:
[docs/psvr2-installation.md](docs/psvr2-installation.md).

### What you need
- **A Linux PC with Steam and SteamVR installed.** Run SteamVR once so it creates its settings.
- **The PS VR2 connected through Sony's PC adapter.**
- **Recommended: Sony's PlayStation VR2 App from Steam** (free). The driver uses its Sense controller models and PS VR2
  icons, so SteamVR shows the real controllers instead of generic ones. Sony's files aren't in this repository: the
  compile step copies them from your Steam library, so **install the app before compiling** (or compile again after
  installing it). Without it everything works, but SteamVR shows other controllers and generic icons.

### Quick start with the AppImage
1. Download `PSVR2-DriverKit-x86_64-<version>.AppImage` from the
   [latest release](https://github.com/mkooner/PSVR2-DriverKit/releases/latest), then
   `chmod +x PSVR2-DriverKit-*.AppImage` and run it.
2. Continue at step 3 below.

### Steps (from source)
1. **Get the repository and install the build packages:**
   ```
   git clone https://github.com/mkooner/PSVR2-DriverKit.git
   cd PSVR2-DriverKit && ./install-deps.sh
   ```
   `install-deps.sh` finds your package manager (Arch based: pacman, Debian based: apt, Fedora based: dnf) and asks for
   your password. `--no-hand-tracking` leaves out the hand tracking's packages. It also installs our copy
   of Monado's [xr-hardware](https://gitlab.freedesktop.org/monado/utilities/xr-hardware) udev rules
   (`udev/70-xrhardware.rules`) as `/etc/udev/rules.d/70-xrhardware.rules` and reloads udev: without them only root
   can open the headset and the Sense controllers, and the controllers aren't found.
2. **Build the DriverKit app once from source:**
   ```
   cd launcher-gui && cargo build --release
   ./target/release/PSVR2-DriverKit
   ```
3. **Compile Driver tab → Compile Driver.** (With the AppImage, press **Install dependencies** first.)
   - **Hand tracking:** compiled in by default (Install dependencies adds OpenCV and onnxruntime; the
     driver gets several hundred MB bigger). Needs Debian 13, Ubuntu 25.04, Fedora 43 or newer, or an Arch based system;
     elsewhere the driver is built without it. Untick Compile Hand Tracking to leave it out.
   - **Recolor (experimental):** off by default. Tick Compile Camera Recolor, press Install dependencies (it also downloads
     ONNX Runtime, its WebGPU plugin and the model, about 290 MB, into your home folder), then Compile Driver. Runs on any
     GPU with a Vulkan driver; for Mixed Reality games, not the default passthrough.
   - **Where it installs:** by default `~/.local/share/PSVR2-DriverKit`. Choose another folder with Browse.
   - **What it builds:** it downloads the latest version of this repository and builds the SteamVR driver,
     monado-service, the launch scripts and tools, and a new copy of DriverKit, all into that folder. A progress bar
     shows the build.
   - **What happens after:** everything uses the new build, and the new DriverKit is in `<install folder>/kit`. Use
     that one from now on; compiling again later updates it.
4. **Register our driver** (same tab). From now on Steam starts SteamVR with the PS VR2 driver. Unregister removes only
   our driver.
5. **Turn on PS VR2 features** (same tab), once, with SteamVR closed. This switches on SteamVR's camera features for the
   PS VR2: Room View with the full camera picture, and the camera near your play-area walls. Undo puts your previous
   settings back.
6. **Start SteamVR from Steam** (or start a VR game). On the first start, set up your room from the dashboard's
   Playspace menu.

## Windows 11

Since version 0.6 the same driver also runs on Windows 11. It's new there: it has been used on one PC so far, with an NVIDIA
RTX 5080.

| | Status |
|---|---|
| SteamVR games with our driver, both Sense controllers, Room View | Works on NVIDIA |
| OpenXR games on our own service (`monado-service`), without SteamVR | Works on NVIDIA; one game so far. Going back to SteamVR afterwards has worked, but was tried only once |
| Bare-hand tracking | Works, with the [limits](#hand-tracking) above |
| Camera passthrough and a sky on our own service, without WayVR | New, on by default, little tested so far |
| Setup program | New; so far only the unpacked package has been used with a headset |
| AMD and Intel cards | Never tried with a PS VR2; [testers welcome](windows/testing-amd-intel.md) |

**What you need**
- Windows 11, an NVIDIA graphics card with a free DisplayPort output, and Bluetooth.
- The PS VR2 on Sony's PC adapter, and both Sense controllers.
- Sony's PlayStation VR2 App from Steam (free): it brings the headset's USB driver. For SteamVR games, SteamVR too.

**Install**
1. Install Sony's PlayStation VR2 App from Steam, and pair both Sense controllers in Windows' Bluetooth settings.
2. Download one of these from the [latest release](https://github.com/mkooner/PSVR2-DriverKit/releases/latest):
   - `PSVR2-DriverKit-<version>-setup.exe`, the setup program. It also registers our driver with SteamVR and switches Sony's
     off there; uninstalling puts it back. Close SteamVR first.
   - `PSVR2-DriverKit-<version>-windows-x64.zip`, to use without installing. Unpack all of it into one folder and keep
     everything in it together.
3. Open DriverKit (from the zip: `PSVR2-DriverKit.exe`). Its **Driver** tab says if something is missing.
4. Press **Start SteamVR** on the Launcher tab. With the zip our driver is used for that session only, and Sony's is back
   afterwards; **Register our driver** (Driver tab) makes it stay, so that you can start SteamVR from Steam.
5. To play an OpenXR game without SteamVR: close SteamVR, press **Start Monado OpenXR**, choose the game, then
   **Launch app**.

**Windows will probably warn you** when you open the setup or the app, because they aren't signed. Download them only from
this repository's releases page; the release notes have each file's SHA-256 to compare.

**Not on Windows yet:** Recolor camera, the Sense controllers as a gamepad for flat games, flat games at their own frame rate
in Steam's theater screen, SteamVR games on Monado (Xrizer), a render size for one app, WayVR, and Direct mode in SteamVR.
Not tried with a headset there: Calibrate eyes.

To update, download the new version and install or unpack it the same way. To remove it, see the
[installation guide](docs/psvr2-installation.md#update-and-uninstall).

More, with what has been tried and what hasn't, and how to build it: [windows/README.md](windows/README.md). Results from
other PCs are welcome on [Discord](https://discord.gg/hBH6unnwT) or as a
[report](https://github.com/mkooner/PSVR2-DriverKit/issues/new/choose).

## Configuration

This and the next sections describe Linux; most of it is the same in the app on Windows.

DriverKit's **Launcher** tab has **Headset Modes**: the refresh rate (90 or 120 Hz) and the render size per eye (50 to
200%, 100% is the panel's 2000×2040), for SteamVR and Monado alike. While Monado runs, a new render size is used by
the next game you start; the refresh rate, and both in SteamVR, change at the next start. The **Settings** tab holds
the other driver options: legacy games' controller layout, the headset cameras (`on` / `noimages` / `off`), a lighter camera picture, hand tracking, Start
WayVR with SteamVR and more. The SteamVR driver reads them each time SteamVR starts, however SteamVR is started. See
the [SteamVR page](docs/psvr2-steamvr-linux.md#settings-worth-knowing).

## SteamVR setup

- **SteamVR games:** start them from Steam as usual.
- **PS button:** opens the SteamVR dashboard.
- **Headset's function button:** Room View.
- **Windows games through Proton:** start SteamVR first; [UMU-Proton](https://github.com/Open-Wine-Components/umu-proton)
  works best for VR.
- **Async reprojection:** DriverKit → Compile Driver → SteamVR features → **GPU queue: High Priority** (your choice; not
  done by default).

Details: [docs/psvr2-steamvr-linux.md](docs/psvr2-steamvr-linux.md).

## OpenXR / Monado setup

DriverKit → Launcher → **Start Monado OpenXR**, then **Launch app**, or `kit/launch-openxr.sh /path/to/app`.
Details: [docs/psvr2-openxr-linux.md](docs/psvr2-openxr-linux.md).

## Wayland and X11

SteamVR and Monado lease the headset's display from your desktop, so a Wayland compositor needs DRM leasing. It's
tested on GNOME Wayland. SteamVR's own dashboard Desktop panel is blank on Wayland
([SteamVR bug](https://github.com/ValveSoftware/SteamVR-for-Linux/issues/693)); use WayVR instead (above). Details:
[docs/psvr2-wayland.md](docs/psvr2-wayland.md).

## Controller support

PS VR2 Sense controllers with 6DoF tracking, every input, haptics and a hand skeleton. Games without SteamVR Input
see Oculus Touch controllers by default (or Vive, Index or native, in Settings). Pairing and details:
[docs/psvr2-sense-controllers.md](docs/psvr2-sense-controllers.md).

## Troubleshooting

[docs/troubleshooting.md](docs/troubleshooting.md) covers:
- controllers not found (udev rules, pairing);
- another program holding the headset;
- flicker without async reprojection;
- the Intel Arc Room View crash;
- compile failures;
- games opening on the desktop.

Start SteamVR from DriverKit's Launcher to get the pre-flight checks and a log summary; attach your
logs to issues (required; the form says where they are).

## Known limitations

- Hand tracking is less reliable with background clutter (shelves, cables, plants, busy patterns) and background
  noise (people or things moving behind you, flickering lights, a dim room's grainy picture). Use a clear, well-lit
  area with a plain background for the best results.
- A hand can slide off for a moment and jump back.
- On Windows it has been used on one PC, with an NVIDIA card. With Room View open, the controllers and the dashboard can seem
  to move when you move your head.
- Mixed reality games on SteamVR need Direct mode; tested with native Linux OpenXR games, not yet with games running
  through Proton.
- Recolor camera is experimental: it uses part of your GPU, its colour is a frame or two behind the picture, and
  Room View in SteamVR Home stays black and white.
- Controller tracking drops in bright sunlight.
- The controllers' initial calibration takes about 5 seconds to start in SteamVR.
- No async reprojection on Intel Arc GPUs; Room View can crash SteamVR's compositor on Intel Arc.
- Camera passthrough on Monado / OpenXR is off by default on Linux, on by default on Windows
  ([limits](docs/psvr2-passthrough.md#limitations)).
- SteamVR's own Desktop panel in the dashboard stays blank on Wayland
  ([a SteamVR bug](https://github.com/ValveSoftware/SteamVR-for-Linux/issues/693)); use WayVR (Desktop in VR above).
- For the best results with Proton in VR, use [UMU-Proton](https://github.com/Open-Wine-Components/umu-proton).

## Roadmap

Planned, not available yet:
- a built-in hidden-area mask (less GPU work per frame);
- steadier room anchoring;
- more robust bare-hand tracking;
- Windows on AMD and Intel cards, once somebody has tried it.

## Contributing

Contributions, test reports and hardware reports are welcome: see [CONTRIBUTING.md](CONTRIBUTING.md). Please follow the
[code of conduct](CODE_OF_CONDUCT.md); report security problems as described in [SECURITY.md](SECURITY.md).
- **Questions, or to get in touch:** [our Discord server](https://discord.gg/hBH6unnwT).
- **Bugs and installation problems:** [bug report](https://github.com/mkooner/PSVR2-DriverKit/issues/new?template=bug_report.yml). Logs are required; the form says where they are.
- **Feature requests:** [feature request](https://github.com/mkooner/PSVR2-DriverKit/issues/new?template=feature_request.yml).

## FAQ

Common questions (does it run on Windows? does eye tracking work? which GPUs?) are answered in [docs/faq.md](docs/faq.md).
How this project relates to other PS VR2 Linux projects: [docs/PROJECT_COMPARISON.md](docs/PROJECT_COMPARISON.md).

## Credits
- **[Monado](https://monado.freedesktop.org/)** (all the Monado developers, BSL-1.0): the OpenXR runtime this project
  is built on and part of, including the PS VR2 headset and Sense controller drivers this project extends.
- **[ALVR](https://github.com/alvr-org/ALVR)** (MIT): our reference implementation for the SteamVR driver's structure
  (provider, tracked devices, headset and controllers) and for the controller hand skeleton.
- **[WayVR](https://github.com/wayvr-org/wayvr)** (GPL-3.0, a separate program, not included): the desktop overlay we
  start and ship controller bindings for.
- **Mercury** (Moshi Turner and Collabora, part of Monado, BSL-1.0): the hand tracker behind hand tracking. Its two models
  aren't in this repository (no license is stated for them): Compile Driver downloads them from their authors.
- **MediaPipe** (Google, Apache 2.0): the hand landmark and gesture models in `models/mediapipe`, converted to ONNX (see
  its NOTICE).
- **[UmeTrack](https://github.com/facebookresearch/UmeTrack)** (Meta Platforms, CC BY-NC 4.0, non-commercial use only):
  the hand pose models in `models/umetrack`, converted to ONNX, and the driver code ported from it (see its NOTICE). The
  pinch network in the driver was trained partly on its data and has the same license.
- **[PSVR2Toolkit](https://github.com/BnuuySolutions/PSVR2Toolkit)** (Bnuuy Solutions, MIT): our reference
  implementation for:
  - the SteamVR camera interfaces behind Room View, and the passthrough cameras' lens model;
  - the PS VR2 properties SteamVR expects;
  - reporting eye tracking to SteamVR.
- **Device pictures in PSVR2-DriverKit:** from Wikimedia Commons: the headset by C.Suthorn
  ([CC BY-SA 4.0](https://commons.wikimedia.org/wiki/File:PSVR2_(Non-Stereoscopic).png)), the controllers by
  ArlindoPereira ([CC BY 4.0](https://commons.wikimedia.org/wiki/File:PlayStation_VR2.jpg)).

PlayStation, PS VR2 and Sense are trademarks of Sony Interactive Entertainment; SteamVR is a trademark of Valve.
This project is independent and not affiliated with or endorsed by either.

## Repository layout

| Path | What |
|---|---|
| `monado/` | The Monado fork (BSL-1.0): PS VR2 headset driver (`src/xrt/drivers/psvr2`), Sense controllers (`src/xrt/drivers/pssense`), the SteamVR driver (`src/xrt/state_trackers/steamvr_psvr2`, built as `steamvr-monado-psvr2`). |
| `launcher-gui/` | PSVR2-DriverKit (Rust, eframe). |
| `build-driver.sh` | What Compile Driver runs: clone/update, build, bundle the libraries for Steam's runtime, copy Sony's models and icons, install. |
| `launch-steamvr.sh`, `launch-openxr.sh`, `launch-dev.sh` | Run SteamVR or an OpenXR app with the driver, with logging; `launch-dev.sh` uses a development build without registering it. |
| `analysis/`, `tools/`, `ctreplay/`, `pose-sim/`, `vio/` | Measurement, replay and test tools used during development. |
| `windows/` | The Windows scripts and pages: building, the package, the app there. |
| `docs/` | User documentation, research notes and the README's images. |
| `site/` | The project website (static, built by `site/build.py`, deployed to GitHub Pages). |

## Building by hand (developers)

On Linux (for Windows see [windows/README.md](windows/README.md#building)):

    cmake -S monado -B monado/build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo
    ninja -C monado/build                        # monado-service, the SteamVR driver, tests
    (cd launcher-gui && cargo build --release)   # launcher-gui/target/release/PSVR2-DriverKit

The scripts find the build through `~/.config/PSVR2-DriverKit/driver.env`, which Compile Driver writes; for a build
of your own, point them at it with `MONADO_BUILD=$PWD/monado/build`. Logs go to `logs/`.

## License

[Boost Software License 1.0](LICENSE), like Monado. Third-party components keep their own licenses (see Credits).

Hand tracking includes UmeTrack's models and code ported from it, under [CC BY-NC 4.0](models/umetrack/LICENSE): a driver
compiled with hand tracking is for non-commercial use. Those files say so at their top.
