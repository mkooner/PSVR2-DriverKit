# windows/: building, installing and running the driver on Windows

This folder is the Windows side of the kit: build script, setup guides, the DriverKit app's Windows parts and the packaging.
Linux uses none of it; there `build-driver.sh`, `install-deps.sh`, `udev/` and the `.sh` scripts do these jobs.

The driver has been built and run on a Windows 11 PC with a real PS VR2 since 2026-12-24. What has run and what hasn't is
listed under "What has run on Windows".

**Graphics cards.** Windows: only NVIDIA graphics cards are supported for now. The code for AMD and Intel is in, but has never
run on such a card; testers are welcome (see "Testing on an AMD or Intel card").
On an NVIDIA card both ways have shown a game in the headset: SteamVR with our driver, and our own service (`monado-service`,
OpenXR without SteamVR), started from the DriverKit app. NVIDIA's driver hides the headset's display from Windows; the app
switches it over for the service and back afterwards (`headset-display.md`).

## Using the zip

The zip (`PSVR2-DriverKit-<version>-Windows-Portable-x64.zip` in the releases, `...-windows-x64.zip` as `package.ps1` names it) has
the app, both ways into VR and the models; nothing has to be compiled.

1. Windows needs Sony's WinUSB driver for the headset, which the PlayStation VR2 App from Steam brings, and both Sense
   controllers paired in its Bluetooth settings (`controller-pairing.md`). The app's Driver tab says what is missing.
2. Unpack everything together into one folder: the app only uses the driver beside it.
3. Open `PSVR2-DriverKit.exe`.
4. Press Start SteamVR. Our driver is used for that session even if Sony's is installed, and the list of drivers is put back
   afterwards.
5. Only to start SteamVR from Steam: press Register our driver once, in the Driver tab. It asks before it takes Sony's off
   SteamVR's list.
6. OpenXR apps without SteamVR: close SteamVR, press Start Monado OpenXR, then Launch app.

## Contents

**Build**

| File | What it is | When you need it |
|---|---|---|
| `build-driver.ps1` | Builds and installs the driver with Visual Studio 2022 and vcpkg, fetches ONNX Runtime, puts the hand tracking models in place. `-SteamVRPlugin` adds the SteamVR plugin, and the OpenVR tools for the DriverKit app and its scripts | Any build of the driver |
| `deploy-layout.md` | Which DLLs sit next to `monado-service.exe` and where each comes from | Packaging, or a DLL that isn't found |

**Headset and controllers**

| File | What it is | When you need it |
|---|---|---|
| `winusb-binding.md` | How the headset (`054c:0cde`) gets the WinUSB driver: with Sony's package (Route A, recommended), or with Zadig or our own INF (Route B) | Before the headset is opened for the first time |
| `psvr2-winusb.inf` | **DRAFT** of our own INF for the 7 interfaces the driver uses | Only for Route B; read `winusb-binding.md` first |
| `controller-pairing.md` | Pairing the Sense controllers in Windows Settings, connected versus only paired, troubleshooting | Before the controllers are used |
| `hardware-session.md` | The hardware session D1-D4 in plain words: what you do, how long it takes, what is written to the devices, how to stop | Before the session |
| `hardware-session.ps1` | Runs that session, one stage per step, and judges each criterion from the logs and recordings | With the devices |

**SteamVR**

| File | What it is | When you need it |
|---|---|---|
| `steamvr-plugin.md` | The SteamVR plugin: what is off on Windows and why, its settings, files and tests | Building, using or testing the plugin |

**OpenXR without SteamVR**

| File | What it is | When you need it |
|---|---|---|
| `setup-openxr.md` | Making Monado the OpenXR runtime: `XR_RUNTIME_JSON` for one program (recommended for testing), or the registry for all | First OpenXR program on `monado-service` |
| `openxr-runtime-activate.reg` | The registry entry for all programs. **Note the old value first:** the file replaces it and doesn't keep it. How to put it back is in the file and in `setup-openxr.md` | Only after `setup-openxr.md`'s caveats |
| `headset-display.md` | How `monado-service.exe` gets the headset's own display, which NVIDIA's driver hides from Windows: the DriverKit app switches it over. Also a registry change that was proposed before that, its price and how to undo it, and the way for AMD and Intel | No picture in the headset; before `headset-display.ps1 apply` |
| `testing-amd-intel.md` | For people with an AMD or Intel card: how to try `monado-service` from the app, and what to send. Also in the package's `kit` folder | Testing on such a card |
| `headset-display.ps1` | `show` and `status` only look; `apply` and `undo` make and remove that change (administrator). Never applied on a real PC yet | Only after reading `headset-display.md` |
| `tests/headset-display.tests.ps1` | Tests what `apply` and `undo` write and remove, on a stand-in registry key | After a change to the script |

**Scripts of the DriverKit app**

| File | What it is | When you need it |
|---|---|---|
| `app-scripts.md` | Every script below: what it does, what each setting does on Windows, and what to do if Sony's driver isn't back after SteamVR | Before starting a script by hand, or after a session that was cut off |
| `launch-steamvr.ps1`, `stop-steamvr.ps1` | Start SteamVR with our driver for one session and put Sony's back afterwards (`-Restore` does it after a crash); end SteamVR | Started by the app, or from PowerShell |
| `launch-openxr.ps1` | Runs one OpenXR program on `monado-service`, without SteamVR | From PowerShell |
| `run-test.ps1`, `summarize.ps1` | A controller tracking test with a log, and the summary of such a log | Looking for faults |
| `openvr_paths.ps1`, `driverkit-common.ps1`, `send-console.ps1`, `cpusample.ps1`, `gesture_prompts_windows.py` | Used by the scripts above: SteamVR's list of drivers, shared functions, asking a program to end, CPU use, spoken prompts | Not started by themselves as a rule |
| `launch-dev.ps1`, `install-recolor.ps1` | For developers: SteamVR with a development build; what the recolor helper needs. Nothing uses the second one yet: that helper isn't available on Windows | Development |
| `tests/test-app-scripts.ps1`, `tests/stand-ins.cs`, `tests/check_analysis.py` | Test the scripts with stand-ins for SteamVR and the driver | After a change to a script |

**DriverKit app and package**

| File | What it is | When you need it |
|---|---|---|
| `driverkit-app.md` | The DriverKit app on Windows: its functions and settings, what it expects from the scripts, the Driver tab and package, open decisions | Working on the app, its scripts or packaging |
| `package.ps1` | Makes the package for users from an install folder of `build-driver.ps1`: driver, DriverKit app, models, scripts, licences, `package.json` with SHA-256 hashes, zip. Uploads nothing | A build is to be given to someone |
| `psvr2-driverkit.ico`, `psvr2-driverkit-tray.ico`, `make-icons.py` | The app's icons, made from the same pictures as on Linux | After a change to `launcher-gui/assets/icon` |

## Building

From a normal PowerShell window in this folder:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\build-driver.ps1 -VcpkgRoot C:\vcpkg -SteamVRPlugin -Install
```

Without `-SteamVRPlugin` you get `monado-service.exe` only.

- You need Visual Studio 2022 or its Build Tools with C++, the Vulkan SDK, a full clone of vcpkg, Ninja and CMake. Not CMake
  4.5.0-rc1: a fault in it slows `ctest` so much that two tests fail. 4.5.2 is fine.
- vcpkg fetches Ceres and OpenCV by itself (feature `psvr2-windows` in `monado/vcpkg.json`).
- Don't start it from inside a packaged app: Windows can give such an app a private copy of `%LOCALAPPDATA%`, and the hand
  tracking models then land where the driver doesn't find them.
- Only one program can use the headset at a time: `monado-service.exe`, our plugin in SteamVR, or Sony's plugin.

## What has run on Windows

One PC, Windows 11, NVIDIA graphics card (RTX 5080). As of 2026-12-24; the two lines about `monado-service.exe` and its picture
on NVIDIA as of 2026-12-25.

| Part | Has run | Not yet |
|---|---|---|
| `build-driver.ps1` | `-VcpkgRoot ... -Install` | `-PrefixPath` |
| The same with `-SteamVRPlugin` | with one line changed, so that the tests were built too | exactly as it is here |
| The driver's tests (`ctest`), with the plugin | all parts in `main` together (`55e4c52`): 99 of 100 pass; `tests_joint_estimator` fails, on Linux too | |
| Headset over USB | with Sony's WinUSB driver, not worn: all 7 interfaces, 41 s without a reset | Zadig, our own INF; 30 minutes without a reset as a test |
| Controllers | paired over Bluetooth, both answer and vibrate; a game played with both in SteamVR | the session's own test together with the headset (`d2`) |
| `hardware-session.ps1` | `check`, `controllers`, `d1` with the real devices | `d3a`, `d4`, `d2`, `d3b` with somebody wearing the headset |
| SteamVR plugin | picture in the headset, a game with both controllers, hand tracking, see-through (Room View) | the newest build with the headset on: newer hand tracking, newest rule for the head's position. Open: with Room View on, controllers and dashboard seem to move with the head (`steamvr-plugin.md`) |
| `monado-service.exe` | OpenXR programs with simulated devices; a game (Wind Waker VR) in the real headset, started from the app | `XRT_COMPOSITOR_FORCE_MSWIN=true` (a window on the monitor, the headset stays dark) with the headset |
| Its picture on the headset's own display, NVIDIA | in a real headset, with driver 621.01: 4000x2040, at 90 and at 120 Hz, about two minutes each. The app had switched the headset over, and back afterwards | SteamVR after it more than once: at first it couldn't get the display, cause not proven; with the changed Stop it worked once on a real headset, 2026-12-25 (`headset-display.md`); longer sessions; other NVIDIA cards and driver versions; the service started without the app, which has to have the display shown to Windows first. `headset-display.ps1`: only `show` and `status` have run on the real PC |
| Its picture on the headset's own display, AMD and Intel (needs Windows 11) | its tests pass, with stand-ins for the display. On the test PC's RX 480 (too old for the PS VR2) the pictures went from Vulkan to Direct3D with the right colours, off screen | everything with a headset, on any AMD or Intel card |
| `headset-display.ps1` in its newer form, which names the result (A to D) | its 185 tests, on a stand-in registry key | `apply` and `undo` on the real PC |
| `XR_RUNTIME_JSON` | yes | the registry entry (`openxr-runtime-activate.reg`) |
| `launch-steamvr.ps1` | real SteamVR sessions, from a developer's copy of an earlier version; Sony's driver was back afterwards | the version here with the real SteamVR; SteamVR's own restart button; Ctrl+C early in the start; started by the installed app |
| The other scripts | with stand-ins (`tests/test-app-scripts.ps1`) | with the real SteamVR and headset |
| DriverKit app | runs; 116 tests pass, without a headset | with the real SteamVR; installing, uninstalling and shortcuts on the real user folders |
| The OpenVR tools (`kit\tools\vr*.exe`) and `monado-ctl.exe` | built; without SteamVR, or with SteamVR not running, each tool says so, ends and starts nothing; `monado-ctl` changes the render size of a running service with the simulated headset | the tools with a running SteamVR; `monado-ctl` with the headset |
| `package.ps1` | an earlier version made a package of 176 MB | the version here |

Where `setup-openxr.md` says **EXPERIMENT**, this table is newer.

## Testing on an AMD or Intel card

**`testing-amd-intel.md` is the page for testers**: what they need, the steps in the app, and the one file to send. The
table is for more than that.

Nothing below has been done on such a card with a PS VR2. Nothing refuses a card for its maker; the app's Driver tab
only says that it isn't supported yet. Sony names the RX 5500 XT, RX 6500 XT or later for the PS VR2, and no Intel card.

| Try | What to look at | What to send |
|---|---|---|
| SteamVR with our driver: Start SteamVR in the DriverKit app | Is there a picture in the headset, steady and with the right colours? Do both controllers follow? SteamVR itself shows the picture here, not our code for AMD and Intel | the newest `launcher-steamvr-<time>.log` in the `kit\logs` folder beside the app |
| `monado-service` without SteamVR (Windows 11, SteamVR closed): this is our code for AMD and Intel | the check list at the end of `headset-display.md`, step by step. If Windows doesn't list the headset in step 1, the test ends there; that is worth knowing too | what that check list names. Started from the app instead: the newest `monado-<time>.log` in the same folder |

The check list needs the repository: `headset-display.md` and `headset-display.ps1` are in its `windows` folder, not in the
package. The `monado-service.exe` for it can be the package's (`bin` folder).

With each: the graphics card, its driver's version and the Windows version. The logs contain folder names, so mostly your Windows
user name too, and `monado-<time>.log` the headset's serial number. The app's `report-<time>.txt` has them taken out.

## Linux

Nothing here changes the Linux build:

- No CMake target reads this folder. `monado/src/xrt/targets/steamvr_psvr2/CMakeLists.txt` only names `deploy-layout.md` in
  comments.
- The DriverKit app builds the two `.ico` files into its program, in code that is only compiled on Windows
  (`launcher-gui/src/win/icon.rs`).
- Every script here is a file of its own. The Linux scripts don't call them.
