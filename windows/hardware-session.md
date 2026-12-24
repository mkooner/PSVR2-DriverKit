# The hardware session (D1 to D4)

One short check with only the controllers, then one session with the headset. The script `hardware-session.ps1` starts and
stops everything, speaks the instructions (you can't see the screen with the headset on) and prints the result of each
criterion of the plan.

| Part | Time | You need to be there |
|---|---|---|
| Short check, controllers only | about 5 min | yes |
| D1 USB connection | about 3 min | yes |
| D3 first part, camera pictures | about 4 min | yes |
| D4 hand tracking | about 3 min | yes |
| D2 controllers | about 8 min | yes |
| D3 second part, long run | 31 min | first few minutes; see below |
| **Together** | **about 55 min** | **about 25 min** |

These are estimates: none of it has run with the real devices yet. The order differs from the numbers so that you
switch the controllers on only once, and the 30 minutes come last.

## Before you start

1. The driver is built: `build-driver.ps1 -Install`.
2. SteamVR and the PlayStation VR2 app are closed, also in the tray: only one program can use the headset. If Steam starts
   SteamVR when the headset comes on, close Steam too.
3. Both controllers are paired and charged ([controller-pairing.md](controller-pairing.md)).
4. 20 GB free on the drive, a lit room, and a normal PowerShell window (not "as administrator") in this folder.

Every command starts like this; only the last word changes:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\hardware-session.ps1 -Stage check
```

`check` opens nothing. It says what is connected and what is missing.

## 1. Short check with the controllers: `-Stage controllers`

The headset stays unplugged. This is an extra check, not D2: without the headset the driver never opens the controllers,
so the script talks to them itself, with the same messages as the driver.

1. Switch both controllers on, take them in your hands, press Enter.
2. It measures for about half a minute. Both controllers buzz once, for half a second. Say whether they did.
3. Switch both off, wait 5 seconds, switch them on, press Enter. It measures once more.

It answers: does Windows deliver the calibration in the size the driver expects, how many reports a second arrive, how
long a write takes, and does the report rate setting survive switching the controller off.

## 2. The headset: `-Stage headset`

Plug the headset in and switch it on. The headset's screens stay dark in all of this: showing a picture in it is a later
step (D7). A window may open on the monitor in D2.

| Step | What you do |
|---|---|
| **D1** | Controllers off. Headset on, look around slowly for 40 s. |
| **D3, first part** | Controllers off. Look around, twice for about 15 s. After each a picture opens on the screen: say whether it shows your room. The second has four views, the top cameras above. |
| **D4** | Controllers off. When told, hold both hands up for a minute: open, fist, pinch. |
| **D2** | Controllers on, one in each hand. Move them for 100 s; squeeze the left grip, then the right (they should buzz); switch the right one off and on when told, then the left; move both once more. Then say whether you felt the buzzing. |
| **D3, second part** | Wear the headset and move for a few minutes. The headset sends pictures only while it thinks it is worn. So for the full 30 minutes either keep it on, or put it down with the small sensor between the lenses covered by a soft cloth (whether that is enough is not tried yet; the script reports for how many minutes data came). Keep the lenses out of the sun. |

One step on its own: `-Stage d1`, `d2`, `d3a`, `d3b`, `d4`.

## Stopping

- **At a question:** type `q`.
- **In the middle:** press **Ctrl+C** once and wait about 10 seconds. The script tells the driver to stop, and the driver
  switches the cameras off and lets go of the headset.
- **Don't close the window with the X, and don't end `monado-service.exe` in Task Manager.** If the window did get closed:
  `powershell -NoProfile -ExecutionPolicy Bypass -File .\hardware-session.ps1 -StopService`
- **If the script says the service did not end cleanly,** or the headset sends nothing in the next step: switch the headset
  off and on. On Linux that brought it back (notes in `psvr2.c` and `psvr2_start_watch.h`).
- **If a controller keeps buzzing or its lights stay on:** hold PS until it is off.

## Reading the result

`PASS` and `FAIL` as they say. `LOOK`: the plan gives no number, or something is worth a look. `SHORT`: it ran for less
than the plan's 30 minutes. `INFO`: a measurement. Where the plan gives no number, the line says what the script took.

Everything is in `build_tools\out\hardware-session-<date>`: a folder for each step with the log, the recordings and the
settings used, and the results as CSV. The recordings show your room and your hands. They stay on this PC; delete the
folder when it's no longer needed (several GB). `-Analyze <step folder>` judges a step again without the devices.

What it can't show:

- **D1:** the format of the recording is checked against the driver's source, not against a file from Linux.
- **D3:** the relocalizer and gaze streams send nothing unless asked to. It shows that they are open and stay open.
- **D4:** the replay comparison of Phase 7 needs no headset and is not part of this.

## What is written to the devices

All of it is what the driver does on Linux as well. Nothing here writes firmware, and no calibration is changed.
"Lasts" means after switching the device off.

**Headset, at the start**

| What | Why | Does it last? |
|---|---|---|
| USB interface 7 to setting 1, the others to 0 | starts the status stream | no, USB state |
| Report 0x12: brightness, full | the driver's default | unknown. At worst the brightness has to be set again in Sony's app |
| Reports 0x14 and 0x09: LED detector settings | the same bytes Sony's own driver sends | no sign of it: on Linux the headset was at its own defaults again whenever they weren't sent |
| Report 0x0B: camera mode | which cameras send | no sign of it; switched off at the end |
| Report 0x0C: eye tracking off, every second | keeps it off | no sign of it |

**Headset, at the end:** eye tracking off, cameras off, USB interface 7 back to setting 0, all seven let go.

**Headset, only if it sends nothing for 2 seconds after the start:** cameras off and on, then a USB reset once. That is a
FAIL or LOOK in the result.

The driver knows two more reports, 0x08 (the headset's motor) and 0x0D (eye calibration), and never sends them. 0x0A
(relocalizer) is sent only with a setting this script doesn't use.

**Controllers**

| What | Why | Does it last? |
|---|---|---|
| Reading report 0x05 (calibration) | also switches the controller to full reports | no, until it disconnects (to be confirmed) |
| Feature report 0x08: report rate for PC | about 133 reports a second instead of its own rate | **not known: the short check finds out.** If it lasts, the next device it is used with may see the lower rate until it sets its own |
| Output report 0x31, up to 30 a second | time, LED blinking, vibration | no |

At the end the driver sends the controllers nothing: their LEDs may go on blinking until they switch off, and a buzz that
was playing at that moment may go on. Switching them off ends both. The short check always sends "vibration off" last.
