# The PS VR2's display for monado-service on Windows

**State, 2026-12-24: a proposal. On the real PC only an earlier version's `status` and `show` have been run. What this version's `apply` and `undo` write and remove is tested only on a stand-in registry key (`windows/tests/headset-display.tests.ps1`). Nobody has shown that it works for the PS VR2.**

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

Every `status`, `apply` and `undo` is written to `C:\psvr2-build\headset-display`. `status`, `show` and `apply` save the headset's complete EDID there too. That holds the headset's serial number and doesn't belong in the repository.

**A restart also starts a waiting disk repair**, which can take long. `apply` and `undo` warn if there is one.

By hand: go through the keys that the note lists, the last one first. Delete each `EDID_OVERRIDE`. Delete any other key only if it is empty, without values and without keys below it: otherwise Windows uses that entry by now, and it stays. Then delete `HKLM\SOFTWARE\PSVR2DriverKit`, and turn the headset off and on.

On the test PC the only `SNYC207` entry (`1&8713bca&0&UID0`) dates from when Windows' basic display driver was in use. It hangs on that driver, not on the RTX 5080, and an override belongs to one entry, so alone it is very likely to do nothing. `-NewEntry` therefore also makes the entry for the NVIDIA output (`5&1012a81&0&UID45317`), which Windows normally makes itself. `undo` removes that entry too, unless Windows has started to use it: then only the override goes and an ordinary entry stays.

**The price:** while it is set, SteamVR is expected not to find the headset's display, with any driver. It lasts until `undo`, also over a restart, and has to stay set for monado-service to show a picture. So every switch between the two needs administrator rights and the headset off and on, perhaps also a restart of the PC. That SteamVR finds the headset again after `undo` is expected, not tested. After the tests it is undone, whatever they show; setting it again is the user's decision.

**What can go wrong:**

- An override belongs to one entry, so to one output of the card. With the headset on another DisplayPort output, or after a new driver has made new entries, the headset is hidden again and the old override stays behind. `undo` still finds it by the note.
- If Windows doesn't take it for a headset, it appears as an ordinary monitor: the desktop grows onto it, and windows can end up there. `status` then says "listed as Standard". monado-service doesn't take it in that state. Windows' "Remove display from desktop" is no way out: [Microsoft](https://learn.microsoft.com/en-us/windows-hardware/drivers/display/specialized-monitors) names only Enterprise, IoT Enterprise and Pro for Workstations for it, not Pro. So: `undo`.
- Once Windows sees the headset with the other maker, it may make an entry of its own, `XRTC207`. `status` shows it. `undo` leaves it, because Windows made it; it does nothing.

## Why it could work

- The developer of the Oasis driver says that NVIDIA's driver allows direct mode by maker and product, and that his `EDID_OVERRIDE` in this same place changes them, there to make the driver accept a headset ([issue 112](https://github.com/mbucchia/Oasis-Driver-for-Windows-Mixed-Reality/issues/112)). This proposal is the reverse, which is a conclusion, not something he says.
- Block rule: [CRU's page](https://www.monitortests.com/forum/Thread-Custom-Resolution-Utility-CRU). Override: [Microsoft](https://learn.microsoft.com/en-us/windows-hardware/drivers/display/overriding-monitor-edids).

## Open questions, in the order to check them

1. Does the driver read an override under `SNYC207` for a headset that it hides? While it does, Windows has no entry for that output at all. (`NVD0000\5&1012a81&0&UID45317` isn't one for the headset: it existed for 38 seconds on 2026-11-20 and is NVIDIA's stand-in, "NV-Failsafe", for a monitor whose EDID can't be read.) In Oasis' case the driver goes on using the override once the headset is hidden, but there Windows had made the entry before.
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

| | AMD | Intel |
|---|---|---|
| PS VR2 on PC, [Sony's list](https://www.playstation.com/en-us/support/hardware/pc-prepare-ps-vr2/) | RX 5500 XT, RX 6500 XT or later | no Intel card |
| Other headsets | Oasis works from RX 5000 on, Windows 11 24H2, with some driver versions, because AMD added those headsets to its driver ([known issues](https://github.com/mbucchia/Oasis-Driver-for-Windows-Mixed-Reality/wiki/Known-Issues)) | Oasis: not supported. iVRy's developer [reports direct mode with a PS VR2 on Arc](https://x.com/iVRy_VR/status/1783408462610809111), without saying how |
| Private interface | LiquidVR Direct-to-Display: [only for headset makers](https://github.com/GPUOpen-LibrariesAndSDKs/LiquidVR) | only with Intel's cooperation, says Oasis' developer |
| An EDID override | "AMD does not allow EDID overrides", [the same developer in 2025](https://www.uploadvr.com/oasis-steamvr-driver-revives-windows-mr-headsets-on-windows-11/) | unknown |

Taking the display through Vulkan is NVIDIA's own extension (`VK_NV_acquire_winrt_display`); the RX 480's driver in the test PC (31.0.12027.9001) doesn't have it, nor `VK_KHR_display`. For AMD and Intel the way is therefore Windows' own `Windows.Devices.Display.Core` ([Microsoft's sample](https://github.com/microsoft/Windows-classic-samples/blob/main/Samples/DisplayCoreCustomCompositor/cpp/DisplayCoreCustomCompositor.cpp)), new code, if their drivers show the headset to Windows. That is the first thing to look at on such a PC: `headset-display.ps1 status` prints Windows' list on any card.

The RX 480 in the test PC is older than Sony's list, so it can't stand in for a supported AMD card.
