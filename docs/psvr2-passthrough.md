# PSVR2 passthrough on Linux and Windows: SteamVR and Monado

PSVR2-DriverKit shows your room through the PlayStation VR2's cameras:

- **In SteamVR:** Room View and the camera near your play-area walls. Stable.
- **On Monado (OpenXR, without SteamVR):** your room behind [WayVR](https://github.com/wayvr-org/wayvr)'s windows, or
  over a running game. Off by default.

Repository: <https://github.com/mkooner/PSVR2-DriverKit>

## SteamVR

### What you get

- **Room View:** SteamVR's camera view of your surroundings. Press the headset's **function button** (under the
  visor) to toggle it, or use the SteamVR dashboard.
- **The camera near play-area walls:** when you get close to your boundary, SteamVR shows the camera picture there.
- **Camera in room setup:** SteamVR's room setup can show the camera while you draw the play area.

### Turn it on

DriverKit → Compile Driver tab → **Turn on PS VR2 features**, once, with SteamVR closed. This switches on SteamVR's
camera features for the PS VR2. **Undo** puts your previous SteamVR settings back.

### Settings

| Setting | Values | Use |
|---|---|---|
| Headset cameras in SteamVR | `on` (default), `noimages`, `off` | `off` removes the camera from SteamVR completely. |
| Lighter camera picture | off (default) / on | Half-size picture (1016×508 instead of 2032×1016), for PCs where Room View stutters. |

The driver sends the camera picture 15 times a second while Room View is hidden and at the full rate (60) after you
open it with the headset's function button, to keep SteamVR's uploads to the GPU small. Opened another way, it can stay
at 15. During SteamVR's room setup it is always 15.

## Monado

### Turn it on

1. DriverKit → Settings → **OpenXR service settings** → **Camera passthrough**. It takes effect the next
   time monado-service starts. Started by hand: set `PSVR2_PASSTHROUGH=1` for `monado-service`.
2. Below it, pick the **sky** WayVR starts with: **Still lake** (default), **Ridgeline**, **Above the weather** or
   **Ringed giant**, or **None** for black. By hand: `PSVR2_SKYBOX=lake`, `ridgeline`, `clouds`, `giant` or `none`.
3. In WayVR, leave **Settings → Appearance → Enable passthrough** on (its default).
4. Start Monado OpenXR (Launcher tab), then WayVR.

While it's off, none of it is loaded and OpenXR apps are only offered the opaque background.

**On Windows** it's on by default and needs no WayVR: monado-service shows the sky by itself whenever no game runs, and the
button works as below. Your controllers, or your hands, are shown in front of the sky (**Controller Models**, also on by
default there; in the 0.6 zip, not yet in its setup program). Steps 3 and 4 fall away. **Camera passthrough** off (`PSVR2_PASSTHROUGH=0`) turns all of it off.

### The headset's function button (under the visor), while WayVR is running

| | Press | Press again |
|---|---|---|
| No game running | Your room instead of the sky you picked | The sky |
| A game running | Your room over the game, WayVR's windows on top | The game |

- WayVR starts with the sky, and the cameras stay off until you press the button. A game always starts uncovered.
- The game stays visible until the cameras' first picture is there, and comes back if the cameras stop.
- **The game keeps running while your room covers it, and still gets your controllers' input.**
- With WayVR's **Enable passthrough** off, or without WayVR, the button does none of this (on Windows it always does).

Other OpenXR apps that ask for an alpha-blended background get the camera picture behind what they draw.
`XR_FB_passthrough` isn't supported.

### Cost

The cameras deliver 60 pictures a second, and each one is moved to your newest head position on every display refresh.
While your room is shown, the driver uses one CPU thread (about 10 ms per picture on our test PC). The cameras' passthrough mode
stops about 2 seconds after the room was last shown.

## Recolor camera (experimental, Linux)

An AI model (DDColor-Tiny) colours the headset's black-and-white camera picture in mixed reality games, the ones that show your
room behind or around them. Room View and the room behind WayVR stay black and white.

1. Compile Driver tab: tick **Compile Camera Recolor** and press **Install dependencies**. This also downloads ONNX Runtime, its
   WebGPU plugin and the model into `~/.local/share/PSVR2-DriverKit/recolor`, about 290 MB, each checked against its SHA-256.
2. Press **Compile Driver**.
3. Settings tab: turn on **Recolor camera** for SteamVR, Monado or both.

It runs on your graphics card through Vulkan, on NVIDIA, AMD and Intel, x86_64 only. It uses part of the card while you play, and the
colour is a frame or two behind the picture. Mixed reality games on SteamVR need **Direct mode** on.

## Limitations

- **Monado:** the room is drawn as if it were 2 m away, so things much nearer or farther look slightly off in size and
  position. The cameras look down and outwards: the top of the view is black, lowest towards the nose.
- **Monado:** not tested together with bare-hand tracking.
- **Intel Arc GPUs:** SteamVR's compositor can crash while it builds the camera view (a Mesa driver issue). Set
  Headset cameras in SteamVR to `off` on those PCs.
- The headset's cameras are black and white. Only Recolor camera adds colour, in mixed reality games.

[Troubleshooting](troubleshooting.md) · [SteamVR](psvr2-steamvr-linux.md) · [OpenXR](psvr2-openxr-linux.md)
