# PSVR2-DriverKit: native PlayStation VR2 (PSVR2) driver for Linux, and for Windows 11

**PSVR2-DriverKit runs the Sony PlayStation VR2 headset and its Sense controllers on a Linux PC, natively, in SteamVR games
and in OpenXR apps. It's open source and based on [Monado](https://monado.freedesktop.org/).** You get 6DoF head and
controller tracking, hand tracking, eye tracking, passthrough and vibration. There's no Windows, Wine or Sony driver
underneath.

Linux comes first here. Since version 0.6 the same driver also runs on Windows 11, ready-made and with nothing to compile. One
app, also called PSVR2-DriverKit, sets everything up and starts it on both.

**[Download](https://github.com/mkooner/PSVR2-DriverKit/releases/latest)** ·
**[Install on Linux](#install-on-linux)** ·
**[Install on Windows 11](#windows-11)** ·
[Website](https://mkooner.github.io/PSVR2-DriverKit/) ·
[Troubleshooting](docs/troubleshooting.md) ·
[Discord](https://discord.gg/hBH6unnwT)

![The PSVR2-DriverKit app on Linux: headset and controller status along the top, and the Compile Driver tab](docs/images/driverkit-compile.png)

## Quick start

You need the PS VR2, Sony's **PS VR2 PC adapter**, a graphics card with a free DisplayPort output, Bluetooth and Steam.

| | Linux | Windows 11 |
|---|---|---|
| **1. Download** | the `.AppImage` from the [latest release](https://github.com/mkooner/PSVR2-DriverKit/releases/latest) | the `-setup.exe` from the [same page](https://github.com/mkooner/PSVR2-DriverKit/releases/latest) |
| **2. Sony's PlayStation VR2 App** (free on Steam) | optional: brings the real controller models | required: brings the headset's USB driver |
| **3. Set up** | **Install dependencies**, **Compile Driver**, **Register our driver**, **Turn on PS VR2 features** | press **Install** |
| **4. Play** | start SteamVR from Steam | press **Start SteamVR** in the app |

The full steps are under [Install on Linux](#install-on-linux) and [Windows 11](#windows-11).

## New in version 0.6

- **Windows 11:** SteamVR games, and OpenXR games without SteamVR, on NVIDIA cards.
- **Better hand tracking:** every finger is followed in 3D, hands are lost or mixed up less often, and there are fewer false
  clicks.
- **A steadier view:** a slow slide of the headset's position is taken out, and positions the headset marks as not tracked are
  left out.
- **Controllers stay in place when you move your head.** They could go along with it by up to 3 cm.
- **Room recognition** needs less light and leaves your monitor out of the map. **Draw your play area once more after
  updating:** a map from an older version has to be made again.

See the [release notes](https://github.com/mkooner/PSVR2-DriverKit/releases) for everything.

## Features on Linux and Windows

On Windows, **Works** means it has been used with a real headset, and **Included** means it's the same code but nobody has
confirmed it there yet.

| | Linux | Windows 11 |
|---|---|---|
| **Playing** | | |
| SteamVR games, with our own SteamVR driver | Stable | Works |
| OpenXR apps and games without SteamVR, on Monado | Stable | Works, one game so far |
| Windows VR games through Proton | Works in SteamVR; OpenXR games on Monado are untested | Not needed |
| SteamVR (OpenVR) games on Monado, with [Xrizer](https://github.com/Supreeeme/xrizer) | Off by default, you install Xrizer yourself | Not yet |
| **Headset** | | |
| 6DoF head tracking, lens correction | Stable | Works |
| 90 and 120 Hz | Stable | Works |
| Eye-distance dial, wear sensor | Stable | Included |
| [Eye tracking](docs/psvr2-eye-tracking.md) for SteamVR and OpenXR | Stable | Included |
| **Sense controllers** | | |
| [6DoF tracking](docs/psvr2-sense-controllers.md), all buttons, sticks and triggers | Stable | Works |
| Vibration | Stable | Works |
| Touch and finger sensors, moving fingers in games | Stable | Included |
| One gamepad for flat games in Steam's theater screen | New, off by default | Not yet |
| **Hands and room** | | |
| [Bare-hand tracking](#hand-tracking) | Works, on by default in SteamVR | Works, on by default in SteamVR |
| [Passthrough in SteamVR](docs/psvr2-passthrough.md): Room View, camera near your walls | Stable, not on Intel Arc | Room View works |
| [Passthrough on Monado](docs/psvr2-passthrough.md#monado) | Works, off by default | New, on by default |
| [Colour passthrough](docs/psvr2-passthrough.md#recolor-camera-experimental-linux) for mixed reality games | Experimental, off by default | Not yet |
| Drawing your play area in the headset | Stable | Works |
| Finding your saved play area again | Experimental | Experimental |
| **Desktop** | | |
| [Your desktop in VR](docs/psvr2-wayland.md#your-desktop-inside-vr-wayvr), through WayVR | Stable, off by default | Not yet |

### SteamVR

Once it's registered, Steam starts SteamVR with the PS VR2 like any other headset, from your Library or from a game. New games get
PS VR2 bindings. Older games see Oculus Touch controllers, or Vive, Index or the PS VR2's own layout if you choose that in
Settings. The headset's button opens Room View, and the PS button opens the dashboard. See
[SteamVR on Linux](docs/psvr2-steamvr-linux.md).

### OpenXR without SteamVR

Press **Start Monado OpenXR**, choose your app and press **Launch app**. Our version of Monado draws straight to the headset.
On Linux, OpenXR games you start from Steam find it too while it runs. See [OpenXR on Linux](docs/psvr2-openxr-linux.md).

### Hand tracking

Switch a Sense controller off, and the headset's cameras track that hand instead. A pinch (the thumb on any finger) is the
trigger and a closed hand is the grip. The headset's button opens the dashboard, where the index pinch clicks.

Monado's Mercury finds your hands, Meta's UmeTrack follows each finger in 3D, and Google's MediaPipe checks the hand and reads its
gestures. The two bottom cameras do most of it, and the top two join in when a hand goes up and to the side. All of it
runs on your own PC.

It works best in a clear, well-lit space with a plain background. It uses several processor cores; 30 pictures a second, or two
cameras, in Settings make it lighter. On Monado it's off by default. On Linux it needs Arch, Debian 13, Ubuntu 25.04, Fedora 43 or
newer, and elsewhere the driver is built without it.

### Passthrough

In SteamVR, the button under the visor opens Room View, and the camera picture appears when you get close to your play-area walls.
On Monado, the same button
switches between a sky and your room, or shows your room over a game; on Linux you turn this on in Settings and use it with WayVR. The cameras are black and white;
on Linux an experimental AI model can colour them in mixed reality games. See [passthrough](docs/psvr2-passthrough.md).

### Your Linux desktop in VR

[WayVR](https://github.com/wayvr-org/wayvr), a separate free program, shows your Wayland or X11 screens in the headset, with
SteamVR or Monado. The driver brings Sense controller bindings for it, and the app can start it for you. See
[Wayland and X11](docs/psvr2-wayland.md).

### The PSVR2-DriverKit app

- **Compile Driver** (Linux) installs the packages, builds the driver, registers it and updates it. On Windows the **Driver**
  tab does this without compiling.
- **Launcher** starts and stops SteamVR or Monado, checks your setup first, collects the logs, and sets the refresh rate
  (90 or 120 Hz) and render size (50 to 200%).
- **Settings** holds controller layouts, cameras, hand tracking, passthrough and more. See
  [the settings worth knowing](docs/psvr2-steamvr-linux.md#settings-worth-knowing).
- The top of the window shows whether the headset and controllers are connected.

## Which PCs work

| | Status |
|---|---|
| **Linux**, NVIDIA | Works (RTX 4070 and RTX 5080, open kernel module) |
| **Linux**, AMD | Works (RX 6800 and RX 9070 XT, Mesa) |
| **Linux**, Intel Arc | Works with limits: no async reprojection, and Headset cameras has to be `off` |
| **Windows 11**, NVIDIA | Works; used on one PC so far, with an RTX 5080 |
| **Windows 11**, AMD and Intel | Never tried; [testers welcome](windows/testing-amd-intel.md) |

- **Linux desktops:** GNOME, KDE Plasma and niri on Wayland work. Sway and Hyprland should work but are untested. X11 is new and
  not confirmed with a headset yet: [tell us how it goes](https://github.com/mkooner/PSVR2-DriverKit/issues/new/choose).
- **Linux distributions:** packages install by themselves on systems based on Arch, Debian, Ubuntu and Fedora. It's used on
  CachyOS, Fedora and Bazzite.
- **Steam** has to be your distribution's own package. The Flatpak and Snap versions aren't supported.

More in the [compatibility list](docs/compatibility.md).

## Install on Linux

1. **Prepare.** Connect the headset through Sony's PC adapter. Install Steam and SteamVR, and run SteamVR once. Pair the
   controllers in your Bluetooth settings: hold PS and Create on the left one, PS and Options on the right one, until the light
   flashes. If you want the real controller models in SteamVR, install Sony's PlayStation VR2 App from Steam now.
2. **Get the app.** Download the AppImage from the
   [latest release](https://github.com/mkooner/PSVR2-DriverKit/releases/latest) and run it:
   ```
   chmod +x PSVR2-DriverKit-x86_64-*.AppImage
   ./PSVR2-DriverKit-x86_64-*.AppImage
   ```
   Or build it from source:
   ```
   git clone https://github.com/mkooner/PSVR2-DriverKit.git
   cd PSVR2-DriverKit && ./install-deps.sh
   cd launcher-gui && cargo build --release
   ./target/release/PSVR2-DriverKit
   ```
3. **Install dependencies.** This button, on the Compile Driver tab, installs the packages and the udev rules that let you use
   the headset without root. It asks for your password.
4. **Compile Driver.** Downloads the latest version and builds it into `~/.local/share/PSVR2-DriverKit`. Press it again
   later to update.
5. **Register our driver.** From now on Steam starts SteamVR with the PS VR2.
6. **Turn on PS VR2 features,** once, with SteamVR closed. This adds Room View and the camera near your walls.
7. **Start SteamVR,** hold both controllers in front of you for about 5 seconds, and draw your play area under Playspace in the
   dashboard.

If games show late frames, set **GPU queue** to High Priority on the same tab. It lets SteamVR fill in the frames a game
misses. For Windows VR games, [UMU-Proton](https://github.com/Open-Wine-Components/umu-proton) works best.

The [installation guide](docs/psvr2-installation.md) has the options, updating and uninstalling.

## Windows 11

It's the same driver, but it's new there: so far it has been used on one PC, with an NVIDIA RTX 5080. The setup program itself hasn't
been tried with a headset yet; the unpacked zip has.

1. **Install Sony's PlayStation VR2 App** from Steam, and SteamVR for SteamVR games. Pair both controllers in Windows' Bluetooth
   settings, with the same buttons as on Linux.
2. **Download** one of these from the [latest release](https://github.com/mkooner/PSVR2-DriverKit/releases/latest):
   - `PSVR2-DriverKit-<version>-setup.exe`. Close SteamVR first. It registers our driver and switches Sony's off in SteamVR, and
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

## Known limitations

- **Hand tracking:** shelves, cables, busy patterns, moving people or a dim room make it less reliable. Hands can get lost in very
  fast movements or at the edge of the view. A hand can also slide off for a moment and jump; we don't know the cause yet.
- **Controllers:** bright sunlight interrupts their tracking, and they take about 5 seconds to start.
- **Intel Arc on Linux:** SteamVR can't fill in missed frames, and Room View can crash its compositor.
- **Mixed reality games on SteamVR** need Direct mode, which is only on Linux. Tested with native OpenXR games, not yet through
  Proton.
- **Wayland:** SteamVR's own Desktop panel stays blank
  ([a SteamVR bug](https://github.com/ValveSoftware/SteamVR-for-Linux/issues/693)). Use WayVR instead.
- **Windows:** with Room View open, the controllers and dashboard can seem to move when you move your head.

## Help and documentation

| | |
|---|---|
| Something doesn't work | [Troubleshooting](docs/troubleshooting.md), [FAQ](docs/faq.md), [Discord](https://discord.gg/hBH6unnwT) |
| Report a bug (logs are required) | [Bug report](https://github.com/mkooner/PSVR2-DriverKit/issues/new?template=bug_report.yml) |
| Ask for a feature | [Feature request](https://github.com/mkooner/PSVR2-DriverKit/issues/new?template=feature_request.yml) |
| Guides | [Installation](docs/psvr2-installation.md), [SteamVR](docs/psvr2-steamvr-linux.md), [OpenXR](docs/psvr2-openxr-linux.md), [controllers](docs/psvr2-sense-controllers.md), [eye tracking](docs/psvr2-eye-tracking.md), [passthrough](docs/psvr2-passthrough.md), [Wayland and X11](docs/psvr2-wayland.md) |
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

On Linux (for Windows see [windows/README.md](windows/README.md#building)):

    cmake -S monado -B monado/build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo
    ninja -C monado/build                        # monado-service, the SteamVR driver, tests
    (cd launcher-gui && cargo build --release)   # launcher-gui/target/release/PSVR2-DriverKit

The scripts find the build through `~/.config/PSVR2-DriverKit/driver.env`, which Compile Driver writes. For a build
of your own, set `MONADO_BUILD=$PWD/monado/build`. Logs go to `logs/`.

### Repository layout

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

## License

[Boost Software License 1.0](LICENSE), like Monado. Third-party components keep their own licenses (see Credits).

Hand tracking includes UmeTrack's models and code ported from it, under [CC BY-NC 4.0](models/umetrack/LICENSE): a driver
compiled with hand tracking is for non-commercial use. Those files say so at their top.
