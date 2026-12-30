# PSVR2-DriverKit: the native PlayStation VR2 (PSVR2) driver for Linux, macOS and Windows

**PSVR2-DriverKit is an open-source PSVR2 driver for Linux, macOS and Windows 11, based on [Monado](https://monado.freedesktop.org/). It
runs the Sony PlayStation VR2 headset and its Sense controllers natively on Linux, in SteamVR games and in OpenXR apps.** You get 6DoF
head and controller tracking, hand tracking, eye tracking, passthrough and vibration, on NVIDIA and AMD cards, with no Windows, Wine or
Sony driver underneath.

One app, also called PSVR2-DriverKit, brings the driver, sets everything up and starts it. The same driver also runs on
[macOS](#macos) (new, a preview build for Apple Silicon Macs) and on [Windows 11](#windows-11).

[![Latest release](https://img.shields.io/github/v/release/mkooner/PSVR2-DriverKit?label=release)](https://github.com/mkooner/PSVR2-DriverKit/releases/latest)
[![Linux, macOS and Windows 11](https://img.shields.io/badge/platform-Linux%20%7C%20macOS%20%7C%20Windows%2011-1b4de4)](#psvr2-features-on-linux-macos-and-windows)
[![License: BSL-1.0](https://img.shields.io/badge/license-BSL--1.0-12764a)](LICENSE)

**[Download](https://github.com/mkooner/PSVR2-DriverKit/releases/latest)** ·
**[Install on Linux](#install-on-linux)** ·
[macOS](#macos) ·
[Windows 11](#windows-11) ·
[Website](https://mkooner.github.io/PSVR2-DriverKit/) ·
[Connect the headset](https://mkooner.github.io/PSVR2-DriverKit/connect/) ·
[Troubleshooting](docs/troubleshooting.md) ·
[Discord](https://discord.gg/hBH6unnwT)

![The PSVR2-DriverKit app on Linux: headset and controller status along the top, and the Compile Driver tab](docs/images/driverkit-compile.png)

## Quick start

To play PSVR2 on Linux you need the headset, Sony's **PS VR2 PC adapter**, and a PC with Bluetooth, Steam and an NVIDIA or AMD card
that has a free DisplayPort output.

1. **Download** `PSVR2-DriverKit-<version>-Linux-Portable-x64.tar.gz` from the
   [latest release](https://github.com/mkooner/PSVR2-DriverKit/releases/latest). The driver is in it, so there's nothing to compile.
2. **Unpack all of it** into a folder you keep, in your home folder, and open `PSVR2-DriverKit` in it.
3. On the Compile Driver tab, press **Set XR Hardware Rules**, **Register our driver** and **Turn on PS VR2 features**, in that order.
4. **Start SteamVR** from Steam and play.

Would you rather have the driver built for your own PC? Take the `.AppImage` from the same page: it takes about 15 minutes, mostly
compiling. [Install on Linux](#install-on-linux) explains both ways, and [Which Linux PCs work](#which-linux-pcs-work) lists the
cards, desktops and distributions.

On another system: [macOS](#macos), with the steps to start PC VR games on a Mac, or [Windows 11](#windows-11).

**Want the newest changes before the next release?** When there's a nightly build, it's on the
[releases page](https://github.com/mkooner/PSVR2-DriverKit/releases) with the same files for Linux, macOS and Windows. A nightly may
not have been tried with a headset yet.

## PSVR2 features on Linux, macOS and Windows

How far along each part is. macOS is a preview build, and on Windows 11 the driver has been used on one PC so far, so nothing there counts
as fully supported yet. The website says [what each status means](https://mkooner.github.io/PSVR2-DriverKit/features/#what-the-statuses-mean).

<!-- features: written by "python3 site/build.py --docs" from site/features.json. Change that file, not this table. -->

| Feature | Linux | macOS (preview) | Windows 11 |
|---|---|---|---|
| **Games and apps** | | | |
| [SteamVR, with our own driver](docs/psvr2-steamvr-linux.md) | Fully supported | Not supported | Supported with limitations. Used on one PC so far. |
| [OpenXR on Monado](docs/psvr2-openxr-linux.md) | Fully supported | Supported in the preview | Supported with limitations. One game so far. |
| Windows VR games | Supported with limitations. Through Proton in SteamVR. OpenXR games on Monado are untested. | Supported in the preview. Through Wine, with DirectX 10, DirectX 11 or Vulkan. | Not needed. They run by themselves. |
| SteamVR games without SteamVR | Experimental. Off by default. You install Xrizer yourself. | Experimental. The app downloads Xrizer. | Not supported |
| [Settings for one app](docs/per-app-render-size.md) | Fully supported | Supported in the preview | Not supported. Render size is the same for all apps. |
| **Headset** | | | |
| 6DoF head tracking | Fully supported | Supported in the preview | Supported with limitations |
| Lens correction | Fully supported | Supported in the preview | Supported with limitations |
| 90 and 120 Hz | Fully supported | Supported in the preview. If the Mac can send that rate. | Supported with limitations |
| Eye-distance dial and wear sensor | Fully supported | Supported in the preview | Implemented but untested |
| [Eye tracking](docs/psvr2-eye-tracking.md) | Fully supported | Supported in the preview | Implemented but untested |
| Skipping what you can't see | Planned | Not supported | Not supported |
| **Sense controllers** | | | |
| [6DoF controller tracking](docs/psvr2-sense-controllers.md) | Fully supported. Bright sunlight interrupts it. | Supported in the preview. Needs a USB 3 port. | Supported with limitations |
| Buttons, sticks and triggers | Fully supported | Supported in the preview | Supported with limitations |
| Vibration | Fully supported | Supported in the preview | Supported with limitations |
| Touch and finger sensors | Fully supported | Supported in the preview | Implemented but untested |
| Adaptive triggers | Not supported. Only a simple on/off force for OpenXR apps that ask for it, untested. | Not supported | Not supported |
| Layouts for older SteamVR games | Fully supported | Not supported | Implemented but untested |
| Gamepad for flat games | Experimental. New, off by default. | Not supported | Not supported |
| **Hands, room and desktop** | | | |
| [Hand tracking](#hand-tracking) | Supported with limitations. Best in a clear, well-lit space. | Supported in the preview. Off by default. | Supported with limitations. Best in a clear, well-lit space. |
| [Room View in SteamVR](docs/psvr2-passthrough.md) | Fully supported. Not on Intel Arc. | Not supported | Supported with limitations |
| [Passthrough on Monado](docs/psvr2-passthrough.md#monado) | Fully supported. Off by default. Used with WayVR. | Supported in the preview. On by default. | Experimental. New, on by default. |
| [Colour passthrough](docs/psvr2-passthrough.md#recolor-camera-experimental-linux) | Experimental. Off by default. | Not supported | Not supported |
| Room setup in the headset | Fully supported | Not supported | Supported with limitations |
| Finding your saved play area | Experimental | Not supported | Experimental |
| [Desktop in VR](docs/psvr2-wayland.md#your-desktop-inside-vr-wayvr) | Fully supported. Off by default. | Not supported | Not supported |

<!-- /features -->

The sections below explain the main ones.

### SteamVR on Linux

Once the driver is registered, Steam starts SteamVR with the PS VR2 like any other headset, from your Library or from a game.
New games get PS VR2 bindings. Older games see Oculus Touch controllers, or Vive, Index or the PS VR2's own layout if you choose
that in Settings. The headset's button opens Room View, and the PS button opens the dashboard. See [PSVR2 with SteamVR on
Linux](docs/psvr2-steamvr-linux.md).

### OpenXR on Linux, without SteamVR

You can also play OpenXR games without SteamVR running. Press **Start Monado OpenXR**, choose your app and press **Launch app**.
Our version of Monado draws straight to the headset. OpenXR games you start from Steam find it too while it runs. See [PSVR2
with OpenXR on Linux](docs/psvr2-openxr-linux.md).

### Hand tracking

You can also play with bare hands. Switch a Sense controller off, and the headset's cameras track that hand instead. A pinch
(the thumb on any finger) is the trigger and a closed hand is the grip. The headset's button opens the dashboard, where the
index pinch clicks.

Monado's Mercury finds your hands, Meta's UmeTrack follows each finger in 3D, and Google's MediaPipe checks the hand and reads its
gestures. The two bottom cameras do most of it, and the top two join in when a hand goes up and to the side. All of it
runs on your own PC.

It works best in a clear, well-lit space with a plain background. It uses several processor cores; 30 pictures a second, or two
cameras, in Settings make it lighter. On Monado it's off by default. The ready-made Linux download has it. A driver you compile
yourself needs Arch Linux, Debian 13, Ubuntu 25.04, Fedora 43 or newer for it; elsewhere it's built without it.

### Passthrough

The same cameras show you your room. In SteamVR, the button under the visor opens Room View, and the camera picture appears when
you get close to your play-area walls. On Monado, the same button switches between a sky and your room, or shows your room over
a game; you turn this on in Settings and use it with WayVR. The cameras are black and white; an experimental AI model can colour
them in mixed reality games. See [passthrough](docs/psvr2-passthrough.md).

### Your Linux desktop in VR

[WayVR](https://github.com/wayvr-org/wayvr), a separate free program, shows your Wayland or X11 screens in the headset, with
SteamVR or Monado. The driver brings Sense controller bindings for it, and the app can start it for you. See
[Wayland and X11](docs/psvr2-wayland.md).

### The PSVR2-DriverKit app

All of this is set up and started from one window:

- **Compile Driver** installs the packages, builds the driver, registers it and updates it.
- **Launcher** starts and stops SteamVR or Monado, checks your setup first, collects the logs, and sets the refresh rate
  (90 or 120 Hz) and render size (50 to 200%).
- **Settings** holds controller layouts, cameras, hand tracking, passthrough and more. See
  [the settings worth knowing](docs/psvr2-steamvr-linux.md#settings-worth-knowing).
- The top of the window shows whether the headset and controllers are connected.

## Which Linux PCs work

PSVR2 on Linux works best with an NVIDIA or AMD card:

| Graphics card | Status |
|---|---|
| NVIDIA | Works (RTX 4070 and RTX 5080, open kernel module) |
| AMD | Works (RX 6800 and RX 9070 XT, Mesa) |
| Intel Arc | Works with limits: no async reprojection, and Headset cameras has to be `off` |

- **Linux desktops:** GNOME, KDE Plasma and niri on Wayland work. Sway and Hyprland should work but are untested. X11 is new and
  not confirmed with a headset yet: [tell us how it goes](https://github.com/mkooner/PSVR2-DriverKit/issues/new/choose).
- **Linux distributions:** packages install by themselves on systems based on Arch, Debian, Ubuntu and Fedora. It's used on
  CachyOS, Fedora and Bazzite.
- **Steam** has to be your distribution's own package. The Flatpak and Snap versions aren't supported.

More in the [compatibility list](docs/compatibility.md).

## Install on Linux

These are the steps from the quick start in full.

1. **Prepare.** Connect the headset through Sony's PC adapter. Install Steam and SteamVR, and run SteamVR once. Pair the
   controllers in your Bluetooth settings: hold PS and Create on the left one, PS and Options on the right one, until the light
   flashes. If you want the real controller models in SteamVR, install Sony's PlayStation VR2 App from Steam now.
2. **Get the app and the driver,** one of these ways, from the
   [latest release](https://github.com/mkooner/PSVR2-DriverKit/releases/latest):
   - **Ready-made, nothing to compile:** `PSVR2-DriverKit-<version>-Linux-Portable-x64.tar.gz`. Unpack all of it into a folder you
     keep, in your home folder, and open `PSVR2-DriverKit` in it. If the driver can't run on your system, the app says so: compile
     it instead. Then press **Set XR Hardware Rules** on the Compile Driver tab. It installs the udev rules that let you use the
     headset without root, and asks for your password.
   - **Compiled on your PC:** the AppImage.
     ```
     chmod +x PSVR2-DriverKit-x86_64-*.AppImage
     ./PSVR2-DriverKit-x86_64-*.AppImage
     ```
     On the Compile Driver tab, press **Install dependencies**, which installs the packages and the udev rules and asks for your
     password. Then press **Compile Driver**. It downloads the latest version and builds it into
     `~/.local/share/PSVR2-DriverKit`. Press it again later to update.
   - **From source:** build the app yourself, then compile the driver in it as above.
     ```
     git clone https://github.com/mkooner/PSVR2-DriverKit.git
     cd PSVR2-DriverKit && ./install-deps.sh
     cd launcher-gui && cargo build --release
     ./target/release/PSVR2-DriverKit
     ```
3. **Register our driver.** From now on Steam starts SteamVR with the PS VR2.
4. **Turn on PS VR2 features,** once, with SteamVR closed. This adds Room View and the camera near your walls.
5. **Start SteamVR,** hold both controllers in front of you for about 5 seconds, and draw your play area under Playspace in the
   dashboard.

If games show late frames, set **GPU queue** to High Priority on the same tab. It lets SteamVR fill in the frames a game
misses. For Windows VR games, [UMU-Proton](https://github.com/Open-Wine-Components/umu-proton) works best.

The [installation guide](docs/psvr2-installation.md) has the options, updating and uninstalling.

## Known limitations

- **Hand tracking:** shelves, cables, busy patterns, moving people or a dim room make it less reliable. Hands can get lost in very
  fast movements or at the edge of the view. A hand can also slide off for a moment and jump; we don't know the cause yet.
- **Controllers:** bright sunlight interrupts their tracking, and they take about 5 seconds to start.
- **Intel Arc:** SteamVR can't fill in missed frames, and Room View can crash its compositor.
- **Mixed reality games on SteamVR** need Direct mode. Tested with native OpenXR games, not yet through Proton.
- **Wayland:** SteamVR's own Desktop panel stays blank
  ([a SteamVR bug](https://github.com/ValveSoftware/SteamVR-for-Linux/issues/693)). Use WayVR instead.

## New in version 0.7

- **A ready-made Linux download:** the driver is in it, so you don't have to compile it.
- **Steadier hands:** palms shake about 19% less and fingertips about 13% less in our recordings. Fewer hands get lost in front of a
  bright screen, and your hand size is remembered.
- **A smoother start:** tracking starts once you wear the headset, so the SteamVR dashboard no longer floats away when you start with
  it on a table. The floor stays put, and unplugging the headset is noticed.
- **More games work with the Sense controllers:** older SteamVR games see a complete Oculus, Index or Vive controller, and more
  OpenXR games get working buttons and sticks.
- **Now on the Mac:** a preview build for [macOS](#macos), with PC VR games.
- **Windows 11:** your controllers and hands show over the sky while no game runs, and OpenXR has the right floor height.

Coming from version 0.5 or older? Draw your play area once more: a map from those versions has to be made again. See the
[release notes](https://github.com/mkooner/PSVR2-DriverKit/releases) for everything.

## macOS

The same PSVR2 driver also runs natively on Apple Silicon Macs, since version 0.7. One app has everything in it: the driver, Monado's
OpenXR, hand tracking and eye calibration. There's no SteamVR on the Mac: games run on Monado, and you can start Windows VR games from
the app.

**This is a preview build:** early access, so expect changes and rough edges. Macs with an M4 chip or newer are supported.

**What you need:**

- A Mac with an **M4 chip or newer** and macOS 15 or newer.
- A USB-C port with DisplayPort 1.4 output for the picture, and a USB 3 port for the headset's cameras, which follow the controllers
  and your hands.
- Sony's **PS VR2 PC adapter** with its power supply, and a USB-C to DisplayPort cable.
- For VR, the Mac has to send the headset **4000 × 2040 at 90 Hz**. A Mac that can't, such as the MacBook Neo, can still run the app
  with the simulated headset.

**Set it up:**

1. Download `PSVR2-DriverKit-<version>-macOS-arm64.zip` from the
   [latest release](https://github.com/mkooner/PSVR2-DriverKit/releases/latest), unpack it and open `PSVR2-DriverKit`. macOS may warn
   you the first time, because the app isn't signed with an Apple Developer ID.
2. Pair both controllers in the Mac's Bluetooth settings, with the same buttons as on Linux.
3. On the **Launcher** tab, choose **PS VR2** beside Headset and press **Start Monado OpenXR**.

### Play PC VR games on the Mac

1. On the **Driver** tab, under **Windows PCVR Tools**, press **Download all** (about 220 MB). The tools need Rosetta, Apple's add-on
   for Intel programs; if it's missing, the app shows the line that installs it.
2. On the **Launcher** tab, press **Start Monado OpenXR**.
3. Under **Direct Windows Executable**, pick the game's `.exe`, choose **DirectX** or **Vulkan**, and press **Launch Windows app**.

Or use a launcher you already have, under **Native macOS App**:

- **Alloy:** open it from our app, add your game and press Play as usual. Its VR games go to our driver by themselves, and nothing in
  Alloy or your games is changed.
- **CrossOver:** open it from our app. If a game doesn't reach the headset, start its `.exe` under
  Direct Windows Executable.

| PC VR games on the Mac | |
|---|---|
| **Supported in the preview** | DirectX 10 and 11, Vulkan |
| **Experimental** | SteamVR games without SteamVR, with **Use Xrizer** |
| **Not supported** | DirectX 12, OpenGL, games with anti-cheat |

The website has a [step-by-step guide to Windows VR games on a Mac](https://mkooner.github.io/PSVR2-DriverKit/macos-pcvr-games/), with what to try when a game doesn't start.

On macOS 15, the recommended DXMT (the tool for DirectX games) doesn't run: it needs macOS 26. The
[macOS part of the installation guide](docs/psvr2-installation.md#macos) says which one to pick instead, and covers updating and
uninstalling.

**Something doesn't work?** Press **Collect logs for a report** on the Settings tab and send us the file in a
[bug report](https://github.com/mkooner/PSVR2-DriverKit/issues/new?template=bug_report.yml), so we can fix it.

## Windows 11

The same PSVR2 driver also runs on Windows 11, ready-made, with nothing to compile. It's new there: so far it has been used on
one PC, with an NVIDIA RTX 5080. AMD and Intel cards have never been tried; [testers welcome](windows/testing-amd-intel.md). The
setup program itself hasn't been tried with a headset yet; the unpacked zip has.

| | On Windows 11 |
|---|---|
| **Works,** used with a real headset on that PC | SteamVR games; OpenXR on Monado (one game so far); 6DoF head and controller tracking, buttons and vibration; 90 and 120 Hz; bare-hand tracking; Room View; drawing your play area |
| **Implemented but untested** | Eye tracking; eye-distance dial and wear sensor; touch and finger sensors |
| **Experimental** | Passthrough on Monado, on by default; finding your saved play area again |
| **Not supported** | Colour passthrough and Direct mode; desktop in VR through WayVR; Xrizer; the gamepad for flat games |

With Room View open, the controllers and dashboard can seem to move when you move your head.

To set it up:

1. **Install Sony's PlayStation VR2 App** from Steam, and SteamVR for SteamVR games. Pair both controllers in Windows' Bluetooth
   settings, with the same buttons as on Linux.
2. **Download** one of these from the [latest release](https://github.com/mkooner/PSVR2-DriverKit/releases/latest):
   - `PSVR2-DriverKit-<version>-Windows-Setup.exe`. Close SteamVR first. It registers our driver and switches Sony's off in SteamVR, and
     uninstalling puts that back.
   - `PSVR2-DriverKit-<version>-Windows-Portable-x64.zip`, to use without installing. Unpack all of it into one folder and open
     `PSVR2-DriverKit.exe`.

3. **Look at the Driver tab.** It says if Windows still lacks something.
4. **For SteamVR games,** press **Start SteamVR**. With the zip, our driver is used for that session only. Press **Register our
   driver** to keep it.
5. **For OpenXR games without SteamVR,** close SteamVR, press **Start Monado OpenXR**, choose the game and press **Launch app**.
   Press **Stop Monado OpenXR** before you go back to SteamVR.

Windows will probably warn you, because the files aren't signed. Download them only from our releases page. GitHub shows each file's
SHA-256 beside it there, if you want to compare.

The [installation guide](docs/psvr2-installation.md#windows-11) covers updating and uninstalling, and
[windows/README.md](windows/README.md) lists what has been tried and how to build it. Reports from other PCs help a lot.

## Help and documentation

| | |
|---|---|
| Something doesn't work | [Troubleshooting](docs/troubleshooting.md), [FAQ](docs/faq.md), [Discord](https://discord.gg/hBH6unnwT) |
| Report a bug (logs are required) | [Bug report](https://github.com/mkooner/PSVR2-DriverKit/issues/new?template=bug_report.yml) |
| Ask for a feature | [Feature request](https://github.com/mkooner/PSVR2-DriverKit/issues/new?template=feature_request.yml) |
| Guides | [Installation](docs/psvr2-installation.md), [SteamVR](docs/psvr2-steamvr-linux.md), [OpenXR](docs/psvr2-openxr-linux.md), [controllers](docs/psvr2-sense-controllers.md), [eye tracking](docs/psvr2-eye-tracking.md), [passthrough](docs/psvr2-passthrough.md), [Wayland and X11](docs/psvr2-wayland.md) |
| On the website | [Linux](https://mkooner.github.io/PSVR2-DriverKit/linux/), [macOS](https://mkooner.github.io/PSVR2-DriverKit/macos/), [Windows 11](https://mkooner.github.io/PSVR2-DriverKit/windows/), [every setting](https://mkooner.github.io/PSVR2-DriverKit/settings/), [SteamVR or Monado?](https://mkooner.github.io/PSVR2-DriverKit/steamvr-vs-monado/) |
| Background | [How the driver works](docs/psvr2-linux-driver.md), [PSVR2 on Linux: the projects compared](docs/PROJECT_COMPARISON.md) |

## Roadmap

Planned, not available yet:
- less work for the graphics card, by skipping the parts of the picture you can't see;
- a steadier saved play area;
- more robust bare-hand tracking;
- Windows on AMD and Intel cards, once somebody has tried it.

## Contributing

Code, test reports and hardware reports are welcome: see [CONTRIBUTING.md](CONTRIBUTING.md). Please follow the
[code of conduct](CODE_OF_CONDUCT.md), and report security problems as described in [SECURITY.md](SECURITY.md).

### Build it by hand

    cmake -S monado -B monado/build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo
    ninja -C monado/build                        # monado-service, the SteamVR driver, tests
    (cd launcher-gui && cargo build --release)   # launcher-gui/target/release/PSVR2-DriverKit

The scripts find the build through `~/.config/PSVR2-DriverKit/driver.env`, which Compile Driver writes. For a build
of your own, set `MONADO_BUILD=$PWD/monado/build`. Logs go to `logs/`.
On a Mac, `macos/build-release.sh` builds the app. Building on Windows is described in
[windows/README.md](windows/README.md#building).

### Repository layout

| Path | What |
|---|---|
| `monado/` | The Monado fork (BSL-1.0): PS VR2 headset driver (`src/xrt/drivers/psvr2`), Sense controllers (`src/xrt/drivers/pssense`), the SteamVR driver (`src/xrt/state_trackers/steamvr_psvr2`, built as `steamvr-monado-psvr2`). |
| `launcher-gui/` | PSVR2-DriverKit (Rust, eframe). |
| `build-driver.sh` | What Compile Driver runs: clone/update, build, bundle the libraries for Steam's runtime, copy Sony's models and icons, install. |
| `launch-steamvr.sh`, `launch-openxr.sh`, `launch-dev.sh` | Run SteamVR or an OpenXR app with the driver, with logging; `launch-dev.sh` uses a development build without registering it. |
| `analysis/`, `tools/`, `ctreplay/`, `pose-sim/`, `vio/` | Measurement, replay and test tools used during development. |
| `portable/` | Builds and starts the ready-made Linux download. |
| `macos/` | The Mac app's scripts: building, the package, the tools for PC VR games. |
| `windows/` | The Windows scripts and pages: building, the package, the app there. |
| `docs/` | User documentation, research notes and the README's images. |
| `site/` | The project website (static, built by `site/build.py`, deployed to GitHub Pages). |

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
- **PC VR games on the Mac** run with tools the app downloads from their authors; they aren't in this repository:
  [Wine](https://www.winehq.org/) ([macOS builds by Gcenx](https://github.com/Gcenx/macOS_Wine_builds)),
  [threshold-wine-xr](https://github.com/NikNakk/threshold-wine-xr) (the OpenXR bridge),
  [DXMT](https://github.com/NikNakk/dxmt), [MoltenVK](https://github.com/KhronosGroup/MoltenVK) and
  [Xrizer](https://github.com/NikNakk/xrizer).
- **[MetalVR](https://github.com/metalsharp/MetalVR)** (MIT): the Sense controllers' 3D models on macOS.
- **Device pictures in PSVR2-DriverKit:** from Wikimedia Commons: the headset by C.Suthorn
  ([CC BY-SA 4.0](https://commons.wikimedia.org/wiki/File:PSVR2_(Non-Stereoscopic).png)), the controllers by
  ArlindoPereira ([CC BY 4.0](https://commons.wikimedia.org/wiki/File:PlayStation_VR2.jpg)).

PlayStation, PS VR2 and Sense are trademarks of Sony Interactive Entertainment; SteamVR is a trademark of Valve; Mac
and macOS are trademarks of Apple. This project is independent and not affiliated with or endorsed by any of them.

## License

[Boost Software License 1.0](LICENSE), like Monado. Third-party components keep their own licenses (see Credits).

Hand tracking includes UmeTrack's models and code ported from it, under [CC BY-NC 4.0](models/umetrack/LICENSE): a driver
compiled with hand tracking is for non-commercial use. Those files say so at their top.
