# A hand slides off and jumps: findings (2026-12-25), open

**The root cause is not proven, and nothing is fixed.** One fix was tried, didn't help and was taken out. `main` (`7d906be`) has none of it.

**What was seen:** SteamVR run of 18:19, session time 15624.8 to 15630.5 s: hand tracking good overall, but when the right hand was
lowered at the end it glitched. From the log: it jumped 10 to 20 cm several times and vanished twice for a moment (15625.24 and 15630.11 to .31).

**Two models follow each hand:** UmeTrack gives the fingers and cuts each next picture out around its own last place. MediaPipe reads the same
hand and confirms it. The rules are in `monado/src/xrt/drivers/psvr2/psvr2_hand_tracking.c` (`ut_follow`, `ut_plan`, the `UT_*` constants).

**Seen on a recording** (14:17 recording, LEFT hand, 1065.3 to 1067.5 s; the joints were drawn over the pictures):
- UmeTrack slides up onto the fingers, takes them for the whole hand, and so puts the hand too small and too far away: 42 to 59 cm.
- For about the first 0.2 s MediaPipe is still on the real hand (certainty 0.97), 27 to 37 mm from UmeTrack.
- The driver counts anything under `UT_ON_HAND_MM` = 40 as "on the hand" (used in `ut_plan`), so the wrong place is confirmed, not corrected.

**The 18:19 log looks the same for the right hand** (no pictures of that run exist, so it can't be proven for it):
- It goes away along the line of sight: z -29, -40, -50 cm. Uncertainty 0.011 to 0.019, normally about 0.009.
- MediaPipe is mostly 15 to 42 mm off, nearly always under the 40.
- The distance check between two cameras worked in 20% of that report's pictures for the right hand, 88% for the left.
- Log lines "Fingers left/right" give UmeTrack's own place. A hand "shown where it was last sure" didn't move in the headset.

**Ruled out:** bright surroundings (2 to 5 times brighter around the hands didn't cause it).
**Not known:** what starts the slide. In the recording the hand was at one camera's edge; in the 18:19 run it was in the middle of both pictures.

**The fix that was tried:** the next cut-out starts where MediaPipe has the hand, whenever it sees one. One replay through the full driver,
78 s, 335 samples per hand, one run each, so a difference of 1 or 2 can be chance:

| | Left before | Left after | Right before | Right after |
|---|---|---|---|---|
| Uncertain (0.013 or more) | 18 | 20 | 4 | 5 |
| More than 20 mm from MediaPipe | 17 | 23 | 15 | 14 |
| No hand | 14 | 14 | 14 | 16 |

The left hand slid off at 1065 s just the same (43 to 57 cm). So "the cut-out follows its own last place" is **not supported** as the cause.
But it was never logged how often the correction took effect. An earlier test program showed a gain (right hand unseen in 244 pictures, then 77);
that run was unfinished and without the driver's own rules, so it doesn't count.

**Where to go on:**
1. First count how often the tried fix is applied. Look at `got.timestamp_ns == g->asked_ns` in it: `asked_ns` is overwritten with every new
   question, so if MediaPipe answers later than that, the correction is never used. Seen while reading the patch, **not checked**.
2. If it was applied and still didn't help: UmeTrack's memory of earlier pictures is the next suspect, not tested on its own. Clearing it together
   with a size correction made things worse in the test program.
3. Find what starts the slide, then fix that.

**Rules:** fix the root cause, no cover-up and no new rule beside the old ones. The code is shared by Linux and Windows.

**The tried change:** `hand-slide-off-rejected-2026-12-25.patch` beside this file, on top of `a9c4ac7`. Rejected, not applied. The replay program is
`hands/driver_ht_replay.c`; the recording shows a room, so it isn't in the repository.
