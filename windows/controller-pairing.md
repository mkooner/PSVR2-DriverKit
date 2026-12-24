# Pairing the PS VR2 Sense controllers with Windows

Windows does the pairing, the driver has no part in it (plan section I, Phase 6). The controllers connect as ordinary
Bluetooth HID devices (Bluetooth Classic, `054C:0E45` left, `054C:0E46` right). You need Bluetooth on the PC, charged
controllers, and no USB cable in them.

Labels: **Sony** = from Sony's setup page (link at the end); **seen** = seen on the project's Windows 11 PC;
**source** = from the driver's source; **to be confirmed** = expected, first tried in the hardware session.

## Pairing, once for each controller

1. Unplug USB cables from the controllers. (Sony)
2. Open **Settings > Bluetooth & devices**, switch Bluetooth on, choose **Add device > Bluetooth**.
3. Hold two buttons on the controller until its status light blinks (Sony):
   - left: **PS** and **create**
   - right: **PS** and **options**
4. Choose **PlayStation VR2 Sense Controller (L)** or **(R)** in the list while the light still blinks. If it stops
   first, go back to step 3.
5. Do the same with the other controller. Each is paired on its own.

A controller remembers one partner at a time (to be confirmed): after a PS5 or another PC it has to be paired here again,
and after pairing here it has to be paired again there.

## Connected, or only paired?

**Paired** means Windows knows the controller. **Connected** means it is switched on and talking to the PC. The driver can
only use a connected one.

| Where | Only paired | Connected |
|---|---|---|
| Settings > Bluetooth & devices | "Paired" | "Connected" |
| The controller's status light | off | on |
| `hardware-session.ps1 -Stage check` | `left False` | `left True` |

Don't go by Device Manager's "This device is working properly" or by `Status OK` in PowerShell: the controller's
Bluetooth entry (`BTHENUM\...`) says that for a controller that is only paired (seen). What appears only while it is
connected is its HID entry:

```powershell
Get-PnpDevice -PresentOnly | Where-Object InstanceId -match '^HID\\.*PID&0E4[56]'
```

One line for each connected controller: `0E45` is the left one, `0E46` the right one. No line: not connected.

## Switching on and off

- **On:** press **PS** once. It connects by itself within a few seconds if this PC was its last partner.
- **Off:** hold **PS** until the light goes out (to be confirmed how long). It also switches itself off when unused.
- **While the driver runs:** a controller that goes off is shown as untracked. The driver looks for it every 2 seconds and
  takes it back when Windows has it again (source: `target_builder_psvr2.c`, `hotplug_run`).

The driver opens the controllers only when the headset is there too: without it `monado-service.exe` never touches them
(source: `psvr2_estimate_system`, only a headset gets this driver chosen).

## When it doesn't work

| What you see | What to do |
|---|---|
| Not in the "Add device" list | The light must blink, not just be on: hold both buttons again. Bring it within a metre. Switch off a PS5 it was paired with. |
| "Paired", but pressing PS doesn't connect it | Remove it (three dots > **Remove device**) and pair it again. It was probably used with a PS5 or another PC since. |
| Connects and drops again | Charge it. Put the PC's Bluetooth antenna or adapter away from USB 3 ports and metal; a USB extension cable helps. |
| Named wrongly or without (L)/(R) in Settings | Remove it and pair again. Only the `0E45` / `0E46` numbers matter to this driver; Sony's app is said to need the names. |
| One works, the other doesn't | Each is paired on its own: repeat it for that one. |
| `Failed to open HID interface` in the log | Another program holds it: close SteamVR and the PlayStation VR2 app. |
| `No calibration from the controller after ...` | Switch it off and on. If it stays, remove it and pair it again. |
| Bluetooth never works well | Sony notes that some Bluetooth adapters are not compatible. Try another one. |

**With a cable instead:** the driver also takes controllers over USB (the plan's fallback, risk R2). That is not what D2
tests, so leave the cables out for the hardware session.

## Source

- [PlayStation: How to set up PS VR2 on PC](https://www.playstation.com/en-gb/support/hardware/pc-ps-vr2-set-up/) (read
  through a web search on 2026-12-24)
