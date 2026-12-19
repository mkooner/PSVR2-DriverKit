# A render size for one app (Monado)

In DriverKit: Launcher → **App Settings**. Drop an app in or browse to it, set its render size and arguments, and press
**Save**. Monado only; SteamVR has its own resolution per game. The rest of this page is for developers.

An app asks monado-service once, as it starts, what size to render at. It gets, in this order:

1. its own size, if it has one in `app_render_sizes.json`;
2. the Render size slider's (Headset Modes), also when moved while Monado runs.

An app that is already running keeps its size. Nothing has to be sent to the service or restarted: it reads the file
each time an app starts.

Both files are in `$XDG_CONFIG_HOME/monado`, or `~/.config/monado` without it. Either may not exist yet.

## `app_render_sizes.json`: written by DriverKit, only read by Monado

```json
{"version": 1, "apps": [{"path": "/games/Blade & Sorcery/BladeAndSorcery.exe", "percent": 70},
                        {"name": "The Wind Waker HD", "percent": 80}]}
```

- `path`: the app's file, in full. This is what App Settings writes. It counts for the process that asks and for the
  programs that started it, the nearest first, so a launcher's entry also holds for the game it starts. Native programs,
  scripts, AppImages and Windows programs (`.exe`) under Wine or Proton are recognised.
- `name`: exactly as in `apps_seen.json` (upper and lower case, spaces). It goes before a path. DriverKit doesn't write
  these, and keeps the ones it finds.
- `percent`: 50 to 200, of the headset's 2000 x 2040 per eye, as the slider. Anything else is ignored, with a line in the
  log, and the app follows the slider.
- An app that should follow the slider is left out.
- Write it to a new file beside it and rename that over it, so an app starting just then never finds half of it. A file that
  isn't JSON counts as none.

## `apps_seen.json`: written by Monado, only read by DriverKit

```json
{"version": 1, "apps": [{"name": "The Wind Waker HD", "last_seen": 1766190000}]}
```

- Every app that started a session, the latest first, up to 200. `last_seen` is Unix time in seconds.
- Overlays (WayVR, the hands and controllers over it) aren't in it, and neither are programs that only connect.
- A game and its launcher can be two apps ("WWHD VR launcher", then "The Wind Waker HD").

## Good to know

- A change is used the next time that game starts.
- DriverKit keeps the arguments in its own settings. Monado doesn't need them.
- The log has `App '...' has a render size of its own: 70%, 1400x1428 per eye` when one is used.

Code: `monado/src/xrt/ipc/server/ipc_server_app_sizes.h`, `launcher-gui/src/app_settings.rs`. Tests: `tests_ipc_app_sizes`.
