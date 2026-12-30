# How to install the PSVR2 driver on Linux, macOS and Windows

**On a Mac, go to [macOS](#macos), and on Windows 11 to [Windows 11](#windows-11).** Everything before them is for Linux.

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
  or compile again afterwards. The ready-made download copies them when you open it for the first time. Without it everything works, but SteamVR shows generic controllers.
- **Pair the Sense controllers** in your Bluetooth settings once: hold **PS + Create** on the left one, **PS + Options**
  on the right one, until the light flashes.

## Option A: the ready-made download (nothing to compile)

1. Download `PSVR2-DriverKit-<version>-Linux-Portable-x64.tar.gz` from the
   [latest release](https://github.com/mkooner/PSVR2-DriverKit/releases/latest).
2. Unpack all of it into a folder you keep, in your home folder:
   ```
   tar -xzf PSVR2-DriverKit-*-Linux-Portable-x64.tar.gz -C ~
   ```
3. Open `PSVR2-DriverKit` in that folder. The first time, it checks whether the driver runs on your system. If it can't, the
   app says so: go on with option B.
4. On the Compile Driver tab, press **Set XR Hardware Rules** and give your password. It installs the udev rules, without which only
   root can open the headset and the controllers. It turns off controllers that are on, so press PS on them afterwards.
5. Go on with step 3 of [the Compile Driver tab](#the-compile-driver-tab), **Register our driver**.

Hand tracking is included. Recolor camera isn't: that needs a driver you compile. Every build of it is test-started on Ubuntu 22.04 and 24.04,
Debian 12 and 13, Fedora 43 and Arch Linux, without a headset.

If you compile a driver later, that one is used. `./PSVR2-DriverKit --use-this` in the folder goes back to the ready-made one.

## Option B: the AppImage (compiles the driver on your PC)

1. Download `PSVR2-DriverKit-x86_64-<version>.AppImage` from the
   [latest release](https://github.com/mkooner/PSVR2-DriverKit/releases/latest).
2. Make it executable and run it:
   ```
   chmod +x PSVR2-DriverKit-x86_64-*.AppImage
   ./PSVR2-DriverKit-x86_64-*.AppImage
   ```
3. Continue with [the Compile Driver tab](#the-compile-driver-tab).

## Option C: from source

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

Run **Compile Driver** again. It updates the repository copy and rebuilds everything in place. With the ready-made download, get the
new version instead, unpack it, open it and press **Register our driver** again.

Coming from version 0.5 or older: draw your play area once more in SteamVR's **Playspace** menu. The driver recognises your
room by a saved map, and one from an older version has to be made again.

## Uninstalling

DriverKit → Compile Driver tab → **Unregister**, then delete the install folder (default
`~/.local/share/PSVR2-DriverKit`) and `~/.config/PSVR2-DriverKit`. The app menu entry disappears with the folder; its
files are `~/.local/share/applications/PSVR2-DriverKit.desktop` and `psvr2-driverkit.png` in
`~/.local/share/icons/hicolor`. If you no longer want the udev rules, remove
`/etc/udev/rules.d/70-xrhardware.rules`.

## macOS

**This is a preview build:** early access, so expect changes and rough edges. It's for Macs with an M4 chip or newer, since version 0.7,
and nothing has to be compiled.

There's no SteamVR on the Mac. Games run on Monado, our OpenXR service, and you start them from the app.

### What you need

- A Mac with an **M4 chip or newer**, and macOS 15 or newer.
- **For the picture:** a USB-C port with DisplayPort 1.4 output, and a USB-C to DisplayPort cable.
- **For the headset's cameras:** another port with USB 3. Hand and controller tracking need them.
- Sony's PS VR2 PC adapter with its power supply.
- **4000 × 2040 at 90 Hz.** The headset only switches to VR when the Mac sends it that. A Mac that can't, such as the MacBook Neo,
  can still run the app with the simulated headset, which shows the picture in a window.

### Install it

1. Connect the adapter to its power supply, to the Mac's DisplayPort output with the USB-C to DisplayPort cable, and to the USB 3
   port. Turn the headset on.
2. Pair both Sense controllers: System Settings → Bluetooth. Hold **PS + Create** on the left one, **PS + Options** on the right one,
   until the light flashes.
3. Download `PSVR2-DriverKit-<version>-macOS-arm64.zip` from the
   [latest release](https://github.com/mkooner/PSVR2-DriverKit/releases/latest), unpack it, move `PSVR2-DriverKit` to Applications and
   open it.
4. **macOS may warn you the first time,** because the app isn't signed with an Apple Developer ID. If it doesn't open, go to System
   Settings → Privacy & Security and choose **Open Anyway**. Download it only from the releases page above.
5. Look at **What macOS needs** on the **Driver** tab: it says if the driver, the headset or its screen isn't ready.

### Start VR

On the **Launcher** tab, choose **PS VR2** beside Headset, then press **Start Monado OpenXR**. Choose **Simulated** there to try the app
without a headset. The choice can't be changed while Monado runs: press **Stop Monado OpenXR** first.

Hand tracking is off by default. Turn it on in the **Settings** tab, under OpenXR settings, and start Monado again.

### Play PC VR games

**Once, get the tools:**

1. Open the **Driver** tab. **Windows PCVR Tools** is at the top.
2. The tools need **Rosetta**, Apple's add-on for Intel programs. If it's missing, the app shows a line to paste into Terminal.
3. Press **Download all** (about 220 MB). That gets the recommended version of each tool:

| Tool | What it's for |
|---|---|
| Wine | Runs Windows programs |
| OpenXR bridge | Connects Windows VR games to our driver |
| DXMT | DirectX 10 and 11 games |
| Vulkan (MoltenVK) | Vulkan games; comes with Wine |
| Xrizer | SteamVR games, experimental |

**On macOS 15, choose another DXMT first.** The recommended one needs macOS 26, so **Download all** stops there. In the DXMT list, pick
**2026-12-10 (9e55a0d)**, which is made for macOS 14 and newer, and press **Download** beside it. Then press **Download all** for the
rest. We haven't tried games with that version.

**Then, for each game:**

1. On the **Launcher** tab, press **Start Monado OpenXR**.
2. Under **Direct Windows Executable**, press **Browse...** and pick the game's `.exe`, or drop it on the window.
3. Beside Graphics, choose **DirectX** or **Vulkan**, whichever the game uses.
4. Press **Launch Windows app**. The first start after a download takes about 20 seconds longer.

**Stop Windows app** closes the game. If a game doesn't start or looks wrong, try another version of a tool on the Driver tab. Your
games and saves stay when you change or remove tools; **Open the Windows drive** shows where they are.

**SteamVR games (experimental):** with the tools downloaded, press **Detect Xrizer** on the Launcher tab and tick **Use Xrizer**. Then
start the game's `.exe` as above. SteamVR isn't needed.

**What doesn't work in VR yet:** DirectX 12 games, OpenGL games, and games with anti-cheat.

### Use Alloy or CrossOver

Download the tools as above and press **Start Monado OpenXR**. Then choose the launcher under **Native macOS App** and press
**Launch app**.

- **Alloy:** add your game in Alloy and press Play as usual. VR games go to our driver by themselves, and nothing in Alloy or your
  games is changed. This only works when you open Alloy from our app.
- **CrossOver:** open it from our app. If a game doesn't reach the headset, start its `.exe` under
  **Direct Windows Executable**.

Mac apps that use OpenXR themselves start the same way.

### What isn't there yet

SteamVR and what belongs to it (Room View, play area, layouts for older games), WayVR, colour passthrough (Recolor camera), and the
Sense controllers as a gamepad for flat games. The app shows them greyed out, with the reason.

### Update, uninstall and logs

- **Update:** quit the app, download the new version and replace the old one. Settings, tools and games stay.
- **Uninstall:** press **Stop Monado OpenXR**, quit the app and delete it. Your settings are in `~/.config/PSVR2-DriverKit`, the logs in
  `~/Library/Logs/PSVR2-DriverKit`, and the tools in `~/Library/Application Support/PSVR2-DriverKit`. **That last folder also holds the
  Windows drive with games and their saves:** copy what you want to keep before you delete it.
- **If something doesn't work:** press **Collect logs for a report** on the Settings tab and attach the file to a
  [bug report](https://github.com/mkooner/PSVR2-DriverKit/issues/new?template=bug_report.yml), so we can fix it.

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
