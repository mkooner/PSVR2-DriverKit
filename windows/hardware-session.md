# The hardware session (D1 to D4)

One short check with only the controllers, then one session with the headset. The script `hardware-session.ps1` starts and
stops everything, speaks the instructions (you can't see the screen with the headset on) and prints the result of each
criterion of the plan.

| Part | Time | You need to be there |
|---|---|---|
| Short check, controllers only | about 5 min | yes |
| D1 USB connection | about 3 min | yes |
| D3 first part, camera pictures | about 4 min | yes |
| D4 hand tracking | 3 to 5 min | yes |
| D2 controllers | about 8 min | yes |
| D3 second part, long run | 32 min, at most 47 | yes, wearing the headset |
| **Together** | **about 55 min** | |

The times are estimates. The order differs from the numbers so that you switch the controllers on only once, and the 30
minutes come last.

**What has run with the real devices** (2026-12-24, one Windows 11 PC):

| Step | Result |
|---|---|
| `check` | ran |
| `controllers` | Both controllers: calibration read, 224 messages each and none failed, buzz felt. About 98 to 100 reports a second after the driver's setting, not the 133 it asks for |
| `d1` | With the headset lying there, not worn: all 7 interfaces, 41 s without a reset, about 1020 status reports and 2039 motion samples a second. The lines about head positions say `FAIL`: none came in that run |
| `d3a`, `d4`, `d2`, `d3b` | Not yet with somebody wearing the headset; only rehearsed with stand-ins |

**Shorter:** `-TimeScale 0.5` halves the waiting times of `d1`, `d3a`, `d4` and `d2`; `-LongMinutes 1` makes `d3b` a run of one minute.
A shortened `d3b` can't show the 30 minutes: its result is `SHORT`.

## Before you start

1. The driver is built and installed in `build_tools\out\win-main-install`, the folder the script uses. `<root>` is the
   folder that has `build_tools` in it:

   ```powershell
   .\build-driver.ps1 -VcpkgRoot C:\vcpkg -BuildDir <root>\build_tools\out\win-main -InstallDir <root>\build_tools\out\win-main-install -OrtCacheDir <root>\build_tools\out\ort-win -Install
   ```

   For a build somewhere else, add `-BinDir <its install folder>\bin` to every command below. The script refuses a build
   that is older than the session's own driver changes.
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

Plug the headset in and switch it on. The headset's screens stay dark in all of this: the script runs `monado-service`
without a picture. For a picture in the headset, start SteamVR or Monado OpenXR from the DriverKit app (`driverkit-app.md`).
A window may open on the monitor in D2.

| Step | What you do |
|---|---|
| **D1** | Controllers off. Headset on, look around slowly for 40 s. |
| **D3, first part** | Controllers off. Look around, twice for about 15 s. After each a picture opens on the screen: say whether it shows your room. The second has four views, the top cameras above. |
| **D4** | Controllers off. First look around the room slowly, up to 2 minutes: the driver measures how the top cameras look, once. When told, hold both hands up for a minute: open, fist, pinch. |
| **D2** | Controllers on, one in each hand. Move them for 100 s; squeeze the left grip, then the right (they should buzz); switch the right one off and on when told, then the left; move both once more. Then say whether you felt the buzzing. |
| **D3, second part** | Keep the headset on and move around now and then. The 30 minutes start when the first pictures arrive. If you take the headset off, it stops sending; the voice says so and the time stands still. The run goes on until 30 minutes are covered, but ends after 45 in any case. |

If D1 fails, the script stops there and says what to do: the other steps build on it.

One step on its own: `-Stage d1`, `d2`, `d3a`, `d3b`, `d4`.

## Stopping

- **At a question:** type `q`.
- **In the middle:** press **Ctrl+C** once and wait about 10 seconds. The script tells the driver to stop, the driver
  switches the cameras off and lets go of the headset, and the script says whether that went cleanly. In the short check
  with the controllers it can take up to 90 seconds: it finishes the measurement first.
- **Don't close the window with the X, and don't end `monado-service.exe` in Task Manager.** If the window did get closed:
  `powershell -NoProfile -ExecutionPolicy Bypass -File .\hardware-session.ps1 -StopService`
- **If the script says the service did not end cleanly,** or the headset sends nothing in the next step: switch the headset
  off and on. On Linux that brought it back (notes in `psvr2.c` and `psvr2_start_watch.h`).
- **If a controller keeps buzzing or its lights stay on:** hold PS until it is off.

## Reading the result

`PASS` only when the evidence is there; `FAIL` when it shows a fault or is missing. `LOOK`: something came, but too little
or unclear, or the plan gives no number. `SHORT`: less than 30 minutes with data throughout. `INFO`: a measurement. Where the plan gives no number, the line says what the script took.

Everything is in `build_tools\out\hardware-session-<date>`: a folder for each step with the log, the recordings and the
settings used, and the results as CSV. The recordings show your room and your hands. They stay on this PC; delete the
folder when it's no longer needed (several GB). `-Analyze <step folder>` judges a step again without the devices.

What it can't show:

- **D1:** the format of the recording is checked against the driver's source, not against a file from Linux.
- **D3:** the relocalizer and gaze streams send nothing unless asked to. It shows that they are open and stay open, so
  that line is always `LOOK`.
- **D3, the 30 minutes:** the driver's own watchdog only looks at the first seconds, so "no reset" proves little. The script
  looks at the data. Motion samples come whether the headset is worn or not: missing for over 2 seconds, or any reset, is a
  `FAIL`. Head poses and pictures also pause for harmless reasons: such pauses are listed with their times and left out of
  the 30 minutes. Pictures are counted in blocks of about 10 seconds, so their pauses are estimates.
- **The controllers' report rate:** it differs between connections. In SteamVR both 133 and about 100 a second were seen, with no
  reports missing in the short check. Why isn't proven.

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
| Feature report 0x08: report rate for PC | about 133 reports a second instead of its own rate | **yes, over switching off and on** (seen in the short check on 2026-12-24: 287 and 384 a second before it, about 100 after). The next device it is used with may see the lower rate until it sets its own |
| Output report 0x31, up to 30 a second | time, LED blinking, vibration | no |

At the end the driver sends the controllers nothing: their LEDs may go on blinking until they switch off, and a buzz that
was playing at that moment may go on. Switching them off ends both. The short check always sends "vibration off" last.
