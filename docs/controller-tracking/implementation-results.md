# Implementation results — controller tracking reliability

Each fix: failure mechanism → change → measured proof vs baseline. Nothing is claimed
without a measurement; trade-offs are reported. Commands reproduce every number.

Environment: this machine (24 cores), CPU-only runs, repo `main` @ 9b8b118db + changes.
Datasets: `psvr2-test/logs/dataset-20261213-*` with `sense-*-L/R.csv` IMU traces.

---

## Fix 1 — backoff for failed lost-device searches (2026-12-17)

### Failure mechanism (confirmed by measurement)

Sam's logs show chronic camera-sample drops (Nov 22–Dec 15: up to 22,354 slow drops a
day; Dec 15 OpenXR session: 17,083). The drop mechanism is the tracker's single-slot
per-camera queues (t_constellation_tracker.cpp `deferSampleToSlowThread` /
`constellation_tracker_camera_push_blobs`): a drop means the slow thread is slower than
the incoming camera rate.

The Dec 15 session's state: 21–43 blobs a frame (clutter/stray lights) with controllers
in a lost state — "searches 300 found 0" per device per 5 s, 602 slow drops in the same
5 s. Tracker code was identical between the drop-heavy and drop-free builds (git), so
this is a runtime state, not a regression.

Reproduced offline (ct_replay, dataset 203924 + `CT_ROOM_LIGHTS=20` + both controllers
hidden 20 s via `CT_CAP_LEDS=0`, head still moving):

- Clean scene, device lost: processing during the lost window is cheap (mean 0.4–0.5 ms)
  — a lost device alone does NOT saturate the thread.
- Clutter (32–38 blobs/frame) + both devices lost: hidden-window processing mean 2.8 ms,
  **p99 46.3 ms, max 62 ms** a camera frame. At 60 fps a camera (16.7 ms budget) that
  drops ~half its slow samples — the Dec 15 signature.
- Cranking the existing throttle (`T_CONSTELLATION_LOST_SEARCH_EVERY` 4 → 64) cut the
  hidden-window processing 9.56 s → 1.34 s: the lost-device searches are the cost. Every
  blob anchors every LED combination in the correspondence search, so clutter multiplies
  the cost.
- Throttling does not hurt re-acquisition: when the hidden window ended, controllers
  came back +0.01 → +0.39 s later (fast path, multi-camera search and the joint
  estimator are not throttled).

### Change

`monado/src/xrt/tracking/constellation/t_constellation_tracker.cpp` +
`t_constellation_tracker_internal.hpp`:

- `LostSearchMemo` gains `fail_streak` (per camera, per device).
- While a device is lost, this camera searches for it every
  `T_CONSTELLATION_LOST_SEARCH_EVERY << min(fail_streak, T_CONSTELLATION_LOST_BACKOFF_MAX_SHIFT)`
  samples instead of every `T_CONSTELLATION_LOST_SEARCH_EVERY`.
- The streak resets when the device is found or is no longer lost; new option
  `T_CONSTELLATION_LOST_BACKOFF_MAX_SHIFT` (default 4 = 16×, about a second at 60 Hz;
  0 = old fixed-rate behaviour exactly).

Losses under ~1.5 s keep the old search rate (the streak needs ~16 failed searches to
reach the cap); long losses — the expensive ones — back off to ~1 search a second per
camera. The fast path, multi-camera search, two-light search, joint estimator and LED
timing probes are untouched.

### Proof

Deterministic replays (same scenario, backoff off vs on):

| Metric (20 s lost window, clutter) | off | on |
|---|---|---|
| Total processing in window | 9.41 s | **1.38 s (−85%)** |
| p50 / p95 / p99 / max a frame | 2409 µs / 4582 / 46315 / 60809 | **15 µs / 2781 / 3972 / 57720** |

The p99 now sits far below the 16.7 ms slow-thread budget — the saturation regime is gone.

Real-time replays (tracker's own threads, recorded pace — the mode where drops happen):

| | backoff off | backoff on |
|---|---|---|
| Slow sample drops | 545 | **164 (−70%)** |
| Fast sample drops | 0 | 0 |
| dev0 / dev1 fix share | 65% / 60% | 62% / 76% |

All four baseline datasets (backoff on, default):

| Dataset | dev0 fixes (baseline → new) | dev1 fixes | pose delta at common fixes |
|---|---|---|---|
| 200132 | 560 → 546 | 330 → 332 | 0.0 cm (p95 3.9 dev1) |
| 203924 | 4142 → 4120 | 3756 → 3752 | 0.0 cm |
| 215431 | **269 → 1265 (4.7×)** | 1463 → 1461 | 0.5 cm (p95 1.0 dev0) |
| 220450 | 1443 → 1426 | 1429 → 1371 | 0.0 cm |

- 215431 dev0: gap time 71% → 27% of the session; the 1,056 new fixes were checked
  against the recorded pictures: **977 (92.5%) have ≥4 of their LEDs landing on real
  blobs within 1 cm** (histogram peaks at 6–7 LEDs); the other 79 are 2–3-LED borderline
  matches within existing acceptance. No jump increase (dev0: 0 in both; dev1: 2/0.39 m →
  1/0.10 m). Interpretation: thinning the noisy per-camera searches lets the better
  re-acquisition paths (multi-camera, joint) do their job.
- 220450 dev1 −58 fixes (−4%): the lost fixes are 84 isolated single-frame clusters
  spread across the session, not a systematic region — marginal reordering noise; watch
  item for the final A/B, not a regression region.
- ctest after the change: **same 3 pre-existing failures, no new ones** (68/71).

### Trade-offs

- Worst-case per-camera re-acquisition latency via the slow-search path grows to ~1 s
  while a device stays lost (capped). Measured end-to-end re-acquisition impact: +0.38 s
  on one synthetic device, −1.9 s on another; no dataset lost fix share beyond noise.
- One max frame time (57.7 ms) remains in the clutter scenario — the deep-search tail on
  a single frame. Not saturated-level, but noted; a per-search work cap is a candidate
  follow-up if hardware shows residual drops.

### Reproduction

```sh
ninja -C monado/build constellation
MONADO_SRC=$PWD/monado MONADO_BUILD_DIR=$PWD/monado/build ctreplay/build.sh
L=~/Documents/Claude/Monado/psvr2-test/logs; W=/tmp/opencode/replay-baseline
# deterministic A/B
for shift in 0 4; do
  T_CONSTELLATION_LOST_BACKOFF_MAX_SHIFT=$shift CT_ROOM_LIGHTS=20 CT_CAP_LEDS=0 \
  CT_CAP_DEVICE=-1 CT_CAP_ON_S=20 CT_CAP_OFF_S=60 CT_CAP_START_S=5 \
  CT_REPLAY_DUMP_FRAME_TIMES=1 \
  ctreplay/ct_replay $L/dataset-20261213-203924 $L/sense-20261213-203924-L.csv \
    $L/sense-20261213-203924-R.csv $W/ab-$shift.csv
done
# real-time A/B: same, plus --realtime (flags AFTER the four positional args)
# baseline datasets: ctreplay/ct_replay $L/dataset-20261213-$d ... $W/fix-$d.csv
# new-fix verification: CT_TRACE replay + losscheck truth.py match() over new-only fixes
```

---

## Fix 2a — the IMU-up gravity gate (2026-12-17)

### Failure mechanism (confirmed by measurement)

The oracle bucket behind the 89.66% → 95% gap: 49% of loss exposures had the right
pose recoverable from ≥6 visible LEDs. Deep-dived on the worst dataset (215431, 321
recoverable loss exposures, oracle-proven) with temporary instrumentation
(`CT_PRIOR_LOG`, MCS candidate/counter debug logs — all marked TEMP, to be removed
before committing):

- The prior is NOT the problem: the gyro-corrected prior rotation is 5.7° median /
  9.3° p90 from truth (0% beyond the search's 55° turn gate), position 12.6 cm median.
  Measured natively (no convention assumptions) at all 321 exposures.
- The blocker is the 35° IMU-up gravity gate. The found-again logs' own counters show
  176–525 per-camera search candidates turned down as "IMU up" per event in baseline
  runs, ~0 with the gate widened. Cause is documented in the driver: the 3DoF fusion's
  tilt drifts 13–47° in play because the optical-tilt correction (pssense_optical_tilt)
  only holds while tracked; during a loss the up estimate is stale and the gate vetoes
  correct poses. The recorded CSV IMU quaternion is the live fusion output, so replay
  is faithful and the mechanism transfers to Sam's machine.

### Change

`T_CONSTELLATION_GRAVITY_GATE_DEG` default 35 → 70 (one line + comment in
t_constellation_tracker.cpp). Env var still overrides. The gate's false-positive role
(upside-down/mirror ambiguity, ~180°) keeps its margin at 70°.

### Proof

Sweep {55, 70, 90}° × all four Dec 13 datasets vs the current build at 35° (unique
(device, exposure) fixes):

| Dataset | net @55 | net @70 | net @90 | new-fix dist to nearest baseline fix (med/p90) | lost |
|---|---|---|---|---|---|
| 200132 | +62 | +57 | +62 | 1.6/3.6 cm | 17–22 |
| 203924 | +100 | +206 | +294 | 1.4/4.0 cm | 0–11 |
| 215431 | +273 | +301 | +336 | 2.2/6.1 cm | 5–10 |
| 220450 | +223 | +295 | +430 | 2.2/4.9 cm | 22–30 |
| total | +658 | +859 | +1122 | — | 52–63 |

- Gains are monotone in gate width with no false-positive cliff at 90°: every new fix
  sits 1.4–2.4 cm (median) from the trajectory's existing fixes — genuine
  re-acquisitions, not off-trajectory false locks.
- Correctness on 215431 at 90°: of 344 new fixes, 332 (96.5%) verified by blob landing
  (≥6 LEDs on recorded blobs within 1.2 cm, ≥70% of geometrically expected); the 12
  suspect are low-LED or partially-occluded matches, examined before shipping.
- Healthy tracking unchanged: common-fix position deltas 0.0 mm median on all datasets
  (>1 cm on ≤10% of 200132 dev1's marginal fixes only; 0.1–0.4% elsewhere).
- Lost fixes (52–63) are marginal single-frame reordering near the trajectory
  (0.4–3.3 cm), not systematic regions.

### Trade-offs

- The gate is the thinner at 70° than 35°: poses disagreeing with a stale IMU up by
  35–70° now pass the search/accept up-check. Other guards are untouched (multi-camera
  uniqueness, turn gates 25°/20°, 40 ms confirmation, gyro gate 15°, min-LED counts).
- 90° measures better on these datasets (+1122 vs +859) but leaves less margin; the
  hardware run on Sam's machine decides between them (Phase 5).
- This does NOT fix the multi-camera search's structural gap (Blocker B below) —
  complementary, not overlapping.

### Reproduction

```sh
L=~/Documents/Claude/Monado/psvr2-test/logs; W=/tmp/opencode/replay-baseline
for G in 55 70 90; do for D in 200132 203924 215431 220450; do
  T_CONSTELLATION_GRAVITY_GATE_DEG=$G ctreplay/ct_replay $L/dataset-20261213-$D \
    $L/sense-20261213-$D-L.csv $L/sense-20261213-$D-R.csv $W/gate$G-$D.csv
done; done
# baseline: current build without the env var (base35-*.csv / instr3-215431.csv)
# blob landing: CT_TRACE run + losscheck truth.py match() over new-only fixes
```

---

## Fix 2b — strong-stop candidates must be prior-consistent (2026-12-17)

### Failure mechanism (confirmed by measurement)

In the multi-camera search, a "strong" candidate (10+ LEDs) stopped the whole
enumeration. Replaying 215431 with the Fix 2a build (gate 70°) and MCS debug logs, the
search was cut short **121 times** by wrong strong candidates — ring steps on the
device's own free LEDs, 20–45° from the prediction — and in all 70 recoverable
exposures they cut, the true pose was never tried (every one ended "0 refined passed";
the refine then turned the wrong strong candidate down and the device stayed lost).

### Change

A strong candidate stops the search only within the refine's own turn limit
(`kMultiCameraSearchMaxTurnDeg`, 25°) of the prediction's orientation — stop exactly
where the refine would accept the orientation, continue where it would reject it.
`t_constellation_tracker.cpp` (~line 3162); the old unconditional stop is gone.

An initial 15° variant was measured too (net +59 vs +55 unique fixes across the four
datasets, identical 200132 regression) — threshold-independent, so the
refine-aligned 25° was kept as the principled limit.

### Proof

- Mechanism, 215431: strong stops **121 → 40**. Of the 321 oracle-recoverable loss
  exposures, 80 now produce search candidates; **60 of those 80 have a candidate within
  3 cm of the true pose (median 1.4 cm)**, and **58 of those 60 are fixed within
  0.15 s**. (Correction to an earlier intermediate claim: "0/321 near-true candidates"
  was a frame-convention bug in the analysis — MCS candidate positions are dumped in the
  OpenCV world, the oracle positions in the OpenXR world; the F-sandwich flips y/z.
  Under the correct correspondence the candidates land at cm scale, as above.)
- Unique (device, exposure) fixes vs the Fix 2a baseline (gate 70°):

  | Dataset | 200132 | 203924 | 215431 | 220450 | total |
  |---|---|---|---|---|---|
  | net | −3 | +18 | +13 | +27 | **+55** |

- Frame-time fix% (ct_replay report): 215431 dev0 82→83% (16→15 gaps, 7.4→7.3 s),
  220450 dev0 77→78% (13.0→12.9 s), 203924 dev0 14→13 gaps (6.3→6.0 s); 200132 dev1
  58→57% — the one regression, analysed below.
- New fixes sit on the trajectory: distance to the nearest baseline fix 0.7–1.8 cm
  median (p90 2.1–6.1 cm).
- Common fixes: 0.0 mm median delta on all datasets. 200132 dev1 is the exception:
  28% of its common fixes shift >1 cm (max 4.6 cm), all inside 3 re-acquisition
  clusters — when the search runs longer, a different candidate is accepted first and
  the whole re-acquisition segment settles a few cm differently. Documented, not
  hidden; it is re-acquisition snap variance, not healthy-tracking drift (dev0: 0/546).
- ctest: 68/71, the same three pre-existing failures, no new ones.
- Pipeline cost: per-frame processing mean 203924 1053→755 µs, 215431 674→616 µs,
  220450 843→785 µs, 200132 1008→1036 µs with the worst outlier gone (115.3 ms →
  13.9 ms). Continuing the enumeration on wrong strong candidates costs nothing
  measurable — re-acquisition happens sooner, so fewer searches happen at all.

### Trade-offs

- **200132 dev1 regression (the −3):** a single contiguous segment at the end of the
  session (positions 0.89–1.0): 37 fixes lost, 34 gained, internal gaps >0.1 s 5→7
  (3.9→4.1 s). The dominant loss there — the device stops being fixed ~11.4 s before
  session end — is identical in both builds (14.3 s total loss time, unchanged). The
  regression is threshold-independent (same at 15° and 25°) and not ambiguity-driven
  (0 ambiguous rejections in the instrumented runs).
- The gain is real but modest: loss-interval structure barely moves, because most of
  the remaining loss time in these replays is identical across builds. The oracle
  breakdown of the remaining losses (running) decides the next target.
- Search cost protection is kept, not removed: right candidates still stop the search
  early (the prediction is 5.7°/9.3° median/p90 from truth while lost, so a right
  strong candidate is well inside 25°).

### Reproduction

```sh
L=~/Documents/Claude/Monado/psvr2-test/logs; W=/tmp/opencode/replay-baseline
# A/B: gate70-* vs fix2b25-* (current build); unique-ts fix comparison + ct_replay reports
# mechanism: CT_MCS_BLOBS=1 CONSTELLATION_TRACKER_LOG=debug ct_replay ... 215431
#   -> strong-stop count, MCS cand positions (OpenCV world: F-flip vs oracle), blob dumps
```

---

## Phase 2 status — what loss time is left after Fix 1 + 2a + 2b (2026-12-17)

Re-oracle on the current build's own loss events (oracle2.py: oracle.py with the
event-gap cap raised 1.2 s → 20 s so long losses are covered; fresh CT_TRACE of the
current build). Categories as in baseline-results.md §3 (`good` = matched ≥4 and ≥60%
of geometrically expected):

| Dataset | loss time (fix% window) | right pose ≥6 LEDs | 4–5 LEDs | spots, no pose fits | 1–3 spots / none |
|---|---|---|---|---|---|
| 200132 | 3.7 s (7 events) | **85.5%** | 3.1% | 9.3% | 2.1% |
| 203924 | 12.4 s (29 events) | 29.7% | 3.6% | 12.2% | 54.5% |
| 215431 | 15.8 s (41 events) | 16.2% | 4.6% | 26.9% | 52.3% |
| 220450 | 24.6 s (50 events) | 30.7% | 5.7% | 28.2% | 35.4% |

- The pool shrank more than the recoverable share: baseline had 3,171 loss exposures
  at 49.0% recoverable; the current build has 2,151 at 36.1% — Fix 1/2a/2b ate the
  recoverable bucket disproportionately, as targeted.
- **~50% of the remaining loss time is barely/nothing visible** (LED-sync dark,
  occlusion, out of view) and ~20% is "spots but no pose fits" (clutter/ambiguity —
  the false-positive-risky identification problem). ~30% (≈17 s across the four
  datasets: 220450 8.6 s, 200132 3.2 s, 203924 3.2 s, 215431 2.2 s) is still
  oracle-recoverable — that is the remaining tracker-side headroom.
- 200132's low fix% (57% dev1) is NOT mostly tracker failure: both devices stop being
  fixed at +12.0 s of the 23.2 s session (identical in every build incl. baseline),
  and the camera data there holds ~2.1 blobs/frame vs 10.3 before — the controllers
  are effectively invisible for the tail (set down / out of view). The oracle cannot
  score it (no fix after the last one to bound an event).
- Consequence for the plan: after the remaining ~30% recoverable time is attacked
  (next), the path to 95% runs through the LED-sync/edge-of-view work (Fix 2c) and
  the invisible-time mechanisms — not through more search enumeration.

Reproduction: `CT_TRACE=cur-$D.txt ct_replay ...` (stdout to a DIFFERENT file — the
trace writer and stdout collide otherwise), then `oracle2.py` + the category script
above.

---

## Fix 2c/2d — the searches' upright gate computed the wrong quantity (2026-12-17)

### Failure mechanism (confirmed by measurement)

The nogate A/B (`T_CONSTELLATION_GRAVITY_GATE_DEG=0`, all up-checks off) recovered
773 fixes at 97.3% blob-verified with 0 jumps — a large, real lever — but disabling
the gate entirely removes the upside-down/ring-step false-positive protection, so it
is not shippable. The question was why the gate rejected true poses.

Three up-checks exist: the multi-camera search's (t_constellation_tracker.cpp), the
single-camera search's (correspondence_search.c, both the slow deep search and the
fast prior-seeded search call sites), and the acceptance gate `passesImuChecks`. The
two search-side ones computed a camera-frame form — MCS: `dot(R @ imu_up,
up_in_camera)`, single-cam: `dot(R^T @ up_in_camera, imu_up)` — that applies the
OpenCV/OpenXR axis flip F = diag(1,−1,−1) inconsistently; `passesImuChecks` computes
the correct device-frame quantity. The two were derived to be the same dot product
and are not.

Dissection 1 (220450 dev0, ts 33774098015486, probe instrumentation): both builds
generate identical 121 probe solutions; 19 are within 3 cm of the fix pose; the
current build kills 13 at the upright gate, nogate passes 12 and fixes 0.4 cm from
the oracle. The fix-pose solution (7.3° from the prior) dies at upright with updot
+0.26 under the old formula while `passesImuChecks` takes the same pose at 7.5°.
Numerically: the corrected form `−(R^T @ up_in_camera) · (F @ imu_up)` gives +0.9913
for the true pose — exactly the acceptance gate's value — and −0.8322 for a 180°
flip (still rejected, margin 0.342).

Dissection 2 (200132 dev1, ts 26374142147013): fix2c (MCS gate fixed) captured 0 of
nogate's 226 fixes there. The nogate fix is produced by the slow single-cam deep
search (its logged camera-space solve composes to the fix's world position exactly;
MCS refine turns the same pose down at 42.7° > the 20° few-LED limit in *both*
builds, and the joint estimator is not the source — `T_CONSTELLATION_JOINT=0` nogate
replay is byte-identical). The single-cam search's IMU-up check carried the same
broken form: at that exposure the true pose scores 67.8° under it (barely under the
70° gate; candidate-stage poses die above it, so the search returns nothing), and
47.9° under the corrected form — again exactly `passesImuChecks`.

### Change

- Fix 2c: the MCS upright gate becomes the acceptance-equivalent device-frame form,
  expanded to scalars: `updot = −(tx·u.x − ty·u.y − tz·u.z)` with `(tx,ty,tz) = R^T @
  up_in_camera[anchor]`, `u = imu_up_in_device` (t_constellation_tracker.cpp).
- Fix 2d: the same scalar form in correspondence_search.c's IMU-up check (covers the
  slow deep search and the fast prior-seeded search; both call sites pass the same
  `up_in_camera`/`imu_up_in_device` the MCS gate uses).

### Proof

fix2d (= both fixes) vs cur, four datasets (frame% = report metric, gaps >0.1 s):

| dataset | dev | cur % | fix2d % | nogate % | new | lost | net |
|---|---|---|---|---|---|---|---|
| 200132 | 0 | 100 | 100 | 100 | 0 | 0 | +0 |
| 200132 | 1 | 57 | **91** | 91 | 226 | 0 | +226 |
| 203924 | 0 | 97 | 97 | 97 | 69 | 0 | +69 |
| 203924 | 1 | 92 | 94 | 94 | 61 | 0 | +61 |
| 215431 | 0 | 83 | 83 | 83 | 9 | 5 | +4 |
| 215431 | 1 | 82 | 84 | 84 | 44 | 2 | +42 |
| 220450 | 0 | 78 | **86** | 86 | 183 | 9 | +174 |
| 220450 | 1 | 77 | **81** | 81 | 81 | 14 | +67 |

- **Net +643 (673 new / 30 lost). fix2d's frame% equals the nogate upper bound on
  every device** — the whole up-gate lever is captured with the gate still on.
- fix2c alone (MCS only): net +346 vs cur; the 200132 dev1 gap (0/226 captured) is
  what dissection 2 resolved into fix2d.
- Blob landing: 652/673 (96.9%) verified; all 21 suspects sit on the trajectory
  (1.9–3.8 cm from neighbouring fixes) — partial views (matched = expected over the
  observed subset) or occlusion, the same benign pattern as Fix 2a/2b.
- The 30 lost fixes are marginal shuffles near the trajectory (median 1.1–5.0 cm to
  the nearest surviving fix), as in Fix 2a/2b.
- Jumps: none new — 215431 dev1's single 0.10 m jump is present in cur, fix2c,
  fix2d and nogate alike.
- False-positive protection unchanged: the corrected form still rejects a 180° flip
  (−0.83 vs the 0.342 threshold), and because the search gates now compute exactly
  the acceptance criterion, nothing that passes a search can be rejected at
  acceptance — the two-stage consistency the design always intended.
- ctest: 68/71 — the same three pre-existing failures (tests_ovrn_camera,
  tests_psvr2_hand_interaction, tests_joint_estimator), no new ones.

### Trade-offs

- The search gate is now *wider in practice* than the old broken form for true poses
  (the old form measured true poses at up to ~75° when they were 7.5° by the correct
  criterion) — that is the point; the protection that matters (upside-down/mirror
  steps, 50–70° off with a consistent wrong up) is computed by the same criterion as
  before, correctly.
- IMU tilt drift still enters through `imu_up_in_device`: with the fusion's 13–47°
  documented drift, a true pose can be >70° from the *drifted* up and die. Fix 2a's
  70° (not 35°) is what keeps that rare; the drift-resistant up reference (prior-up)
  remains an open idea, unneeded to capture the nogate lever.

### Reproduction

```
# A/B: fix2c-* (MCS gate fixed) and fix2d-* (both gates fixed) vs cur-* and nogate-*
python3 compare_tags.py cur fix2d
python3 compare_tags.py fix2c fix2d
# blob landing of new fixes: verify_new_fixes.py tr-$D.txt cur-$D.csv.fixes fix2d-$D.csv.fixes
# mechanism: CT_MCS_PROBE probe file + CONSTELLATION_TRACKER_LOG=debug runs; the two
# dissected exposures are ts 33774098015486 (220450 dev0) and 26374142147013 (200132 dev1).
# NOTE: the probe instrumentation was removed before the commit (d2d434ea4) after the
# diagnosis; re-adding it is required to re-run these dissections.
# convention checks: the corrected scalar form reproduces passesImuChecks to 1e-4 on
# both dissected poses and rejects the 180-deg flip in both
```

---

## Phase 2 status after Fix 2c/2d — the tracker-side ceiling is reached (2026-12-17)

Re-oracle on the fix2d build's own traces (fresh CT_TRACE, deterministic — two runs
byte-identical; oracle2 pickles in fix2d-oracle/), same criteria as the Phase 2
status above, old-vs-new computed with one consistent script (categorize_fix2d.py;
the original Phase 2 heredoc's exact criterion could not be reconstructed — its
1–3/none and 4–5 columns reproduce exactly, its right-pose column does not — so the
old build is re-measured here under the new criteria rather than quoted):

| criterion | old (cur build) recoverable | new (fix2d) recoverable | remaining loss |
|---|---|---|---|
| blob-fit (≥4 matched, ≥60% expected) | 19.5 s of 58.4 s | **8.8 s of 48.2 s** | 39.4 s |
| near-truth (oracle pose within 0.15 m of the gyro chord) | 12.1 s | **7.6 s** | — |

Per dataset (blob-fit recoverable): 200132 **0.0 s** (was 2.9 — exhausted; the
remaining 0.9 s is 100% "1–3 spots/none", the invisible tail), 203924 1.5 s (was
4.1), 215431 2.9 s (was 3.6), 220450 4.4 s (was 8.9).

**The ceiling arithmetic.** Total device session window across the eight device
sessions: 315 s. Remaining loss 48.2 s (15.3%); of that, only 8.8 s is
oracle-recoverable at all — so even recovering every last one adds ≤ +2.8 pp, to a
ceiling of **~92.3%** against the current 89.5% mean (100/91, 97/94, 83/84, 86/81).
The other ~39 s (60–80% of each device's remaining loss) is "1–3 spots / none" and
"spots, no pose fits": LED-sync darkness, occlusion, edge-of-view (the 74–86°
visibility cliff, baseline-results.md §3), and the invisible session tails —
capture-side mechanisms, not search/acceptance.

Consequences:

- The tracker-side search/acceptance work is done for these datasets' ceiling:
  fix2d equals the nogate bound everywhere, and the residual recoverable pool
  (8.8 s, concentrated in 220450's 4.4 s and 215431's 2.9 s) is bounded at +2.8 pp.
  The queued gate-margin fixes (facing grazing, range depth, pre-check starvation)
  can only take a fraction of that 8.8 s — worth doing only as leftover, each
  A/B-proven.
- **≥95% on these sessions is not reachable through the tracker.** It runs through
  Fix 2e (LED-sync "dark in plain view" — whydark's dominant bucket, expected ≥8 got
  4+ at 0.15–0.3 m; edge-of-view; near-field acceptance), which needs driver-side
  LED-sync work and the hardware.
- Sam's Dec 15–17 failure sessions remain unrecorded; if their mechanism differs
  (e.g. more spots-but-no-pose-fits), the identification problem becomes the target
  instead — a RECORD_DATASET capture on his machine decides.

Reproduction: `CT_TRACE=fix2dtr-$D.txt ct_replay ...` (stdout to a different file),
`python3 fix2d-oracle/oracle2.py fix2d-oracle $LOGS $D`, then
`python3 categorize_fix2d.py fix2d-oracle`.

---

## Fix 3 (velocity half) — bound the predicted velocity at its source (2026-12-17)

### Failure mechanism (confirmed by measurement)

Sam's Dec 15–17 loss telemetry (`loss_describe_motion`, t_constellation_tracker.cpp,
CT_INFO "moving %.2f m/s") reports the predicted velocity at loss onset with a median of
0.32 m/s but a maximum of **385 m/s** — after a 135 s loss (baseline-results.md §4;
pre-loss median speed 1.4 m/s). A handheld controller physically cannot reach that: it is
unclamped dead-reckoning divergence, not motion.

The predicted relation has two sources and neither was bounded on the way out: the joint
estimator (when it leads, `joint_relation` reads the estimator's `pose_at` velocity
directly) and the fusion (`getKeyframeTrackedPose` / `getTrackedPose`). Over a long loss
the fusion double-integrates the accelerometer bias and its velocity runs away. The only
existing bound — `kMaxSeedVelocityMetersPerSecond = 10` — guards *seeding new solves*, not
the velocity that is predicted and reported. The divergent velocity then flowed into the
search prior, the loss diagnostics, the blob-recovery velocity gate (>5 m/s) and the
driver's display path. Position divergence itself is rare and is caught by the driver's
20 cm divergence override (16 occurrences in the Dec 15–17 logs), so the unbounded defect
is the speed.

### Change

- t_constellation_tracker.cpp: `kMaxReportedVelocityMetersPerSecond = 10.0` (the same
  physical bound the seed bound uses — "a tracked controller tops out a long way under
  this even when thrown") and `clampReportedVelocity()`: magnitude-scale to the bound,
  keep the direction, output-only (optimizer/estimator state untouched).
- Wired at the two consumption points where the predicted relation is taken, so **both**
  sources are covered:
  - `Camera::processSampleFast` — the prior + loss diagnostics + blob-recovery gate
    (after the joint/fusion choice).
  - `ConstellationTracker::getTrackedPose` — the driver's display path (after the
    joint/fusion choice).
- Placement note: the first attempt clamped inside `sensor_fusion.cpp`, but that path is
  bypassed whenever the joint estimator leads (`joint_leads`), so the clamp never fired on
  the live path. Moving it to the consumption points covers the joint and fusion sources
  alike.

### Proof

- **Engages / wiring.** With the bound temporarily dropped to 1.0 m/s and a stderr probe
  added, it fired **10,055×** on normal motion on the live (joint) path, capping the
  observed maximum 4.2 m/s down to the bound — the clamp is on the live path and scales
  correctly. Bound restored to 10.0 and the probe removed before the final build (verified:
  0 probe lines in the final output).
- **No regression.** At the real 10.0 bound, replay A/B on all four Dec 13 datasets gave
  **byte-identical** fixes to the committed state (`clean-*`). The Dec 13 predicted
  velocities never exceed ~4.2 m/s, so the clamp never engages on real data — it is a pure
  safety net. (The 385 m/s regime needs a ~135 s loss, which the 40 s Dec 13 recordings do
  not reach; the mechanism is proven by the lowered-bound test, and the real 10 m/s bound
  sits far below the observed 385 m/s defect.)
- **ctest.** Same pre-existing failures (tests_psvr2_hand_interaction,
  tests_joint_estimator); tests_ovrn_camera is flaky (passed in the full suite, failed on a
  standalone re-run — a known env-dependent test, unrelated to the constellation tracker).
  No new failures.

### Trade-offs

- This is a symptom-level safety net, not a cure. It bounds the impossible speed but does
  not fix the underlying bias-driven **position** drift (the driver's divergence guard +
  hold model still own that), and it does not fix the re-acquisition **snap** (the other
  half of Fix 3, a separate position-level defect — still open).
- It does not improve the tracking numbers on these datasets (byte-identical fixes); its
  value is that a 385 m/s garbage speed no longer reaches the prior/telemetry/display and
  wild prediction extrapolation during long loss is stopped.
- The 10 m/s bound is generous (real motion observed ≤ ~4.2 m/s), so it never clips a
  legitimate motion.

### Reproduction

- Build: `ninja -C monado/build constellation && MONADO_SRC=$PWD/monado
  MONADO_BUILD_DIR=$PWD/monado/build ctreplay/build.sh`.
- A/B: per dataset `./ct_replay $L/dataset-$D $L/sense-$D-{L,R}.csv vfinal-$D.csv`, then
  `diff vfinal-$D.csv.fixes clean-$D.csv.fixes` (all identical).
- Engagement probe: set `kMaxReportedVelocityMetersPerSecond = 1.0` + a temporary fprintf
  in `clampReportedVelocity`, rebuild, replay, `grep "VCLAMP engaged"`.

---

## Pending

- Re-measurement done (see §Phase 2 status after Fix 2c/2d): tracker-side ceiling
  ~92.3% on these datasets; ≥95% requires Fix 2e (capture-side).
- Optional leftovers (bounded by the 8.8 s recoverable pool, each A/B-proven):
  facing grazing margin (dot ≤ 0 vs can_be's 25° margin at formation), the range
  CLOSEST_ACCEPTABLE_POSE_M = 0.05 depth gate at grazing angles (pose_metrics.h:29),
  pre-check starvation (single-camera-visibility cases), far-few-light 0.5 m
  around-last-seen sphere gating out moving controllers.
- Fix 2e (the ≥95% path): LED-sync "dark in plain view" mechanism; edge-of-view
  (74–86°); near-field (0.15–0.3 m) acceptance. Edge-of-view evidence so far: on
  215431's sliver-triple exposures the true LED triples sit at 7.6° median triangle
  angle (63% <10°) — the ring viewed edge-on; standalone LambdaTwist P3P still
  recovers poses 2.6–4.4° from truth on them (2 solutions instead of 4 — degenerate),
  and the facing check passes on all 10 tested, so the gap is in candidate
  generation, not the solver. LED-sync needs driver-side work + hardware.
- Multi-camera search structural gaps still open: ~27% anchor cap (cameras with 13–20
  free blobs skipped, kMultiCameraSearchMaxBlobs=12); ~5% true 2+2 splits (no camera
  with ≥3 LEDs). The far-few-light path's 0.5 m around-last-seen sphere also gates out
  moving controllers (leaves it in 0.36 s at Sam's median 1.4 m/s).
- Fix 3 (Phase 4): velocity guard DONE (source clamp at the tracker's consumption points,
  proven + documented in §Fix 3 velocity half); recovery snap (16 cm median / 92 cm p90)
  OPEN — needs a measurement harness (`.solves` fusion-state dumps + predict_bench
  re-pointed at the Dec 13 datasets) before any hold-model change.
- tests_joint_estimator false-positive guard (pre-existing failure) — re-check after
  the gate change.
- TEMP instrumentation: removed before the commit (d2d434ea4) and verified passive —
  fixes byte-identical on all four datasets. Re-running the probe-based dissections
  (MCS PROBE etc.) requires re-adding it; the analysis scripts in
  /tmp/opencode/replay-baseline/ (analyze_probe*.py) still work on the saved logs.
---

## Dec 18 live audit & the non-capture-side gaps (2026-12-18)

Sam's latest run (Dec 18) on our pushed build `8a7e7658e`: Gorilla Tag, three sessions.
Latest session (14:26–14:59, 33 min): overall left 88.9% / right 89.8% tracking; steady
state (from 14:29) left 92.6% / right 93.9%. The joint model is live for him (the head-rig
calibration is saved and settled — `constellation_head_rig_6fa1158ea69ae697.txt` loaded,
`applyHeadRig` correcting all four cameras) and finds the controllers ~93–94% of exposures.
So his ~20 cm median snap is the model-on residual, and the Dec 13 replays (model off, head-rig
calib never completes in 23–78 s) are NOT his baseline.

### The gap audit (from the Dec 18 logs)

Ranked by cost to tracking %:

1. **LED visibility** — "fewer than 2 LEDs matched" is 68.2% of 55,253 turn-down exposures.
   Capture-side (Fix 2e). The dominant lever.
2. **Near-field blob rejection** — 817,871 oversized blobs left out vs 24,769 kept. → Not a gap (below).
3. **IMU starvation** — 4–17% of time in >5 ms gaps (worst session 134812: 16–17%, peak 60%),
   longest 59 ms. Bluetooth-transport level. → Not a safe software fix (below).
4. **Simultaneous USB disconnect + reconnect thrash** — 2 events/day (both controllers at once,
   `read thread stopped: -1`), ~1 min of 30–102 s holds with 40–87° snaps after each. → Expected (below).
5. **Camera sample drops** — 530/day ("Tracker is likely running slow"). → Performance (below).
6. **Keyframe overflow** — 8/day ("Keyframe ... is full ... should never happen"). → Fixed (below).

### Gap 6 — keyframe "is full" / re-delivery (dedup ATTEMPTED, then REVERTED)

**What was observed.** `SensorFusion::processCameraSampleLocked` groups a camera sample into a
keyframe by `mosaic_index` + a 1 ms tolerance, and `writeSampleToKeyframe` has a one-slot-per-camera
array whose "keyframe is full" guard fired 8×/day in the Dec 18 live logs ("should never happen").
The first reading was that a *re-delivered* sample (same camera, same exposure) was being written
twice, so a per-camera dedup was added (commit `a65f3fff0`): drop a sample whose `camera_idx` had
already contributed to the matched keyframe.

**Why that was wrong — disproved by the 2026-12-18 15:38 recording.** A ~1 min fast-motion capture
(`dataset-20261218-153816`, the first with near-field content: 716 blobs >48 px) made the dedup fire
35×. Instrumenting the drop to compare the incoming observation's seed pose with the one already in
the keyframe showed **all 35 were `same_pose=0` — distinct observations, not duplicates**: they
differed by 0.11–36 cm in position and up to a fully opposite orientation (quat dot −0.87). The same
camera sample is solved by more than one path (the per-camera solve in `Camera::handleStepComplete`
and the multi-camera solve at t_constellation_tracker.cpp:3822), each producing a *different* pose
for the same camera+keyframe. The keyframe's one-slot-per-camera design cannot hold them all; that,
not a re-delivery, is the real "keyframe is full" mechanism.

**Measured cost of the dedup** (ct_replay, deterministic, on the 15:38 recording; pre-dedup `8a7e7658e`
vs dedup `a65f3fff0`): device 0 unchanged (87%, 6211→6212 fixes), device 1 **worse** — 47% → 44%
(2756 → 2542 fixes) with bad fixes rising 14 → 17 and jumps 1 → 2. Dropping the second observation
discards real data and hurt. (On the calmer Dec 13 datasets the same dedup read neutral-to-+1 pp —
200132 dev1 91→92 — i.e. its sign is data-dependent, which is itself the tell that it was dropping
arbitrary members of a multi-solve set rather than true duplicates.)

**Action: reverted** (the dedup block and the `..._DUPLICATE_CAMERA` enum are removed; the tree is
back to `8a7e7658e` behaviour). The release build already handles the overflow safely (warn + drop),
so reverting reintroduces no corruption.

**The real Gap 6 fix is a follow-up, not a fusion-side dedup.** The correct change is at the source:
push only the *best* pose per camera per sample (or let the keyframe keep the best observation when
a second, different one arrives), so the multi-solve set is resolved deliberately instead of
first-wins/overflow-drop. That needs a quality metric and care with the trace/solve bookkeeping —
out of scope for a "safe" change, and left open.

### Negative results — gaps that are NOT fixable software issues

These were investigated and deliberately left alone; recording them so the effort isn't repeated.

- **Blob-size threshold (gap 2) — not a gap; tuned and proven.** The 48 px limit
  (`T_CONSTELLATION_MAX_BLOB_PX`) and the 160 px near-field exception (`CT_NEAR_MAX_BLOB_PX` within
  0.15 m) exist to exclude sun patches (98–240 px) while keeping LED blobs (≤30 px p99): the limit
  drops 15% of non-LED blobs but 0.05% of LED ones, and lifted the sunny replay's right-controller
  fixes 73% → 78% at −16% tracker time. The Dec 13 datasets contain **zero** blobs above 48 px (max
  is exactly 48), so a threshold sweep is a no-op on them; the 817 K Dec 18 drops are sun patches and
  out-of-focus close LEDs (at 6 cm only 20% of LEDs resolve — a physical focus limit). Raising the
  threshold would admit sun patches. No change. (Validating any near-field change needs a new
  Gorilla-Tag `RECORD_DATASET` capture — the Dec 13 datasets have no near-field content.)
- **IMU gaps (gap 3) — Bluetooth-transport level.** Gaps are measured on the controller's own tick
  clock; the read thread already drains 16 reports per pass with ≤1 ms sleeps and the PC polling rate
  is set (133 Hz). Fusion and hold integrate the IMU by timestamp, so gaps cost dead-reckoning
  accuracy between camera fixes, not tracking directly. Raising the polling rate risks the Bluetooth
  bandwidth that already causes "write backups / adapter resets" under load, and cannot be tested in
  simulation. No safe software fix.
- **Reconnect thrash (gap 4b) — expected behaviour.** Both controllers dropping at once is a USB/hub
  event; the 40–87° snaps after reconnect are consistent with the controllers being physically moved
  during the outage (unpredictable — there is no IMU while disconnected). Fusion/hold/calibration
  survive reconnect; LED sync restarts by design (its timing is re-learned). Not a software gap we can
  fix or prove without hardware reconnect tests.
- **Camera sample drops (gap 5) — performance, not simulatable.** 530/day; `ct_replay` runs
  single-threaded, so the fast/slow-thread drop paths never execute in replay. Deepening the one-sample
  queues adds latency without fixing throughput (the tracker is occasionally over budget: per-frame
  p99 3.8 ms, max 8.7 ms vs the 8.3 ms budget at 120 Hz). The real fix is a faster tracker — a
  performance project, not a safe log/sim-provable change.

### Conclusion

No non-capture-side gap turned out to be a safe, provable software fix. The keyframe dedup (gap 6)
was landed on the Dec 13 datasets and then **reverted** once the 2026-12-18 fast-motion recording
proved its premise false (the "re-deliveries" are distinct multi-solve observations, and dropping
them hurt). The rest are tuned-correct (blob threshold), transport-level (IMU gaps), expected
(reconnect), or performance-bound (sample drops). This is the value of the proof rule: the dedup
looked justified on calm data and on code reading alone, and only real fast-motion data with a pose
comparison showed it was wrong.

The 93 → 95% tracking gap in dynamic play is dominated by capture-side LED visibility (Fix 2e).
The 2026-12-18 15:38 recording is the first dataset with near-field content (716 blobs >48 px) and
is the baseline to analyse it against — but Fix 2e still needs driver-side work and hardware to
validate. Open follow-ups, both needing care the "safe fix" scope excludes: resolve the multi-solve
set at the source (the real gap 6), and analyse the 15:38 recording's losses (whydark/near/rim/blur)
to aim Fix 2e.

---

## Corrections (2026-12-18): metric discipline & the validation protocol

Two process failures surfaced while analysing the 2026-12-18 15:38 fast-motion recording
(`dataset-20261218-153816`, the first capture with near-field content). Both are fixed here
so they do not recur.

### Correction 1 — the metric I mislabelled

I quoted the replay's "device 1 fixes in 47% of frame times" as the user's tracking rate.
That number is the **raw optical tracker's** fix rate with the **joint model OFF** — and a
replay runs the model off by default (head-rig calibration never completes in a short
replay). The model + fusion bridge the optical gaps, so the real number is far higher.

Measured on the same recording, model-on (`T_CONSTELLATION_JOINT=2`) vs model-off vs live:

| | left | right |
|---|---|---|
| model-OFF optical fix rate (what I wrongly quoted) | 87% | **47%** |
| model-ON replay fix rate (the right replay baseline) | 93% | **86%** |
| live tracked-time (session logs, the ground truth) | 97.7% | **93.5%** |

The model-on replay also cut device 1's bad fixes 14 → 0 and jumps → 0. So the model was
doing heavy lifting and the model-off number understated reality by ~39 pp on that hand.

**Rule adopted:** a tracking-quality baseline is either (a) a **model-on** replay
(`T_CONSTELLATION_JOINT=2`) or (b) the **live logs** (tracked-time). A model-off optical
fix rate is a camera-only diagnostic, never "the tracking rate". The three numbers above
are different metrics and are labelled as such from here on.

Corrected **model-on** baselines (the reference frame for all future A/B):

| dataset | dev0 / dev1 fix% | bad fixes >35° | jumps |
|---------|------------------|----------------|-------|
| calm 200132 | 99 / 99 | 0 / 0 | 0 / 0 |
| calm 203924 | 97 / 95 | 52 / 0 | 0 / 0 |
| calm 215431 | 88 / 88 | 0 / 0 | 0 / 1 |
| calm 220450 | 92 / 87 | 0 / 0 | 0 / 0 |
| **dynamic 153816** | 93 / 86 | 0 / 0 | 0 / 0 |

(The calm mean is 93.1%, not the 89.5% I had been quoting from model-off runs. calm-203924
dev0's 52 bad fixes are pre-existing and separate — noted, not addressed here.)

### Correction 2 — the validation protocol (the dedup lesson)

The keyframe dedup was called "proven" on the calm Dec 13 set plus code reading, and
shipped; the Dec 18 fast-motion recording disproved it. Calm data cannot exercise a
fast-motion / corruption path, so it could never prove that change safe.

**Rule adopted:** the Dec 18 recording is the standing **dynamic** test case (copied into
`psvr2-test/logs/` beside the calm Dec 13 set). A tracker behaviour change is "proven"
only if, **model-on**, on **both** the calm set and the dynamic set: fix% does not drop,
bad fixes (>35° from IMU up) do not rise, and jumps do not rise. Calm-only validation is
recorded as *suspicion*, not *proof*. A fix-rate gain accompanied by more bad fixes or
jumps is not a gain.

Runnable suite: `psvr2-test/ctreplay/validate-tracking.sh` — runs model-on replay over all
five datasets and prints fix%/bad/jumps; run it before and after a change and diff the two
output dirs. (It lives in the `psvr2-test` work folder with the datasets and the other
losscheck tooling; the protocol above is the durable part.)

### Negative result (2026-12-18): the 52 ">35° bad fixes" on calm-203924 dev0

Investigated the one pre-existing anomaly in the corrected model-on baselines (calm-203924
dev0 showed 52 of 4403 fixes >35° from the IMU up). Finding: **not a bug — a loss-recovery
artifact at the gravity-gate boundary. No change warranted.**

What the data shows:
- All 52 sit in a single 1.7 s window that is a loss-recovery episode: dev0 was 75% lost in
  the 5 s before the window (fixed 1/4 frames), then re-acquired inside it (51/51).
- Orientation-only: 35–45° tilts at low rotation (median gyro 24°/s), with the position
  perfectly smooth — no wrong-branch jump. Inside the window the recorded IMU-up vector sits
  ~56° from its post-recovery value while the fix's own up stays within ~16°: the optical
  solve and the IMU reference disagree while the device comes back into view.
- The lever is the gravity gate (Fix 2a widened it 35°→70°). A/B, model-on, both sets:

  | | calm-203924 dev0 | dynamic-153816 |
  |---|---|---|
  | gate 70° (shipped) | 52 bad · 97% · first-fix 0.05 s · 0 jumps | 0 bad · 93/86% · 0 jumps |
  | gate 35° (old) | 0 bad · 97% · first-fix 1.87 s · 0 jumps | 0 bad · 93/86% · 0 jumps |

  Tightening to 35° erases the 52 flags at zero fix-rate and zero jump cost on BOTH sets
  (the joint model absorbs them either way), so they are not load-bearing and not corrupting
  anything.

- Full gate sweep on calm-203924 (model-on), dev0:

  | gate | bad | fix% | first-fix | gaps | jumps |
  |---|---|---|---|---|---|
  | 35 / 38 | 0 | 97% | 1.87 s | 4.0 s | 0 |
  | 40 | 23 | 97% | 1.33 s | 4.0 s | 0 |
  | 41 / 42 / 44 / 46 / 50 / 70 | 52 | 97% | 0.05 s | 4.8 s | 0 |

  The transition is a cliff between 40 and 41: below it the tracker takes a slow path (few
  flags, late first fix); at 41+ the fast path (52 flags, 0.05 s first fix). gate=41 is
  therefore identical to 70 — it is not a middle ground. gate=38 is byte-identical to 70 on
  the dynamic set and on calm-200132/215431/220450; the gate only changes behavior on
  calm-203924.

- The first-fix up-error dump shows what the two regimes actually do:

  | gate | first fix | up_err at first fix | gyro then |
  |---|---|---|---|
  | 70 | 0.05 s | 40.8° | 272°/s (mid-spin) |
  | 38 | 1.87 s | 30.3° | 3.5°/s (waited for still) |

  gate=70 re-acquires instantly, in the middle of a 272°/s spin; gate=38 refuses until the
  controller has been still ~1.9 s. The 52 flagged poses are precisely the ones accepted
  during fast motion/recovery, where the optical solve and IMU transiently disagree (up-err
  rides 40–44° through the spin, decaying to 26–30° once still).

- This is NOT the recovery snap: the snaps are on the dynamic set, which is 0-bad model-on.
  These 52 are a calm-set episode with no user-visible effect (smooth position, no jumps,
  fusion bridges it).

Conclusion: **the 52 ">35° bad fixes" and fast controller recovery are the same thing.** They
are the poses the tracker accepts mid-motion to re-acquire quickly; a tight gate deletes them
only by waiting for stillness, which is exactly the recovery latency we need to avoid. There
is no single threshold that removes the flags without breaking fast recovery. Kept gate at 70°.
The ">35° from IMU up" diagnostic should be read with the caveat that it flags the
fast-recovery poses by design (the IMU-up reference is least trustworthy mid-spin), so a
nonzero count there is expected, not a regression signal.

### Fix 2e first look with real near-field data (2026-12-18, dataset-20261218-153816)

The Dec 18 15:38 recording is the first capture with near-field content (Dec 13 maxed at
exactly 48 px, so the near-field blob path was never exercised). Two results:

**1. The blob-size filter / near-field cap is NOT a gap — confirmed with real near-field data.**
- Dec 18 blob sizes: matched-LED blobs >48 px number 474 (dev0 290, dev1 184), all ≤120 px —
  inside the 160 px `CT_NEAR_MAX_BLOB_PX` cap. The single largest blobs (154 px) are UNMATCHED
  (noise/sun), correctly dropped. Zero blobs exceed 160 px.
- A/B `T_CONSTELLATION_MAX_BLOB_PX=0` (filter off) vs default, model-on: **byte-identical**
  (dev0 93%, dev1 86%, 0 bad, 0 jumps, same gaps, same first-fix). The filter loses nothing
  here and the dropped noise costs nothing. Near-detection (`camera_has_device_near`, 0.15 m)
  keeps the big LED blobs correctly.

**2. A real near-field loss exists, downstream of the blob filter — a Fix 2e lead.**
- dev1 (RIGHT) is tracked in only 75% of its near-field (big-LED-blob) moments vs 97% of its
  all-visible moments — a 22-pt near-field-specific drop. dev0's near-field is fine (96% vs 99%).
- The untracked near-field moments are the **closest** (median max-blob 96 px vs 58 px when
  tracked; p90 118 vs 82) and the **slowest** (gyro median 1.46 / max 2.84 vs tracked up to
  14.3; dev1's overall motion median 5.49). So it is NOT fast motion — it is close + steady.
- ~3 short episodes over 7.1 s in the 57 s capture.
- Since the blob filter keeps these blobs (result 1), the failure is in **close-range pose
  solve/acceptance**, not blob rejection. That is Fix 2e's "near-field (0.15–0.3 m) acceptance"
  target, with the first concrete evidence of it.
- Candidate mechanisms, not yet disambiguated: the `CLOSEST_ACCEPTABLE_POSE_M = 0.05` depth
  gate (compile-time, pose_metrics.h:29, rejects poses <5 cm at ransac/correspondence/accept),
  LED saturation at close range (bad centroids), and/or LEDs merging into big blobs.
- Possible tie-in: dev1 is the right hand — the recovery-snap hand. A close-range loss that
  recovers IS a recovery snap, so this may feed the felt snap (hypothesis, unproven).

Caveats: one 57 s probe (not gameplay), dev1-specific, ~3 episodes — enough to point at the
mechanism, not enough to tune a fix. No code change made; gate left at 70°, blob filter
unchanged. Next step is a decision: A/B the depth gate (needs a rebuild) vs wait for a
representative gameplay recording with real near-field volume.

### Fix 2e resolved: blob-size handling is inert; the loss is the one-LED collapse (2026-12-18)

The blob-size question from the first look is settled by measurement, and the answer redirects
the fix.

**Blob-size handling is not the lever — three independent nulls.**
- The matching gate that refuses a blob wider than 4× the LED's projected radius
  (`find_best_matching_led`, pose_metrics.c; `multi_camera_match`, t_constellation_tracker.cpp)
  was made tunable (`T_CONSTELLATION_BLOB_SIZE_GATE`) and swept 4 / 6 / 8 / off on the Dec 18
  dynamic set, model-on: **md5-identical fix state** at every value (dev1 unchanged at 86%). With
  the gate off, `T_CONSTELLATION_MAX_BLOB_PX=0` (keep every blob) was already byte-identical
  (above). Every pixel-size check in the tracker is one of those two; the lost-search paths
  (single-camera P3P, multi-camera, two-light) select free blobs by count and proximity, never by
  size. The knob was reverted — nothing to fix here, and nothing that could regress far range.
- The big close-range blobs (120–154 px, brightness 0.64–0.69 against 0.30 typical — saturated)
  are real but **unmatched** (`dev=255`): the matcher never had a usable pose to place them on.

**The mechanism is the visible-LED collapse, not blob rejection.** Joining the replay's per-frame
fix state to the dataset (3262/3262 frames aligned), dev1-lost frames are overwhelmingly ones
where no dev1 blob is matched from any camera; the earlier timeline (count 18→1, lone blob
58–118 px) is the same story. At close range the controller's visible LED count collapses to ~1,
and one blob cannot solve a pose (P3P needs ≥3, a full solve ≥4–5). The joint estimator refuses
it (`best.m.size() < 2`, `find()`), so the one bearing is thrown away and the prediction coasts
uncorrected.

### Degraded optical tracking: one LED as a bearing, not a constellation (2026-12-18)

The fix follows the design — do not make one LED a fake constellation; make it a valid partial
measurement that maintains the estimate. The joint estimator is already most of it: a 16-D EKF
(position, velocity, rotation, gyro/accel bias, camera-clock shift) carried by the IMU every
exposure and corrected by the LEDs. Its measurement update is **already bearing-only** — each
matched LED contributes a residual `B·(ray_blob − u)` on the 2-D basis perpendicular to the line
of sight `u`, so one LED constrains position across the ray and leaves range to the prior, and
the EKF covariance then inflates exactly the dimension the LED cannot constrain. What was missing
is that `find()` refuses fewer than two matches.

`T_CONSTELLATION_DEGRADED` (default off) adds, at the refusal: when **exactly one** LED is
measured (`best.m.size() == 1`) and the carried prediction is fresh (`since < 0.5 s`), tie the
blob to the LED the prediction projects onto it (facing the camera, within 0.05 rad — as
`on_led_of()` errs), and apply that LED's across-the-ray correction with **no hypothesis offset**
(the state is nudged toward the ray; range, velocity and rotation stay at the prediction). It
claims **no full fix** (`find()` still returns false, `seen_ns` unmoved), so the loss is not
masked; the corrected pose is reported as `Result.degraded`. The calibrated accept/refuse margins
(`kNeedBase`, `kMarginSeen`…), the `kGiveUpS` cutoff, the 2-LED floor for full poses and the hold
model are untouched — a separate soft path, not a relaxation.

**Simulated, since replay cannot show it.** Model-on replay reproduces neither the live snaps nor
a degraded fix (it claims none), so the mechanism is proven on a ground-truth simulation
(`tests_joint_estimator.cpp`): track with all LEDs on exact IMU, then collapse to one visible LED
for 0.4 s under a fresh accelerometer bias the estimator has not yet learned. Over that window —
- the one-LED bearing cut the coast's mean position error **2.08 cm → 0.21 cm** (~10×), firing on
  **24/24** exposures;
- it claimed **0** full fixes and left rotation to the IMU (worst **1.7°**);
- with the prediction stale (>0.5 s) it corrects **nothing** — the freshness gate holds.

**No regression, both sets, model-on** (the binding protocol):
- Dynamic (Dec 18): dev1 **86% → 87%** fixes, 0 bad, 0 jumps — the corrected state lets the next
  full solves land slightly better.
- Calm (Dec 13 ×4): fix%, bad fixes and jumps **identical** off vs on (degraded is inert without a
  near-field collapse).
- Degraded off is **md5-identical** to baseline; the two new ctest cases pass. The pre-existing
  `:176` "other device" failure is unchanged and unrelated — the branch is gated off there.

Caveats: the ~10× is a simulated collapse with a clean single LED, not gameplay; the felt recovery
snap is still unproven (replay shows 0 jumps) and needs the hardware run. The proven benefit is a
tighter, honest prediction through the one-LED window — whether that removes the snap is for a
PSVR2 attach to decide. Priorities still open: multi-camera triangulation of a shared LED, and the
smooth validated reacquisition blend back to full optical.

## Agreement over pictures — an option, off (2026-12-19)

The joint model turns a pose down when one exposure has too little evidence for it, nearly always with 2 or 3 LEDs matched.
Where the true pose is known most of those are right (within 3 cm: 89% on the dynamic recording, 72% on the calm ones), but
lowering the bar (`kNeedBase`) is not the way: of what it would let in, 5% is over 5 cm off, 17% with stray lights.

`T_CONSTELLATION_AGREE` (default off) takes such a pose once it agreed with the motion sensor in two or more exposures in a
row while the hand moved, the matched position moving with the hand and not staying behind as fixed lights do
(`joint_estimator.hpp`, `kAgreePictures`).

| model on | off | on |
|---|---|---|
| losses over 0.3 s, five recordings | 88 | 85 |
| of them on the dynamic one | 12 | 10 |
| turned down with 2+ LEDs, now found (dynamic / calm) | — | 22 of 135 / 13 of 457 |
| 2 LEDs in one / two cameras, right | 46.7 / 31.9% | 56.2 / 35.8% |
| 3 LEDs in one / two cameras, right | 75.0 / 64.0% | 77.1 / 68.0% |
| over 5 cm off, stray lights / both hidden | 353 / 204 | 343 / 204 |
| over 5 cm off, 2 LEDs in two cameras | 38 (25 events) | **52** (22) |
| over 5 cm off, 4 LEDs in one camera | 3 (2) | **6** (2) |

Bad fixes, jumps and unit tests the same, no measurable cost. Off because of the two cases in bold, and not headset-tested.
Off is byte-identical to the code before it (95 replays).

Most losses aren't this: inside the losses of 0.1-1.2 s, at most 3 LEDs could be in view in 78% of the exposures (dynamic)
and 57% (calm); in 16 and 34% four or more should have been and 0-3 were seen (covered by the hand, or dark).
