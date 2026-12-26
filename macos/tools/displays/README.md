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
| `displays list` | Each online display: ID, built-in/external, vendor and model numbers (hex), physical size, current mode, all modes (pixel sizes, HiDPI de-duplicated) |
| `displays watch` | Prints the state now, then a line for every reconfiguration (display added/removed, mode changed) until Ctrl-C |
| `displays set <id> <WxH@Hz>` | Sets an **external** display's mode. **Refuses the built-in screen** (exit 3). Saves the previous mode first |
| `displays restore` | Puts the mode saved by the last `set` back |
| `--dry-run` on `set`/`restore` | Shows what would happen, changes nothing |

Example for headset day (H-03, the 1080p cinematic mode):

```sh
displays list                  # find the headset's ID
displays set <id> 1920x1080@60
displays restore               # when done
```

Exit codes: 0 ok, 1 usage, 2 no such display, 3 refused (built-in),
4 mode not offered, 5 CoreGraphics error, 6 nothing saved to restore.

## Notes and limits

- `set` saves the previous mode to
  `~/Library/Application Support/psvr2-displays/restore.json` and the change
  applies to this login session's window server. macOS may keep display
  settings per user across logins; run `displays restore` before logging out
  to be sure.
- The mode list includes HiDPI ("looks like") modes; the tool de-duplicates
  by pixel size, because what matters for the headset is the pixel clock.
- Selection rules (unit tested in `tests/`): exact match within 0.5 Hz, else
  the nearest refresh rate at the same pixel size, else the mode is not
  offered and the tool lists what is.
- No serial numbers or personal data are printed (CLAUDE.md rule 7): display
  IDs, vendor/model numbers, sizes and modes only.
- **Setting a mode on a real external display is not hardware tested yet**;
  there was no external display when this was written. The built-in refusal
  and the selection logic are tested; see `docs/macos-port/reports/WP-05.md`.
