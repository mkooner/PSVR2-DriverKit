# WinUSB binding for the PSVR2 headset (`054c:0cde`) — Windows

**Status, 2026-12-24: Route A works.** On one Windows 11 PC with Sony's PlayStation VR2 App
installed, its signed WinUSB driver was in place, and our driver opened all 7 interfaces and
received data for 41 s without a reset. **Route B (Zadig, our own INF) has never been tried.**
What is still unknown is marked EXPERIMENT.

## Why binding is needed at all

The driver reaches the headset exclusively through libusb's async API — one interrupt-IN
status stream plus six bulk-IN streams (SLAM, cameras, LED detector, relocalizer, VD,
gaze) plus vendor control requests (`monado/src/xrt/drivers/psvr2/psvr2_protocol.h:19-38`).
Monado's Windows prober is plain `libusb_init` + `libusb_get_device_list`
(`monado/src/xrt/state_trackers/prober/p_libusb.c:19-51`), and libusb on Windows talks to
non-HID devices through a WinUSB/libusbK/libusb-win32 driver bound to the device's
interfaces ([libusb wiki: Windows → Driver Installation](https://github.com/libusb/libusb/wiki/Windows#driver-installation)).
The headset is not HID, so **something must put WinUSB (or an equivalent) on the right
interfaces before `monado-service.exe` can open it**.

The driver claims exactly 7 interfaces and sets alt-setting 1 on the status one
(`interface_list`, `monado/src/xrt/drivers/psvr2/psvr2.c:2139-2147`):

| Interface no. | Name | Endpoint | Source |
|---|---|---|---|
| 3 | SLAM | EP3 (bulk) | `psvr2_protocol.h:19-20` |
| 5 | Gaze | EP 0x85 | `psvr2_protocol.h:22-23` |
| 6 | Camera | EP7 (bulk) | `psvr2_protocol.h:25-26` |
| 7 | Status | EP8 (interrupt), **alt setting 1** | `psvr2_protocol.h:28-29` |
| 8 | LED Detector | EP9 | `psvr2_protocol.h:31-32` |
| 9 | Relocalizer | EP10 | `psvr2_protocol.h:34-35` |
| 10 | VD | EP11 | `psvr2_protocol.h:37-38` |

(Interface numbers are the device's own `bInterfaceNumber` values — the driver claims
them by number on real hardware on Linux and Windows. The others, as seen on Windows on
2026-12-24: 1 is the audio, with Microsoft's `usbaudio` driver; 0, 4, 11 (`MI_0B`) and 12
(`MI_0C`) are more WinUSB interfaces of Sony's package that our driver doesn't use; there is
no `MI_02`.)

## Elevation model (applies to both routes)

- **One-time, elevated:** binding a driver (installing a driver package, running Zadig,
  or importing an INF) requires administrator privileges — this happens once per
  headset-per-machine, at provisioning time.
- **No admin at runtime:** after binding, the headset is an ordinary user-mode device;
  `monado-service.exe` runs as the logged-in user with **no admin rights, no kernel
  driver of our own, no test signing** ([Microsoft: automatic WinUSB installation](https://learn.microsoft.com/en-us/windows-hardware/drivers/usbcon/automatic-installation-of-winusb);
  plan §C Class C item 1). Prior art: PSVR2Toolkit drives this exact headset from a
  userspace SteamVR plugin DLL via libusb — its install is a DLL drop into Sony's
  already-installed tree, nothing more
  ([PSVR2Toolkit Installation wiki](https://github.com/BnuuySolutions/PSVR2Toolkit/wiki/Installation)).

## Route A (recommended): reuse Sony's WinUSB package

Sony's own Windows support flow installs a **signed WinUSB driver package** for the
headset — community-observed during the official PSVR2 App / PC Adapter setup
([r/psvr2 thread](https://reddit.com/r/psvr2/comments/1emxhmh/usb_30_help_psvr2_not_connecting);
the official flow itself is described in the
[r/PSVR firmware thread](https://reddit.com/r/PSVR/comments/1eln1rd/stuck_on_firmware_update_solution_here)).
PSVR2Toolkit then relies on that installed package: its driver is a plain SteamVR
plugin DLL (not a kernel driver) that libusb's WinUSB backend talks to
([Installation wiki](https://github.com/BnuuySolutions/PSVR2Toolkit/wiki/Installation)).

**Procedure:**

1. Install the official **PlayStation VR2 App** for PC and run its headset setup
   (this is also where a firmware update happens, if offered).
2. Let Windows finish enumerating the headset (USB 3.0 port, direct to the PC — not a
   hub; community reports flag bandwidth/selective-suspend issues on bad ports
   ([Troubleshooting wiki](https://github.com/BnuuySolutions/PSVR2Toolkit/wiki/Troubleshooting),
   [r/PSVR2onPC](https://reddit.com/r/PSVR2onPC/comments/1ql7oli/psvr2_only_connects_as_usb_20)).
3. Check the binding (list below).
4. Do **not** uninstall the Sony app/driver afterwards: our driver only needs the WinUSB
   binding, but removing the package removes the binding. (Whether the binding survives
   an app uninstall is itself EXPERIMENT.)

**Why recommended:** Sony's package is signed and in-market; no INF authoring, no
signing ceremony, no test-signing mode. It is also the only route with community
evidence of working raw-libusb access to this headset on Windows (PSVR2Toolkit), and the
one our driver runs with.

## Route B: Zadig or the draft INF (when Route A is unavailable)

Use this when the official app flow is not an option (no adapter, app uninstalled,
headset bound to something else). Two tools, same effect:

### B1 — Zadig (recommended tool for this route)

Zadig is libusb's recommended automated driver installer
([libusb wiki: Windows → Driver Installation](https://github.com/libusb/libusb/wiki/Windows#driver-installation)):

1. Run Zadig (elevated). Options → **List All Devices**.
2. Select the PSVR2 headset entries. **EXPERIMENT — composite caveat:** the headset is
   a composite device; Windows gives each interface its own child node under
   `usbccgp.sys`, so the 7 vendor interfaces appear as separate entries
   ([libusb wiki: Development Considerations](https://github.com/libusb/libusb/wiki/Windows#development-considerations)).
   Bind WinUSB to each of the 7 the driver claims (interface numbers 3, 5, 6, 7, 8, 9,
   10 — match them by the hardware ID `MI_xx` suffix, hex: `MI_03`, `MI_05`, `MI_06`,
   `MI_07`, `MI_08`, `MI_09`, `MI_0A`), and **leave the others alone** (`MI_00`, `MI_01`,
   `MI_04`, `MI_0B`, `MI_0C`).
3. Install WinUSB for each selected interface. Zadig writes the `DeviceInterfaceGUIDs`
   registry value itself — required for libusb to enumerate composite devices properly
   ([libusb wiki: Known Restrictions](https://github.com/libusb/libusb/wiki/Windows#known-restrictions)).
4. Fallback driver if WinUSB hits a wall: Zadig also offers libusbK ("only if you hit
   WinUSB limitations" — libusb wiki). Plan §C names libusbK and Sony-app provisioning
   as the R1 mitigations.

### B2 — draft INF (`psvr2-winusb.inf` in this folder)

**DRAFT — do not treat as production.** It follows Microsoft's universal WinUSB INF
template ([Microsoft: WinUSB installation → Writing a custom INF](https://learn.microsoft.com/en-us/windows-hardware/drivers/usbcon/winusb-installation#writing-a-custom-inf-for-winusb-installation))
with the 7 interface IDs from the driver's own table. Open points, all EXPERIMENT:

- **Composite behavior is the plan's open question 1.** Whether binding these 7 vendor
  interfaces to WinUSB with our own INF coexists cleanly with Windows' and Sony's drivers on
  the others is unverified. (Sony's package binds all of them but the audio to WinUSB.)
- **Signing:** a driver package normally needs a signed catalog to install on Windows
  ([Microsoft: WinUSB installation](https://learn.microsoft.com/en-us/windows-hardware/drivers/usbcon/winusb-installation)
  — "This file is required to install WinUSB on Windows"). Options for the experiment:
  Hardware Dev Center Dashboard test signing, or test-signing mode on the machine
  (`bcdedit /set testsigning on`, which puts a desktop watermark and weakens
  verification). **The plan's open question on unsigned-INF install practice is
  unresolved — record what actually happens on the Windows machine.**
- The INF's `DeviceInterfaceGUIDs` value carries a one-off generated GUID
  (`{CCE83F80-2F68-42BD-83CC-18A4E3F87139}`); Microsoft's guidance is to generate a GUID
  per device/protocol change — reuse Zadig's convention of one GUID per bound device if
  you prefer.
- The interface IDs assume the driver's `bInterfaceNumber` values map 1:1 onto the
  device's `MI_xx` hardware-ID suffixes (they do by USB spec for a single-configuration
  device). Seen on Windows: all seven are there under these IDs.

Install path for B2: Device Manager → update driver on each interface node → browse to
the folder → (or `pnputil /add-driver psvr2-winusb.inf /install`, elevated).

## What to check in Device Manager after binding (either route)

1. **Seven** interface nodes under the headset's composite parent now report
   **WinUSB** as their driver (class *Universal Serial Bus devices*, driver file
   `winusb.sys`). Right-click → Properties → Driver tab.
2. Each bound node's **Hardware Ids** contain the expected
   `USB\VID_054C&PID_0CDE&MI_xx` (xx = 03, 05, 06, 07, 08, 09, 0A).
3. **No error states** (no yellow bang, no Code 10/39/52 in Properties → General).
4. The other interfaces keep their drivers. With Sony's package: `MI_00`, `MI_04`, `MI_0B` and
   `MI_0C` also WinUSB from Sony, `MI_01` (audio) `usbaudio` from Microsoft.
5. Unplug/replug into the same port: binding survives (device-interface GUIDs are
   per-port/per-device — Microsoft's manual-GUID procedure notes a port change can
   require redoing the GUID step
   ([Microsoft: WinUSB installation](https://learn.microsoft.com/en-us/windows-hardware/drivers/usbcon/winusb-installation#installing-winusb-by-specifying-the-system-provided-device-class))).
6. `monado-service.exe` opens the device: `hardware-session.ps1 -Stage d1` checks it
   (`hardware-session.md`). On 2026-12-24, with the headset not worn: found by the prober, all 7
   interfaces claimed, no alternate setting refused, firmware version and calibration read,
   status reports and motion samples arrived. Not shown by it: head positions (none came),
   and that the headset acts on what is written.

## WinUSB restrictions to keep in mind (they shape the driver's behavior)

From the libusb wiki's Known Restrictions
([libusb wiki: Windows](https://github.com/libusb/libusb/wiki/Windows#known-restrictions)):

- **No bus reset.** WinUSB cannot issue a device reset. The driver's USB-restart path
  calls `libusb_reset_device` (`psvr2.c:2717`); under WinUSB that call will fail — the
  code already treats a failed reset as a warning and continues re-arming the
  interfaces, so this is a degraded-recovery path, not a crash. **EXPERIMENT:** what a real
  stream stall does under WinUSB hasn't been seen yet; nor has a run of 30 minutes without a
  reset been shown.
- **No configuration other than the first.** WinUSB/libusbK cannot select a
  non-first device configuration ([libusb wiki](https://github.com/libusb/libusb/wiki/Windows#known-restrictions);
  [Microsoft: configuring USB devices — limitations](https://learn.microsoft.com/en-us/windows-hardware/drivers/usbcon/configuring-usb-devices#limitations-for-selecting-a-configuration)).
  The driver never selects configurations (it only claims interfaces + alt settings),
  so this is fine as-is — but any future feature that switches configurations must not
  assume it.
- **No concurrent clients.** Only one application may hold the headset
  ([libusb wiki](https://github.com/libusb/libusb/wiki/Windows#known-restrictions);
  [Microsoft: WinUSB considerations](https://docs.microsoft.com/en-us/windows-hardware/drivers/usbcon/winusb-considerations)).
  Concretely: the Sony PSVR2 App's SteamVR plugin and `monado-service.exe` **cannot run
  at the same time** — and on Linux the udev/claim rules play the same role. If both
  try, the second gets BUSY (the driver logs libusb's reason:
  `psvr2.c:2194-2196` comment).
- Isochronous transfers need Windows 8.1+ — irrelevant here: the headset's streams are
  bulk + interrupt only (`psvr2_protocol.h:19-38`).

## Sources

- [libusb wiki: Windows](https://github.com/libusb/libusb/wiki/Windows) — driver options, Zadig, composite handling, DeviceInterfaceGUIDs, Known Restrictions (fetched 2026-12-23).
- [Microsoft: WinUSB (Winusb.sys) Installation](https://learn.microsoft.com/en-us/windows-hardware/drivers/usbcon/winusb-installation) — INF template, ClassGUID, signing requirement, manual-install procedure (fetched 2026-12-23).
- [Microsoft: Automatic installation of WinUSB](https://learn.microsoft.com/en-us/windows-hardware/drivers/usbcon/automatic-installation-of-winusb).
- [PSVR2Toolkit Installation wiki](https://github.com/BnuuySolutions/PSVR2Toolkit/wiki/Installation) — Sony's installed WinUSB package is what community libusb code rides on; official driver is a userspace SteamVR plugin DLL.
- [r/psvr2: USB 3.0 help thread](https://reddit.com/r/psvr2/comments/1emxhmh/usb_30_help_psvr2_not_connecting) — Sony's Windows support installs a signed WinUSB driver package (community observation).
- [r/PSVR: firmware-update thread](https://reddit.com/r/PSVR/comments/1eln1rd/stuck_on_firmware_update_solution_here) — official app/adapter flow.
- Repo: `psvr2_protocol.h:19-38` (interface/endpoint table), `psvr2.c:2139-2147` (claimed interfaces), `psvr2.c:2717` (`libusb_reset_device`), `p_libusb.c:19-51` (prober), plan §C Class C + §I Phase 4/5, supplement §6.5 step 5.
