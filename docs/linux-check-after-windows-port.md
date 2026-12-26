# For the Linux check after the Windows port (2026-12-25)

**The job:** make sure everything still works on Linux. Local `main` is about 210 commits ahead of `1e6dbf4`, the last state that ran on Linux.
Since then **nothing was compiled, tested or run on Linux.** That Linux is unaffected comes from reading the code. The Windows side was built with
MSVC and played on one PC.

Compare with `git diff 1e6dbf4 main -- <file>`. The commit messages say why; those named here are a good start.

## Try this first: the controller timing patch

`docs/controller-tracking/linux-head-timing-to-try-2026-12-25.patch`, for this `main`: `git apply` it.

- **The fault, on Linux too by the code:** a camera picture of the controllers' lights is about 24 ms newer than the newest head position. The tracker
  took the old one, so with the head moving the controllers were up to 3 cm off and went along with the head.
- **The fix** carries the head pose on to the picture's time with the gyro (`psvr2_head_at_windows.h`). On Windows it's on: `350ff65`, `15e416e`.
- **On Linux it's off,** behind `#ifdef _WIN32`. The patch only takes those switches away. It was never compiled or tried on Linux.
- `PSVR2_TRACKER_HEAD_AT=0` turns it off again to compare. Move the head with the controllers held still: they shouldn't go along.
- If it stays, the header's name and its comment ("Windows only") and the gate of `tests_psvr2_head_at_windows` have to follow.

Do the check of `main` without the patch as well, or a new fault can't be told from the old ones.

## Behaviour that changed on Linux too, on purpose

These are faults in shared code, fixed for both systems. Look here first if something behaves differently.

| What | Where | Commits | What to look at on Linux |
|---|---|---|---|
| **Head position:** positions the headset marks as not tracked are left out; after a loss it goes on from where the head is. The "head is still" rule and the old carry-over are deleted | `psvr2.c`, `psvr2_slam_watch.h`, `psvr2_pose_filter.*` | `f821c72`, `f922606`, `b420681` | No jumps, no standing still, no drift with a resting head |
| **Slide check, new:** compares the headset's room pictures and takes a slow slide out. On by default, a thread of its own. `PSVR2_ROOM_HOLD=0` turns it off | `psvr2_room_hold.*`, `psvr2.c`, `ovrn_backend_monado.cpp` | `19ac168`, `5ffd52e`, `e23c0d1` | View, controllers, hands and room move together; CPU use |
| **Room recognition:** less contrast needed, lit areas left out, repeated spots don't spoil a match | `ovrn_reloc.cpp` | `a9c4ac7` | A room set up once is recognised in the next session. A map saved before has to be made again |
| **Hands:** brighter cut-outs, the bottom cameras at full size with all four only when needed, held when in doubt, left and right not mixed up | `psvr2_hand_tracking.c`, `psvr2_hand_cameras.h`, `psvr2_hand_predict.h`, `psvr2_ht_ut_core.*`, `hg_sync.*`, `hg_followed_off.hpp` | `c1329d8`, `9edea33`, `7e661f9`, `4ec93b9`, `7bc6a97`, `80f71cc`, `89993d0`, `2c35c4e` | Both hands, fists, hands at the side and above |
| **Controllers just after switching on:** right angle before the alignment is learned | `pssense_driver.c` | `685f9d4` | Switch one on, cover it, look at its angle. Not checked on Windows either |
| **Crash fixes:** a hand controller read after its memory was freed; a processor or model the fast hand calculation can't take | `ht_ctrl_emu.cpp`, `psvr2_ht_umetrack.cpp` | `bfac4e9`, `e6e4108` | Nothing should change |
| **Recording the room, new:** `RECORD_ROOM=1`. The log summary reads the tracker's report as it is now | `launch-steamvr.sh`, `summarize.sh`, `psvr2_room_record.*` | `19ac168`, `7065693` | Both scripts still run |

## Shared lines that should behave the same: the build tells

- `monado/CMakeLists.txt`: the PS VR2 and Sense drivers need `XRT_HAVE_LINUX OR WIN32`. `FindONNXRuntime.cmake`: the search for Linux moved into a branch.
- `drivers/CMakeLists.txt`, `tests/CMakeLists.txt`: new source files and tests. `targets/steamvr_hand_view/CMakeLists.txt`: `rt` is linked in a line of its own.
- `rename` became `XRT_RENAME` in several files; on Linux it is `rename` (`os/os_rename.h`).
- `h_hid_hidapi.c`: a write reports at most the asked length.
- `psvr2_ht_ut_net.cpp`: the fast hand calculation was rearranged for MSVC. The results have to be the same (`tests_psvr2_ht_ut_net`).
- `comp_multi_system.c`, `comp_multi_passthrough.h`, `xrt_passthrough.h`, `target_builder_psvr2.c` (`b89c94a`): passthrough without WayVR.
  `without_wayvr` is only set on Windows. On Linux passthrough stays off by default and WayVR still starts the sky.
- `launcher-gui/`: the Linux parts are now behind `#[cfg(unix)]`, Windows' are in `src/win/`. `Cargo.toml` and `Cargo.lock` changed.
- `monado/src/xrt/targets/CMakeLists.txt`, `ipc/`: `monado-ctl` and 64-bit handles for Windows (`c0c2d71`, `b5af0d1`).

New Windows-only files carry `_windows`, `_mswin` or `msvc` in their names, or are in `windows/`, `launcher-gui/src/win/` and `targets/headset_visibility/`.
Linux must not build any of them.

## Suggested order

1. Build `main` with `build-driver.sh`, and the app. Fix what doesn't compile.
2. Run the tests. `tests_joint_estimator` failed 9 times before the port too. New for both systems: `tests_psvr2_room_hold`, `tests_psvr2_room_record`,
   `tests_psvr2_hand_cameras`, `tests_hand_followed_off`. `tests_psvr2_slam_carry` is gone with the code it tested.
3. SteamVR: head, both controllers, bare hands, Room View, a saved room in a second session.
4. Monado: start, a game, passthrough with WayVR, stop.
5. The timing patch above, compared with and without.

## Known and still open, on both systems

- **A hand sometimes slides off and jumps.** The cause isn't proven: `docs/hand-tracking/hand-slide-off-2026-12-25.md`. The patch beside it
  (`hand-slide-off-rejected-2026-12-25.patch`) **didn't help: don't apply it as a fix.** The note says what to check before trying it again.
- The slide check may no longer be needed now that untracked positions are left out. Not decided.
- Rules that can still get in each other's way: the slide check can overshoot when the headset jumps back; a switched-off controller stays
  connected beside a hand; the check for a wrong controller angle compares the tracker with itself.

Fix root causes, no workarounds. A change needed only on Linux must leave Windows as it is, as the port did the other way round.
