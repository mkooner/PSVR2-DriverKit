# The PS VR2's display for monado-service on Windows

**State, 2026-12-25: solved for NVIDIA without the change on this page.** The DriverKit app has NVIDIA's driver show the headset to Windows before it starts monado-service, and hide it again after that has ended (`bin\headset-visibility.exe`; `driverkit-app.md`, section 2). A game (Wind Waker VR) was shown that way in a real PS VR2 at 4000x2040, at 90 and at 120 Hz, on an RTX 5080 with driver 621.01. It takes no registry change, no administrator and no restart. The first start of SteamVR after that, a quarter of an hour later, couldn't get the headset's display ("Failed to create direct mode display!" in SteamVR's log), although NVIDIA's driver had answered that hiding it again went well. Why isn't proven. Since then Stop also switches the headset's output off and checks that the driver gives the display when it's asked as SteamVR asks. That worked once on a real headset (2026-12-25), and SteamVR ran afterwards. If the app says that the display is hidden again, press Stop Monado OpenXR, then Start Monado OpenXR.

**What follows up to "Looked at and dropped" is the earlier proposal, kept for the record. On the real PC only an earlier version's `status` and `show` have been run. What this version's `apply` and `undo` write and remove is tested only on a stand-in registry key (`windows/tests/headset-display.tests.ps1`). Nobody has shown that it works for the PS VR2.**

## The problem

NVIDIA's driver keeps the PS VR2 from Windows. As far as known it recognises headsets by the maker and product in their EDID (what a display says about itself); that is a conclusion, not something NVIDIA says. On the test PC (RTX 5080) it reports the PS VR2 as connected, but Windows and Vulkan don't list it. NVAPI's and WinRT's calls for taking it were refused. SteamVR has NVIDIA's private interface for this, which is under NDA.

## The proposed change

Windows' documented `EDID_OVERRIDE`, for the PS VR2 only: its own EDID with another maker, so that NVIDIA's driver may not recognise it.

    HKLM\SYSTEM\CurrentControlSet\Enum\DISPLAY\SNYC207\<entry>\Device Parameters\EDID_OVERRIDE
      0, 1, 2 = REG_BINARY, 128 bytes each: the headset's three EDID blocks
      byte 8: 4D -> 62, byte 9: D9 -> 54 (maker SNY -> XRT), byte 127: D1 -> 41 (checksum)
    HKLM\SOFTWARE\PSVR2DriverKit\HeadsetDisplay
      Keys = REG_MULTI_SZ: the keys that apply makes, noted before it makes them, for undo

All three blocks are written, because NVIDIA's driver is said to ignore an override that leaves one out. Everything else stays, also Microsoft's mark for headsets, which should keep it off the desktop. Read from the headset: that mark is version 2, for headsets that other programs than Windows Mixed Reality use. So it needs no change, unlike the headsets in Oasis' case, which have version 1.

1. `headset-display.ps1 show -NewEntry` prints the exact change and changes nothing.
2. `headset-display.ps1 apply -NewEntry` (administrator, SteamVR and monado-service closed), then turn the headset off and on. It refuses if an extension block of the EDID has fewer than 2 free bytes. If `status` then says the same as before, restart the PC.
3. `headset-display.ps1 status`: its last lines name the result (table below). Before the change it says "hidden from Windows, as usual".
4. `headset-display.ps1 undo` (administrator, both closed again), then turn the headset off and on. [CRU's page](https://www.monitortests.com/forum/Thread-Custom-Resolution-Utility-CRU) says that deleting an override takes a restart, so expect one here. It removes the keys in the note, then the note. If the note is lost, it deletes nothing and names the key to delete.

| Result | What it means | Next |
|---|---|---|
| **A**: Windows has the headset | It worked | See whether the service gets the display |
| **B**: Windows has it as an ordinary monitor | NVIDIA's list goes by maker and product, but Windows doesn't take it for a headset | `undo` |
| **C**: NVIDIA's driver uses the change and hides the headset all the same, also after a restart | The list goes by something else, or by the headset's real EDID | `undo`; this way is closed |
| **D**: NVIDIA's driver doesn't use the change, also after a restart | It doesn't look there for a headset it hides. Nothing is learnt about the list | `undo` |

C and D are told apart by NVIDIA's public `NvAPI_DISP_GetEdidData`: `status` shows the maker in the EDID that is "actively used by the driver", which decides, and what kind the driver says that is; also the one read from the headset and the one from the registry. The answer of the older `NvAPI_GPU_GetEDID` is shown for comparison only, because NVIDIA doesn't say which EDID that is. Until the PC has been restarted since `apply`, C and D are only "so far". It also says when SteamVR last took the display, from SteamVR's own log, and whether that was after the last `undo`.

Every `status`, `apply` and `undo` is written to `%LOCALAPPDATA%\PSVR2-DriverKit\headset-display` (`-OutDir` takes another folder). `status`, `show` and `apply` save the headset's complete EDID there too. That holds the headset's serial number and doesn't belong in the repository.

**A restart also starts a waiting disk repair**, which can take long. `apply` and `undo` warn if there is one.

By hand: go through the keys that the note lists, the last one first. Delete each `EDID_OVERRIDE`. Delete any other key only if it is empty, without values and without keys below it: otherwise Windows uses that entry by now, and it stays. Then delete `HKLM\SOFTWARE\PSVR2DriverKit`, and turn the headset off and on.

On the test PC the only `SNYC207` entry (`...&UID0`) dates from when Windows' basic display driver was in use. It hangs on that driver, not on the RTX 5080, and an override belongs to one entry, so alone it is very likely to do nothing. `-NewEntry` therefore also makes the entry for the NVIDIA output (`...&UID<number of the output>`), which Windows normally makes itself. `undo` removes that entry too, unless Windows has started to use it: then only the override goes and an ordinary entry stays.

**The price:** while it is set, SteamVR is expected not to find the headset's display, with any driver. It lasts until `undo`, also over a restart, and has to stay set for monado-service to show a picture. So every switch between the two needs administrator rights and the headset off and on, perhaps also a restart of the PC. That SteamVR finds the headset again after `undo` is expected, not tested. After the tests it is undone, whatever they show; setting it again is the user's decision.

**What can go wrong:**

- An override belongs to one entry, so to one output of the card. With the headset on another DisplayPort output, or after a new driver has made new entries, the headset is hidden again and the old override stays behind. `undo` still finds it by the note.
- If Windows doesn't take it for a headset, it appears as an ordinary monitor: the desktop grows onto it, and windows can end up there. `status` then says "listed as Standard". monado-service doesn't take it in that state. Windows' "Remove display from desktop" is no way out: [Microsoft](https://learn.microsoft.com/en-us/windows-hardware/drivers/display/specialized-monitors) names only Enterprise, IoT Enterprise and Pro for Workstations for it, not Pro. So: `undo`.
- Once Windows sees the headset with the other maker, it may make an entry of its own, `XRTC207`. `status` shows it. `undo` leaves it, because Windows made it; it does nothing.

## Why it could work

- The developer of the Oasis driver says that NVIDIA's driver allows direct mode by maker and product, and that his `EDID_OVERRIDE` in this same place changes them, there to make the driver accept a headset ([issue 112](https://github.com/mbucchia/Oasis-Driver-for-Windows-Mixed-Reality/issues/112)). This proposal is the reverse, which is a conclusion, not something he says.
- Block rule: [CRU's page](https://www.monitortests.com/forum/Thread-Custom-Resolution-Utility-CRU). Override: [Microsoft](https://learn.microsoft.com/en-us/windows-hardware/drivers/display/overriding-monitor-edids).

## Open questions, in the order to check them

1. Does the driver read an override under `SNYC207` for a headset that it hides? While it does, Windows has no entry for that output at all. (The entry under `NVD0000` for the same output isn't one for the headset: it existed for 38 seconds on 2026-11-20 and is NVIDIA's stand-in, "NV-Failsafe", for a monitor whose EDID can't be read.) In Oasis' case the driver goes on using the override once the headset is hidden, but there Windows had made the entry before.
2. Is turning the headset off and on enough, or does it take a restart of the PC?
3. Does Windows then list it as a headset? Microsoft says that an override can't make a display a headset; here the mark is already in the headset's own EDID.
4. Does Vulkan then give the display and a plane for it? NVIDIA's driver, loaded alone (32.0.16.2101), has `VK_KHR_display`, `VK_EXT_direct_mode_display` and `VK_NV_acquire_winrt_display`, which users had reported [missing in older ones](https://forums.developer.nvidia.com/t/vulkan-the-vk-khr-display-instance-extension-is-missing-in-516-40-windows-drivers/218053). It lists 0 displays and 0 planes while the headset is hidden.
5. Are 4000x2040 at 90 and 120 Hz offered that way?

## Looked at and dropped

| Way | Why not |
|---|---|
| `NvAPI_GPU_SetEDID` | Would have been the best: at once, and gone after a restart. NVIDIA's documentation excludes GeForce, and it takes [at most 256 bytes](https://forums.developer.nvidia.com/t/nvapi-gpu-setedid-with-edid-size-256-bytes/279897); the PS VR2's EDID has 384 |
| A monitor INF | Writes the same override, but only for a display that Windows already lists, and needs a signed package |
| `OverrideEdidFlags`, `EdidLockData` in NVIDIA's registry keys | Not documented by NVIDIA; for the second, a user reports that undoing it doesn't always work |

## AMD and Intel (from documents only, nothing tested)

Windows: only NVIDIA graphics cards are supported for now. The code for AMD and Intel is in, but has never run on such a card; testers are welcome. What to check and what to send is in the check list at the end of this page.

| | AMD | Intel |
|---|---|---|
| PS VR2 on PC, [Sony's list](https://www.playstation.com/en-us/support/hardware/pc-prepare-ps-vr2/) | RX 5500 XT, RX 6500 XT or later | no Intel card |
| Other headsets | Oasis works from RX 5000 on, Windows 11 24H2, with some driver versions, because AMD added those headsets to its driver ([known issues](https://github.com/mbucchia/Oasis-Driver-for-Windows-Mixed-Reality/wiki/Known-Issues)) | Oasis: not supported. iVRy's developer [reports direct mode with a PS VR2 on Arc](https://x.com/iVRy_VR/status/1783408462610809111), without saying how |
| Private interface | LiquidVR Direct-to-Display: [only for headset makers](https://github.com/GPUOpen-LibrariesAndSDKs/LiquidVR) | only with Intel's cooperation, says Oasis' developer |
| An EDID override | "AMD does not allow EDID overrides", [the same developer in 2025](https://www.uploadvr.com/oasis-steamvr-driver-revives-windows-mr-headsets-on-windows-11/) | unknown |

Taking the display through Vulkan is NVIDIA's own extension (`VK_NV_acquire_winrt_display`); the RX 480's driver in the test PC (31.0.12027.9001) doesn't have it, nor `VK_KHR_display`. For AMD and Intel the way is therefore Windows' own `Windows.Devices.Display.Core` ([Microsoft's sample](https://github.com/microsoft/Windows-classic-samples/blob/main/Samples/DisplayCoreCustomCompositor/cpp/DisplayCoreCustomCompositor.cpp)), if their drivers show the headset to Windows. That is the first thing to look at on such a PC: `headset-display.ps1 status` prints Windows' list on any card. The code for it is described in the next section.

The RX 480 in the test PC is older than Sony's list, so it can't stand in for a supported AMD card.

## Direct mode for AMD and Intel (written, never run with a PS VR2)

**State, 2026-12-25: written from Microsoft's and Khronos' public documentation. Its tests pass; they use stand-ins for the display. Off screen, the pictures' way from Vulkan to Direct3D has run on a real AMD driver (RX 480, too old for the PS VR2). Never tried with a PS VR2 on an AMD or Intel card. Nobody has seen a PS VR2 in Windows' list on such a card; if it isn't there, none of this can work.**

Testers get `testing-amd-intel.md`; this section is for whoever reads their reports.

### What AMD's and Intel's drivers offer

Looked up on 2026-12-25. None of these drivers has the extensions for the way through Vulkan, so the way through Windows is chosen there by itself:

| Driver | `VK_KHR_display`, `VK_EXT_direct_mode_display`, `VK_NV_acquire_winrt_display` | Sharing with Direct3D (`external_memory_win32`, `external_semaphore_win32`, timeline semaphores) |
|---|---|---|
| [Radeon 890M, 2.0.302](https://vulkan.gpuinfo.org/displayreport.php?id=45003), [RX 6900 XT, 2.0.353](https://vulkan.gpuinfo.org/displayreport.php?id=45008) | not seen | yes |
| [Intel UHD 630, 101.2140](https://vulkan.gpuinfo.org/displayreport.php?id=45012) | not seen | yes |
| [RX 9070 XT, Adrenalin 25.5.1](https://www.geeks3d.com/20250508/amd-radeon-adrenalin-25-5-1-graphics-driver), [Intel Arc 140V, 32.0.101.6325](https://www.geeks3d.com/20241216/intel-graphics-driver-32-0-101-6325-arc-b580-intel-graphics-software-igs) | no `VK_NV_acquire_winrt_display` | not looked at |

Whether they show the headset to Windows isn't in any public source found. AMD's driver may treat it as NVIDIA's does: SteamVR's log speaks of a direct mode "for AMD". If Windows lists no PS VR2, the service asks AMD's public library (ADL, MIT licence) whether the driver has it, and says so. There is no public way to make AMD's driver show it, so then it ends there.

### PCs with two cards

The service uses the card that Windows lists the headset on, for both ways. The app runs NVIDIA's switch only if there is an NVIDIA card and Windows doesn't list the headset on any card. If NVIDIA's driver then knows no PS VR2, but the headset is on and there is an AMD or Intel card, monado-service is started without the switch, so that its message and log say what is wrong on that card.

### What the log says

In this order: the Windows version, each graphics card with its driver version, and every display with how Windows lists it (never a serial number); "Found the PS VR2's display" with its card and its own mark (0 = says that it's a monitor, 2 = says that it's a headset); which way is used; the Vulkan extensions; the modes; each step's result, with the error number if it failed; "The first picture is on the PS VR2's display"; at the end "The PS VR2's output is off" or that it may still be on, how many pictures Windows took, how long the copies took, and "Gave the PS VR2's display back" or that this failed.

It needs **Windows 11**: the calls that say whether and when a picture was shown ([TryExecuteTask](https://learn.microsoft.com/en-us/uwp/api/windows.devices.display.core.displaytaskpool.tryexecutetask), [SetSignal](https://learn.microsoft.com/en-us/uwp/api/windows.devices.display.core.displaytask.setsignal)) aren't in Windows 10. monado-service asks for them by name when it starts. On Windows 10 this way says that it needs Windows 11; the others are the same as before.

### How it works

1. Windows gives monado-service the headset's display and nobody else's: only one with the PS VR2's EDID, on the output of the card where it was found, that Windows marks as a headset or as not for the desktop. That is looked at again right before it is taken, each time. Any other display is refused without asking Windows for it.
2. Vulkan renders into two textures that it shares with Direct3D 11, on the graphics card that the headset is plugged into. That card is chosen without a setting, unless `XRT_COMPOSITOR_FORCE_GPU_INDEX` names one.
3. The card copies each picture into one of Windows' two surfaces for the display. Windows shows it at the next refresh and reports that, which is what the timing of the next picture goes by.

Mode: 4000x2040 at the rate that the headset is set to (90 or 120 Hz), otherwise the fastest at full size. A smaller or interlaced mode is never used, also not with `XRT_COMPOSITOR_DESIRED_MODE`: the log says so and another mode is chosen. If the display lists none at full size, there is no picture. Format: 10 bits per colour, otherwise 8. Ordinary SDR colours; what goes over the cable is Windows' choice and is in the log.

What happens when something goes wrong:

| What | What the service does |
|---|---|
| The headset turns its display off | Keeps the display and goes on, as long as Windows says that it is only off. The log says "off" and "on again" |
| Windows' displays change and it takes no more pictures for this one | Takes the display again, with all checks and in the same mode, up to 5 times. After 500 pictures the count starts again |
| The display is unplugged | Looks for it for about a second, then gives up |
| A picture isn't shown within a second | Waits for it up to 3 seconds in all, if Windows and the card report nothing wrong. Then gives up |
| Another program has the display, or Windows uses it for the desktop | Gives up |
| The graphics driver is reset | Gives up with the next picture, or after 10 pictures in a row that couldn't be made |

Giving up means: the log says why, the output to the headset is switched off, the display is given back, and the service keeps running without a picture. The picture only comes back after monado-service is started again. The service notices all of this only while it makes pictures, which it doesn't do without an app; at its end the display is given back in any case.

**The output is switched off before the display is given back**, and read back from Windows, with the same function as on NVIDIA cards (`mswin_headset_switch_off_with` in `comp_mswin_headset.cpp`). Microsoft doesn't say that giving a display back ends its picture. If Windows doesn't let the service do that any more, because the displays have changed, it tries once more from the start after giving the display back. The log says "The PS VR2's output is off", or that it may still be on. It's left alone while the display is taken again at once, if it never was taken, and if Windows uses it for the desktop by then. If the service is killed or crashes, none of this happens: what Windows leaves on the display then isn't known.

If the log says "Compositor probably missed frame" again and again, the copies may make the pictures late. `U_PACING_COMP_MIN_TIME_MS` (3 without a setting) is the time in milliseconds that is kept free for making a picture, but never less than a fifth of the time between two pictures. A higher number starts each picture earlier, for a little more delay.

Not used: Windows' own message that a display was lost (`DisplayManager.PathsFailedOrInvalidated`). The service sees it from the next picture instead.

Known limit of the way through Vulkan (NVIDIA): the wait for the next free image has no time limit. If the driver never gives one and reports no error, the service hangs there and keeps the display until it is ended.

**Why a copy:** Microsoft documents Windows' surfaces for Direct3D only, and Khronos doesn't list them among what Vulkan can take. Calculated, not measured: a picture has 4000 x 2040 x 4 bytes = 32.6 MB, read once and written once.

| | 90 Hz | 120 Hz |
|---|---|---|
| Memory traffic | 5.9 GB/s | 7.8 GB/s |
| RX 5500 XT (224 GB/s), 0.29 ms per copy at best | 2.6 % of the time per picture | 3.5 % |
| RX 6500 XT (144 GB/s), 0.45 ms per copy at best | 4.1 % | 5.4 % |

The real copy takes longer than that, because no card reaches its full memory speed. The card's own measurement is in the log at the end; with `XRT_COMPOSITOR_LOG=debug` also one line for 500 pictures.

### Which way is used

| Setting | Where the picture goes |
|---|---|
| none | The headset's display. Through Windows (this section) if Windows lists the headset and its card's Vulkan driver has no `VK_NV_acquire_winrt_display`; in all other cases through Vulkan, as before |
| `XRT_COMPOSITOR_FORCE_MSWIN_DIRECT=true` | Only through Vulkan (NVIDIA) |
| `XRT_COMPOSITOR_FORCE_MSWIN_DIRECT_CORE=true` | Only through Windows, on any card |
| `XRT_COMPOSITOR_FORCE_MSWIN=true` | Only a window on the monitor. It wins over the two above |

Each setting switches the other ways off. If the chosen way fails, the log says why, and no other is tried.

### What is shown and what isn't

- By tests, which pass: the choice of card, mode and format, the messages, the order of the calls, what happens when the display is off or lost, and that everything is given back. They use stand-ins for Windows and for the Vulkan driver (`monado/tests/tests_comp_window_direct_mswin_core.cpp`).
- Only by a supported card with a PS VR2: that the driver shows the headset to Windows at all, that Windows gives the display, that its modes are offered, that a current driver takes the shared textures and the shared fence, that a picture appears with the right colours, and that the timing is right. The tests can't show any of it. The same is true for taking the display again and for a reset of the driver: what Windows really reports then is only known from its documentation.

### Check list for a PC with an RX 5500 XT or later, or an Intel card

For somebody who wants to look closer than `testing-amd-intel.md` does. This page and `headset-display.ps1` are only in the repository, in its `windows` folder, not in the package for users. The driver can be the package's: `monado-service.exe` is in its `bin` folder.

None of these steps has been run on such a PC. Windows 11, SteamVR closed, the headset on and plugged into that card.

1. In PowerShell, in the repository's `windows` folder: `powershell -NoProfile -ExecutionPolicy Bypass -File .\headset-display.ps1 status`, once with the headset on and once with it off. The part for NVIDIA's driver says that this is for NVIDIA cards only, which is right here. What counts is "Windows' own list of displays": with the headset on there has to be one line more, ending in "(HeadMounted)" or "(SpecialPurpose)". No such line ends the test: please report the card and the driver version. "(Standard)" means that Windows takes it for a monitor, and monado-service won't use it.
2. In PowerShell, in the folder with `monado-service.exe`: `$env:XRT_COMPOSITOR_LOG='debug'; $env:XRT_COMPOSITOR_PRINT_MODES='true'; .\monado-service.exe`
3. In the log: "Took the PS VR2's display through Windows: 4000x2040@..." with the rate that the headset is set to. The listed modes should have both 90 and 120 Hz.
4. No "can't share a Direct3D fence" in the log. With it, it still works, but slower.
5. Start an OpenXR app for a minute. The picture should be in the headset, upright, with ordinary colours, without tearing or stutter. The monitors must stay as they were.
6. The line "Copying to the PS VR2's display, on the graphics card": compare it with the table above.
7. Take the headset off until its display turns off, then put it on again. The picture should come back. The log says either "display is off" and "on again", or "taking it again" and "Took the PS VR2's display again". A third outcome is possible: the headset leaves Windows' list for more than about a second, the log says that the display is gone, and the picture only comes back after monado-service is started again. Please note which of the three it was.
8. End monado-service: "The PS VR2's output is off" and "Gave the PS VR2's display back". Start it again, and the picture should come back.
9. The same at the other refresh rate.
10. Last, with an app running, pull the headset's cable: after about a second the log should say that the display is gone and "Gave the PS VR2's display back", and the service must not crash.

What to send, also if it ended early:

- What `headset-display.ps1 status` printed, both times. Not the `edid-*.bin` files that it saves: they hold the headset's serial number.
- The whole text of the PowerShell window from step 2, from the start of monado-service to its end. Started from the DriverKit app instead, it's the newest `monado-<time>.log` in the app's `kit\logs`; it has the modes and the time of the copies too.
- The card, the driver version, the Windows version, and the refresh rate of each try.
