# `displays` — list, watch, set and restore display modes

WP-05 of the macOS port (`docs/macos-port/WORK_PACKAGES.md`). macOS only;
nothing here is compiled by the Linux or Windows builds.

## Build (Command Line Tools only, no Xcode)

```sh
macos/tools/displays/build.sh        # -> macos/tools/displays/build/displays
macos/tools/displays/tests/run-tests.sh   # unit tests for the selection logic
```

## Commands

| Command | What it does |
|---|---|
| `displays list` | Each online display: ID, built-in/external, vendor and model numbers (hex), physical size, current mode, all modes (pixel sizes, HiDPI de-duplicated). Warns if a display is mirroring another |
| `displays watch` | Prints the state now, then a line for every reconfiguration (display added/removed, mode changed), including mirroring warnings, until Ctrl-C |
| `displays set <id> <WxH@Hz>` | Sets an **external** display's mode. **Refuses the built-in screen** (exit 3). Saves the previous mode first, then **reads the mode back** from the display (exit 7 if it did not stick) |
| `displays extend <id>` | Ends mirroring for an **external** display. Does nothing if it isn't mirrored. `launch.sh` and `service.sh` do this for the headset. Not tried with a second display yet |
| `displays restore` | Puts the mode saved by the last `set` back; same read-back and exit 7 on mismatch |
| `--dry-run` on `set`/`restore` | Shows what would happen, changes nothing |

Example for headset day (H-03, the 1080p cinematic mode):

```sh
displays list                  # find the headset's ID
displays set <id> 1920x1080@60
displays restore               # when done
```

Exit codes: 0 ok, 1 usage, 2 no such display, 3 refused (built-in),
4 mode not offered, 5 CoreGraphics error, 6 nothing saved to restore,
7 the mode did not stick (read-back differs from what was asked).

## Mirroring warning and mode read-back (GAV techniques)

Two techniques from the GAV reuse audit
(`docs/macos-port/audit/gav-learnings.md`, recommendations 1-2;
`.refs/gav/player/main.swift:2060-2080` at pin `2dea230c`):

- **Mirrored-headset warning.** A display that mirrors another one
  (`CGDisplayMirrorsDisplay != 0`) cannot carry per-eye stereo. `list` and
  `watch` print a warning under/after such a display; if it carries the
  headset signature (EDID vendor `0x4DD9` "SNY", or any mode 4000 pixels
  wide) the warning says so explicitly. The signature is a warning label,
  never identity — the width-4000 check alone can false-positive on a real
  4000-wide display.
- **Mode read-back.** After macOS accepts the change, the
  tool reads the actual mode back with `CGDisplayCopyDisplayMode` and prints
  `actual mode after set: WxH @ R Hz`. If width, height or refresh differ
  from what was asked (refresh tolerance ±0.5 Hz, the same one the selector
  uses), it warns that the mode did not stick and exits **7**. `restore`
  does the same.

## Notes and limits

- `set` saves the previous mode to
  `~/Library/Application Support/psvr2-displays/restore.json` and the change
  applies to this login session's window server. macOS may keep display
  settings per user across logins; run `displays restore` before logging out
  to be sure.
- The change is made with `CGCompleteDisplayConfiguration(…, .forSession)`. Until WP-21 it was
  `CGDisplaySetDisplayMode`, whose mode, says Apple's header `CGDirectDisplay.h`, goes back when the
  program that set it ends: here, at once.
- The mode list includes HiDPI ("looks like") modes; the tool de-duplicates
  by pixel size, because what matters for the headset is the pixel clock.
- Selection rules (unit tested in `tests/`): exact match within 0.5 Hz, else
  the nearest refresh rate at the same pixel size, else the mode is not
  offered and the tool lists what is.
- No serial numbers or personal data are printed (CLAUDE.md rule 7): display
  IDs, vendor/model numbers, sizes and modes only.
- **Setting a mode on a real external display is not hardware tested yet**
  (including the read-back and exit-7 path); there was no external display
  when this was written. The built-in refusal, the selection logic, the
  mirroring-warning logic and the read-back comparison are unit tested; see
  `docs/macos-port/reports/WP-05.md`.
