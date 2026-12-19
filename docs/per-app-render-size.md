# A render size for one app (Monado)

For developers: the part in monado-service is done, DriverKit has no controls for it yet. Monado only; SteamVR has its own
resolution per game.

An app asks monado-service once, as it starts, what size to render at. It gets, in this order:

1. its own size, if it has one in `app_render_sizes.json`;
2. the Render size slider's (Headset Modes), also when moved while Monado runs.

An app that is already running keeps its size. Nothing has to be sent to the service or restarted: it reads the file
each time an app starts.

Both files are in `$XDG_CONFIG_HOME/monado`, or `~/.config/monado` without it. Either may not exist yet.

## `app_render_sizes.json`: written by DriverKit, only read by Monado

```json
{"version": 1, "apps": [{"name": "The Wind Waker HD", "percent": 70}]}
```

- `name`: exactly as in `apps_seen.json` (upper and lower case, spaces).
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

## For the controls

- A game is in the list once it has run on Monado.
- A change is used the next time that game starts.
- The log has `App '...' has a render size of its own: 70%, 1400x1428 per eye` when one is used.

Code: `monado/src/xrt/ipc/server/ipc_server_app_sizes.h`. Tests: `tests_ipc_app_sizes`.
