# MediaPipe hand-tracking improvements — Tier-2 results, 2026-12-21

**Status: no default flipped.** Every knob ships at its current behavior; the flips need a real-footage
A/B on a `.pv2c` recording (the design's decision 3 — capture procedure in
`psvr2-test/hands/TIER2.md` §2). The numbers below are **synthetic Tier-2 harness output**
(`psvr2-test/hands/hand_tier2_sim`, fresh run 2026-12-21, `--selftest` passed first): they select
*candidates* and pin component behavior; they are not measured jitter/kick rates on real data.

## 1. What shipped (plan: `docs/superpowers/plans/2026-12-21-mediapipe-tracking-improvements.md`)

| Task | Shipped | Default impact |
|---|---|---|
| 1 | `hg_display_gate.hpp` — DisplayGate extracted from hg_sync.cpp, shipped path calls it | none (behavior-preserving; 43 unit assertions) |
| 2 | `psvr2_ht_fit_trust.h` — fit-error trust formula extracted, `smooth_hand` calls it | none (111 assertions pin the shipped values) |
| 3 | `psvr2_ht_hold.h` — hold window + filter-restart predicates extracted | none (11 assertions; boundary-inclusive hold, strict restart) |
| 4 | `MERCURY_NUM_FRAMES_BEFORE_DISPLAY` env knob (A1) | **10 — unchanged** |
| 5 | Tier-2 harness (`hand_tier2_sim`, header-only, GPU-safe: `ldd` shows no onnx/cuda) | n/a (tool) |
| 6 | A3/4a `features_up()` — aim/laser/poke/palm-pinch gate on palm+wrist only | dormant (flags uniform today; 10 assertions) |
| 7 | A3/4b `MERCURY_JOINT_FLAGS` + `MERCURY_JOINT_FLAGS_MIN`, post-hoc in hg_sync.cpp; `joints_5x5_to_26` moved to testable `hg_joint_map.hpp` | **false / 0.5 — inert** (63 assertions; protected set pinned) |
| 8 | `psvr2-test/hands/TIER2.md` — capture, replay A/B, knob table, flip rule | docs |

ctest after all tasks: 77/80 pass — the 3 failures are the pre-existing set (`tests_ovrn_camera`,
`tests_psvr2_hand_interaction`, `tests_joint_estimator`), unchanged from before this effort.

## 2. A1 — display gate sweep (n ∈ {4, 6, 8, 10})

Reacquisition latency is exactly `n` frames by construction (the counter resets on loss): at 60 Hz,
**67 / 100 / 133 / 167 ms**. False-display frames for a pure false-detection blip of L frames:

| n \ L | 2 | 4 | 6 | 8 | 10 | 12 |
|---|---|---|---|---|---|---|
| **4**  | 0 | 1 | 3 | 5 | 7 | 9 |
| **6**  | 0 | 0 | 1 | 3 | 5 | 7 |
| **8**  | 0 | 0 | 0 | 1 | 3 | 5 |
| **10** | 0 | 0 | 0 | 0 | 1 | 3 |

Candidate reading (**not a flip**): n=8 suppresses every blip up to 6 frames (100 ms) and cuts
reacquisition latency by 33 ms vs today; n=6 suppresses up to 4 frames. Which candidate is right
depends on the real blip-length distribution — **unknowable without footage**, which is exactly the
measurement the recording must provide. The gate's rationale for 10 remains undocumented (stale
"4 frames" comment fixed in Task 1).

## 3. A2 — finger trust on/off

Synthetic bands (calm misses 0-4 mm → agreement 1.0; kick misses 12-30 mm → agreement ≤ 0.5, the
"jumped vs others" regimes of the 2026-11-28 measurement in `hg_joint_trust.hpp`):

| trust | kick mean agreement | kick down-weighted | calm mean | calm down-weighted |
|---|---|---|---|---|
| on  | 0.3197 | 100.0 % | 1.0000 | 0.0 % |
| off | 1.0 (by definition) | 0.0 % | 1.0 | 0.0 % |

The bands are clean by construction, so this pins **direction** (kicks down-weight, calm untouched),
not real-world rates. **Why the default stays off:** the design (Stage 3) requires real-footage
evidence before flipping, and none exists — no `.pv2c` recording has been made. The measured
rationale for the mechanism (fingers jumped in 11-21 % of disagreement frames vs 2-5 % of others)
stands, but whether the fit *benefits* on real sessions is the open question the recording answers.

## 4. Fit trust + hold (component behavior, shipped values)

- Fit trust: suppression calm **0.0 %**, kick **100.0 %**, fast (≥ 0.8 m/s) **0.0 %** — matches the
  2026-12-04 measurement's design intent (still-hand kicks down-weighted, fast moves' lag unchanged).
- Hold: the 300 ms window holds **18** queries at 60 Hz regardless of loss length; the filter
  restarts strictly past **400 ms** (hold + 100 ms grace): losses 50-400 ms → no restart, 450/500 ms
  → restart.

## 5. A3 — per-joint flag threshold sweep (occlusion band 12-30 mm, calm 0-4 mm)

| min agreement | calm cleared | occlusion cleared |
|---|---|---|
| 0.3 | 0.0 % | **0.0 %** (the floor never clears — strict `<`) |
| 0.4 | 0.0 % | 91.7 % |
| 0.5 | 0.0 % | 100.0 % |
| 0.6 | 0.0 % | 100.0 % |
| 0.7 | 0.0 % | 100.0 % |

Candidate reasoning: **0.5** (shipped as the candidate default, inert while `MERCURY_JOINT_FLAGS` is
off) ⇔ clear whenever the cameras' rays miss by more than **12 mm** — the boundary of the measured
"jumped" regime. 0.4 would spare 12-14 mm misses (8.3 % of the synthetic band); 0.6+ starts
clearing the 12-16 mm range entirely on real disagreement patterns the synthetic band can't show.
The protected set is pinned by test: palm, wrist and the four metacarpals are never thresholded
(20 joints clearable, exactly the stereo-observed ones).

## 6. Flip status and the unblock

**Nothing flipped.** The single unblock: record a `.pv2c` session (headset required;
`TIER2.md` §2 has the command, the expected log lines, and the flakiness check), then run the A/B
protocol (`TIER2.md` §3) with each knob at default vs candidate, and record the results here. Until
then the effort ships: conservative defaults + the harness + the knobs — by design, so nothing
unproven reaches end users.

## 7. Raw sweep output (fresh run, 2026-12-21)

```
selftest: all checks passed
# A1 display gate: reacquisition latency (frames) + false-display frames per blip length
A1,n,latency_frames,blip_L,shown_frames
A1,4,4,2,0
A1,4,4,4,1
A1,4,4,6,3
A1,4,4,8,5
A1,4,4,10,7
A1,4,4,12,9
A1,6,6,2,0
A1,6,6,4,0
A1,6,6,6,1
A1,6,6,8,3
A1,6,6,10,5
A1,6,6,12,7
A1,8,8,2,0
A1,8,8,4,0
A1,8,8,6,0
A1,8,8,8,1
A1,8,8,10,3
A1,8,8,12,5
A1,10,10,2,0
A1,10,10,4,0
A1,10,10,6,0
A1,10,10,8,0
A1,10,10,10,1
A1,10,10,12,3
# A2 finger trust: mean agreement + down-weighted share, kick vs calm (trust off = 1.0 / 0.0)
A2,on,kick_mean,0.3197,kick_down,1.0000,calm_mean,1.0000,calm_down,0.0000
# Fit trust: suppression share by class (calm / kick / fast)
FIT,calm,0.0000,kick,1.0000,fast,0.0000
# Hold: queries held + filter restart by loss duration (hold 300 ms, grace 100 ms)
HOLD,50,18,0
HOLD,100,18,0
HOLD,150,18,0
HOLD,200,18,0
HOLD,250,18,0
HOLD,300,18,0
HOLD,350,18,0
HOLD,400,18,0
HOLD,450,18,1
HOLD,500,18,1
# A3 joint-flag threshold: cleared share, calm vs occlusion (the 0.3 floor never clears)
A3,min_agreement,calm_cleared,occ_cleared
A3,0.3,0.0000,0.0000
A3,0.4,0.0000,0.9173
A3,0.5,0.0000,1.0000
A3,0.6,0.0000,1.0000
A3,0.7,0.0000,1.0000
```
