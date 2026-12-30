# PSVR2 troubleshooting on Linux, macOS and Windows

Common problems with PSVR2-DriverKit and how to fix them. For [macOS](#macos) and [Windows 11](#windows-11) see the end of this page. If yours isn't here, open an issue with your logs:
<https://github.com/mkooner/PSVR2-DriverKit/issues/new/choose>

## Getting logs

Start SteamVR from DriverKit → Launcher → **Start SteamVR**, or run `launch-steamvr.sh` from the kit folder.
When SteamVR exits, the logs are collected in `<install folder>/kit/logs/` (default
`~/.local/share/PSVR2-DriverKit/kit/logs/`) and summarized in the terminal: stages, startup timeline, headset
tracking resets, headset presence. The [bug report form](https://github.com/mkooner/PSVR2-DriverKit/issues/new?template=bug_report.yml)
says which files to attach, for SteamVR, Monado and Compile Driver.

## The controllers aren't found

- **udev rules missing:** the pre-flight list says `no udev rules for the PS VR2 and Sense controllers`. Press
  **Set XR Hardware Rules** (Compile Driver tab), then PS on each controller. The rules only count from when a controller
  connects, so that button turns off the ones that are on. With `./install-deps.sh` from a terminal, turn Bluetooth off
  and on yourself.
- **Not connected:** `paired but not connected: press its PS button`. Press PS on each controller.
- **Never paired:** hold **PS + Create** (left) or **PS + Options** (right) until the light flashes, and pair it in your Bluetooth settings.
- **Tracking takes a few seconds:** hold both controllers in front of the headset. They need about 5 s to start.

## Something else holds the headset

The pre-flight list stops with one of these:

- `SteamVR is already running`: close it first.
- `monado-service is running`: the SteamVR driver runs Monado itself. Stop the other one.
- `Ignition server (Sony driver helper) is running`: left over from running Sony's Windows driver through
  Wine/Proton. Stop it (`pkill -f ignition_server.exe`).

## The picture flickers or judders when frames are late

- SteamVR needs a **high-priority GPU queue** for async reprojection. In the pre-flight list,
  `[??] SteamVR may not use a high-priority GPU queue` means it's missing. Press DriverKit → Compile Driver tab →
  SteamVR features → **GPU queue: High Priority**.
- **Intel Arc:** SteamVR can't get async reprojection with Intel's Linux drivers. With `xe` the priority is refused;
  with `i915` there's no separate compute queue. Lower the game's settings or the render size, so frames arrive on
  time.
- Lower Launcher → Headset Modes → Render size per eye if your GPU can't keep up.

## SteamVR crashes when Room View or room setup opens (Intel Arc)

On Intel Arc, SteamVR's compositor can crash while it builds the camera view (a Mesa driver issue). Set Settings →
**Headset cameras in SteamVR** to `off`. You lose Room View, but everything else works.

## Compile Driver fails

- Run **Install dependencies** first. Missing packages are the usual cause.
- **"the DriverKit app wasn't updated: Rust ... is too old"** is only a warning: the driver is compiled and installed, it
  doesn't use Rust. The app needs Rust 1.85 or newer, and Linux Mint 22 and Ubuntu 24.04 install 1.75, so you go on using
  the one you have. To update it too, run the commands shown (on those: `sudo apt install rustup`, then
  `rustup default stable`) and press Compile Driver again.
- Hand tracking needs OpenCV and onnxruntime. Without them (Ubuntu 24.04 has no onnxruntime package, for example) the
  driver is built without hand tracking, and Compile Driver's output says so.
- Include the logs from the install folder (default `~/.local/share/PSVR2-DriverKit/`): `download.log`,
  `configure.log`, `compile.log`, `driverkit-build.log` and `compile-output.log` (everything Compile Driver showed),
  whichever exist.

## SteamVR can't connect to the headset's display on X11

SteamVR says it can't connect to the headset display, and `logs/vrcompositor.txt` in Steam's folder has
`Failed to acquire xlib display`: the desktop uses the headset as a monitor. The driver turns it off there by itself
(look for `X11:` in the driver's log). If that isn't enough, turn the headset off in your desktop's display settings.

## A game opens on the desktop instead of the headset

- Start SteamVR **first**, wait for its home, then the game.
- Windows games through Proton: use [UMU-Proton](https://github.com/Open-Wine-Components/umu-proton), and check that
  the game supports OpenVR or OpenXR. Its log says which VR backends it tried.

## SteamVR's Desktop panel is blank

That's a SteamVR issue on Wayland ([#693](https://github.com/ValveSoftware/SteamVR-for-Linux/issues/693)). Use WayVR
instead: see [Wayland](psvr2-wayland.md).

## Steam from Flatpak or Snap

These break the headset's display lease and reprojection. Use your distribution's native Steam package.

## Head position jumps once after starting

The headset resets its own tracking once in the first 10–30 s. The driver carries the position over the reset, so
it shouldn't jump. If it does, send logs: the summary's "Headset tracking resets" section shows it.

## The driver doesn't recognise your room after an update

A saved map from version 0.5 or older has to be made again: draw your play area once more in the SteamVR dashboard's
**Playspace** menu. Room recognition is experimental.

## A hand slides off or disappears

- Use a well-lit area with a plain background, and keep other people and moving things out of view.
- A hand can slide off for a moment and jump, even then. The cause isn't known yet. If it stays away, hold it in front of the
  headset until it appears again.

## macOS

- **macOS doesn't open the app:** it isn't signed with an Apple Developer ID. Go to System Settings → Privacy & Security and choose
  **Open Anyway**. Download it only from the [releases page](https://github.com/mkooner/PSVR2-DriverKit/releases).
- **"macOS doesn't offer 4000x2040":** this Mac, or its cable or adapter, can't give the headset its VR picture. Use a USB-C port with
  DisplayPort 1.4 output. **Flat screen** in Settings may still show a flat picture, without VR.
- **No hand or controller tracking:** the headset's cameras need a USB 3 port. Connect the adapter to another port.
- **Rosetta isn't installed:** paste the line the app shows on the Driver tab into Terminal. PC VR games need it.
- **Download all stops at DXMT:** the recommended version needs macOS 26. On macOS 15,
  [pick another one](psvr2-installation.md#play-pc-vr-games).
- **A PC VR game doesn't start:** press **Start Monado OpenXR** first, and check that DirectX or Vulkan is the one the game uses.
  DirectX 12, OpenGL and anti-cheat games don't work in VR yet. Another version of Wine or DXMT may help.
- **A game in Alloy opens on the Mac's screen:** open Alloy from our app, with Monado OpenXR running and the tools downloaded.
- **Tools can't be changed:** close every Windows program first.
- **Logs** are in `~/Library/Logs/PSVR2-DriverKit`. **Collect logs for a report** on the Settings tab makes one file to attach. Read it
  before you send it.

## Windows 11

- **Windows warns about the setup or the app:** they aren't signed. Download them only from the
  [releases page](https://github.com/mkooner/PSVR2-DriverKit/releases) and compare the file's SHA-256 with the release notes.
- **DriverKit's Driver tab says that something isn't ready:** it says what to do beside it. The headset's USB driver comes with
  Sony's PlayStation VR2 App from Steam.
- **DriverKit says that a file isn't in its folder:** unpack the whole zip into one folder and open the app there.
- **A controller doesn't connect:** see [pairing on Windows](../windows/controller-pairing.md).
- **Start Monado OpenXR shows no picture:** close SteamVR and Sony's app, press **Stop Monado OpenXR**, then start it again.
  Only NVIDIA cards have been tried.
- **SteamVR shows no picture after Monado OpenXR:** press **Stop Monado OpenXR** and wait until it says "Stopped". If the
  headset stays dark in SteamVR, turn it off and on, then restart the PC.
- **Logs** are in `kit\logs` in DriverKit's folder. They contain your Windows user name in file paths and device serial
  numbers.

[Compatibility](compatibility.md) · [FAQ](faq.md) · [Installation](psvr2-installation.md)
