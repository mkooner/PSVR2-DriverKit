<!--
Release notes template. Copy into a new GitHub release and fill in every section. Leave a section out rather than
guess. Only list hardware someone actually tested this version on. Mark the release as a pre-release unless it has
been tested on a headset.
-->
# PSVR2-DriverKit vX.Y

Released YYYY-MM-DD.

Open-source PlayStation VR2 (PSVR2) driver for Linux, macOS and Windows 11, based on Monado: SteamVR on Linux and Windows, OpenXR on all
three, with 6DoF headset and Sense controller tracking, hand and eye tracking, passthrough and haptics.

## New features
- **Feature** (Linux / macOS / Windows; fully supported, with limitations, experimental or untested): what it does and how to turn it on.
  Its row in `site/features.json` says the same.

## Fixes
- What was wrong, what changed. Link the issue: #NN.

## Known limitations
- Carry over the ones still true from the README's Known limitations.

## Supported systems
- **Linux:** automatic package install: Arch-based (pacman), Debian-based (apt), Fedora-based (dnf).
  Tested for this release: <distribution, desktop, session type>.
- **macOS** (preview build): M4 chip or newer, macOS 15 or newer.
- **Windows 11:** NVIDIA; AMD and Intel are untested.

## Tested hardware
| GPU / driver | Desktop | Result |
|---|---|---|
| <GPU, driver version> | <desktop, Wayland/X11> | <what was tested and how it went> |

## Install
- **Linux:** https://mkooner.github.io/PSVR2-DriverKit/installation/
- **macOS:** https://mkooner.github.io/PSVR2-DriverKit/macos/
- **Windows 11:** https://mkooner.github.io/PSVR2-DriverKit/windows/

## Upgrade
- **Linux, ready-made:** unpack the new download, open it and press **Register our driver**.
- **Linux, compiled:** run **Compile Driver** again in your DriverKit (`<install folder>/kit`). It updates and rebuilds in place.
- **macOS:** quit the app and replace it with the new one.
- **Windows 11:** run the new setup program, or unpack the new zip.

## Downloads
The Release workflow puts these files, and a table like this one, in the draft. GitHub shows each file's SHA-256 beside it.

| Your computer | File |
|---|---|
| Linux, nothing to compile | `PSVR2-DriverKit-X.Y-Linux-Portable-x64.tar.gz` |
| Linux, compiles the driver on your PC | `PSVR2-DriverKit-x86_64-vX.Y.AppImage` |
| Mac with an M4 chip or newer, macOS 15 or newer | `PSVR2-DriverKit-X.Y-macOS-arm64.zip` |
| Windows 11, setup program | `PSVR2-DriverKit-X.Y-Windows-Setup.exe` |
| Windows 11, without installing | `PSVR2-DriverKit-X.Y-Windows-Portable-x64.zip` |
