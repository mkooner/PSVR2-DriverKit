# How to install the PSVR2 driver on Linux and Windows

**On Windows 11, go to [Windows 11](#windows-11).** Everything before it is for Linux.

This guide installs PSVR2-DriverKit: the PS VR2 SteamVR driver, Monado's OpenXR runtime with the PS VR2 drivers, and
the PSVR2-DriverKit app that manages them.

Repository: <https://github.com/mkooner/PSVR2-DriverKit> · Releases:
<https://github.com/mkooner/PSVR2-DriverKit/releases>

![PSVR2-DriverKit, Compile Driver tab](images/driverkit-compile.png)

## Before you start

- **Steam (the native package) and SteamVR.** Run SteamVR once so it creates its settings. The Flatpak and Snap
  versions of Steam break the headset's display lease and reprojection, so they're not supported.
- **The PS VR2 on Sony's PC adapter**, plugged into a DisplayPort output of your GPU and a USB port.
- **Recommended: Sony's PlayStation VR2 App from Steam** (free). The compile step copies its Sense controller models
  and PS VR2 icons from your Steam library, so SteamVR shows the real controllers. Install it **before** compiling,
  or compile again afterwards. Without it everything works, but SteamVR shows generic controllers.
- **Pair the Sense controllers** in your Bluetooth settings once: hold **PS + Create** on the left one, **PS + Options**
  on the right one, until the light flashes.

## Option A: the AppImage (easiest)

1. Download `PSVR2-DriverKit-x86_64-<version>.AppImage` from the
   [latest release](https://github.com/mkooner/PSVR2-DriverKit/releases/latest).
2. Make it executable and run it:
   ```
   chmod +x PSVR2-DriverKit-x86_64-*.AppImage
   ./PSVR2-DriverKit-x86_64-*.AppImage
   ```
3. Continue with [the Compile Driver tab](#the-compile-driver-tab).

## Option B: from source

```
git clone https://github.com/mkooner/PSVR2-DriverKit.git
cd PSVR2-DriverKit && ./install-deps.sh
cd launcher-gui && cargo build --release
./target/release/PSVR2-DriverKit
```

`install-deps.sh` finds your package manager (pacman, apt or dnf) and asks for your password. It
includes OpenCV and onnxruntime for the hand tracking (`--no-hand-tracking` leaves them out). `--list` shows what it would do without
installing anything.

## The Compile Driver tab

1. **Install dependencies.** This runs `install-deps.sh` through a password prompt. It also installs the udev rules
   (`/etc/udev/rules.d/70-xrhardware.rules`, from Monado's xr-hardware). Without them only root can open the
   headset and the controllers, and the controllers aren't found.
2. **Compile Driver.** This downloads the latest version of this repository and builds the SteamVR driver,
   monado-service, the launch scripts and a new copy of DriverKit into one folder (default
   `~/.local/share/PSVR2-DriverKit`). After that, use the new DriverKit in `<install folder>/kit`. The AppImage
   switches to it by itself, and compiling again later updates everything.
   - **Compile Hand Tracking:** ticked by default. Needs Debian 13, Ubuntu 25.04, Fedora 43 or newer, or
     an Arch-based system; elsewhere the driver is built without it. The driver gets several hundred MB bigger.
   - **Compile Camera Recolor (experimental):** off by default. Builds in colour for the camera picture in Mixed Reality
     games; Install dependencies then also downloads ONNX Runtime, its WebGPU plugin and the model (about 290 MB) into
     your home folder. Runs on any GPU with a Vulkan driver.
3. **Register our driver.** From now on Steam starts SteamVR with the PS VR2 driver. Unregister removes only ours.
4. **Turn on PS VR2 features**, once, with SteamVR closed. This switches on SteamVR's camera features: Room View with
   the full camera picture, and the camera view near your play-area walls. Undo restores your previous settings.
5. **Optional: GPU queue, High Priority** (SteamVR features section). This gives SteamVR's compositor the Linux
   capability it needs for a high-priority GPU queue, which async reprojection requires. You choose it yourself; it
   isn't done by default.

## First start

Start SteamVR from Steam, or start a VR game. On the first start, set up your room from the SteamVR dashboard's
**Playspace** menu. Then hold both Sense controllers in front of the headset for a few seconds while their tracking
starts.

## Updating

Run **Compile Driver** again. It updates the repository copy and rebuilds everything in place.

Coming from version 0.5 or older: draw your play area once more in SteamVR's **Playspace** menu. The driver recognises your
room by a saved map, and one from an older version has to be made again.

## Uninstalling

DriverKit → Compile Driver tab → **Unregister**, then delete the install folder (default
`~/.local/share/PSVR2-DriverKit`) and `~/.config/PSVR2-DriverKit`. The app menu entry disappears with the folder; its
files are `~/.local/share/applications/PSVR2-DriverKit.desktop` and `psvr2-driverkit.png` in
`~/.local/share/icons/hicolor`. If you no longer want the udev rules, remove
`/etc/udev/rules.d/70-xrhardware.rules`.

## Windows 11

Nothing has to be compiled on Windows. It's new there and has been used on one PC so far, with an NVIDIA RTX 5080; AMD and
Intel cards are untested ([how to test one](../windows/testing-amd-intel.md)).

### What you need

- Windows 11, an NVIDIA graphics card with a free DisplayPort output, and Bluetooth.
- The PS VR2 on Sony's PC adapter, plugged into the graphics card and a USB port.
- **Sony's PlayStation VR2 App from Steam** (free). It brings the headset's USB driver.
- Steam and SteamVR, for SteamVR games. OpenXR games can also run without them.

### Install it

1. Install Sony's PlayStation VR2 App from Steam.
2. Pair both Sense controllers: Settings → Bluetooth & devices → Add device. Hold **PS + Create** on the left one,
   **PS + Options** on the right one, until the light blinks. [More about pairing](../windows/controller-pairing.md).
3. Download one of these from the [latest release](https://github.com/mkooner/PSVR2-DriverKit/releases/latest):
   - **The setup program,** `PSVR2-DriverKit-<version>-Windows-Setup.exe`. Close SteamVR, open it and press **Install**. It also
     registers our driver with SteamVR, and switches Sony's off there if it's on.
   - **The zip,** `PSVR2-DriverKit-<version>-Windows-Portable-x64.zip`, to use without installing. Unpack all of it into one folder,
     keep everything in it together, and open `PSVR2-DriverKit.exe`.
4. In DriverKit, look at the **Driver** tab: it says if Windows still lacks something.

**Windows will probably warn you** when you open the setup or the app, because they aren't signed. Download them only from
the releases page above. GitHub shows each file's SHA-256 beside it there; `Get-FileHash <file>` in PowerShell shows yours.

### Play

- **SteamVR games:** Launcher tab → **Start SteamVR**. If our driver isn't registered (the zip), it's used for that session
  only, and Sony's is back afterwards. **Register our driver** on the Driver tab makes it stay, so that you can also start
  SteamVR from Steam. Started from Steam, SteamVR doesn't show the 3D hands.
- **OpenXR games without SteamVR:** close SteamVR, press **Start Monado OpenXR**, choose the game and press **Launch app**.
  Press **Stop Monado OpenXR** before you go back to SteamVR.
- On the first start, set up your room from the SteamVR dashboard's **Playspace** menu.

### Update and uninstall

To update, download the new version and install or unpack it the same way. To remove it, use **Uninstall** on the Driver tab,
or Installed apps in Windows' settings. It puts SteamVR's driver and settings back as they were before.

If you only unpacked the zip: press **Unregister** on the Driver tab if you registered our driver, then delete the folder.
Unregister takes only our driver away, so it doesn't put Sony's back on SteamVR's list.

## Next

[SteamVR setup](psvr2-steamvr-linux.md) · [OpenXR without SteamVR](psvr2-openxr-linux.md) ·
[Troubleshooting](troubleshooting.md) · [Compatibility](compatibility.md)
