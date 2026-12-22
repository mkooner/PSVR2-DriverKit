# Gesture-Geometry Calibration & Bad-Logic Removal — Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Make the hand model's finger-gesture readout faithful on real hand data by removing the miscalibrated finger-extension logic, calibrating the gesture geometry on the session-1 labelled footage, and proving every change with the existing replay/scoring simulation — so the SteamVR gesture rules (separate track) can be refit on trustworthy features.

**Architecture:** The Hand Landmarker model emits 21 world landmarks per camera; `hg_gesture_geometry.hpp` turns them into the gesture readout (`extended_mask`, `pinch_distance_normalized`, `joint_features[22]`) that the gesture-training tools and the SteamVR rules consume. The defect is a hard-coded 150° joint-angle gate that real (relaxed) hands never reach, plus feature thresholds fitted on stale recordings. Fix: calibrate the extension test and the feature operating points on session-1 labelled prompts, keep the C++ and Python feature copies in parity, and validate with `driver_ht_replay` + `gesture_fit.py --replay` / `score_prompts.py`.

**Tech Stack:** C++17 (Monado hand tracking; header-only geometry + Catch2 unit tests), Python 3 + numpy (calibration/scoring, `gesture_fit.py`), `driver_ht_replay` (CPU real-time replay of the session-1 `.pv2c`), Catch2 via `ctest`.

**Spec:** This plan implements the root-cause finding from the 2026-12-21 session-1 audit (numbers below are measured, not assumed). There is no separate spec doc; the findings ARE the spec and travel here.

## Findings (the spec — measured on session-1, `driver_ht_replay` + `HT_REPLAY_GESTURES` dump)

- **Hand-level tracking is fine.** During the labelled gesture prompts: left 100% / right 99% active, ~0 gaps. Held-still wrist jitter 0.3–0.4 mm/query. So the failures are NOT hand dropout.
- **`extended_mask` is provably broken.** It reports the index finger extended **0%** of frames during an open hand and **1%** during point. Cause: `fingerExtended()` requires *both* finger joints ≥ **150°** AND reach ≥ **1.15×**; on real footage the open-hand **index DIP averages 139°**, **middle PIP ~147–149°** — the angle gate is above what real relaxed hands produce. The reach test never fails (0% reach-failures); the angle gate is the sole defect. Meanwhile the **middle/ring DIPs read a clean 170°+** on the same hands, so the landmarks are not globally distorting angles — the threshold is miscalibrated.
- **`extended_mask` is published but never consumed.** In the shipping tree it is only reassigned (`ovrn_backend_monado.cpp:921`, `psvr2_hand_interaction.cpp:185`); no rule or render path reads it. Fixing `fingerExtended` is correctness + removes the bad logic, but is NOT by itself the pinch/fist symptom fix.
- **The symptom driver is the rules reading `joint_features`.** Active rules bet on single features with razor-thin bands (right index_pinch on ≤0.50 / off ≤0.518 — a 0.018 band). On session-1: index_pinch's on-condition is met only **7–39%** of a pinch prompt; pinch rules fire on **70–81%** of fist and point frames (wrong action); fist fires only **33% (right) / 73% (left)**. These thresholds were fitted on 2026-11-25 recordings (164622, 195136), not session-1.
- **Reach is the stable, discriminative feature.** Open 1.7–1.9, fist 0.8–1.2, point-index ~1.3–1.4 — clean separation, 0% measurement failures. The angle features are the noisy/fragile ones.
- **Why it was never caught:** the unit tests (`tests_ovrn_gestures.cpp`, "normalized pinch distance and finger extension on synthetic hands") build **synthetic perfectly-straight hands (180° joints)**, so the 150° gate always passes in tests but fails on real relaxed hands.

## Global Constraints

- **Prove every change with measurement; never invent numbers.** Every threshold change lands with a before/after number from the session-1 simulation.
- **`psvr2-test` stays local — never pushed.** Only `PSVR2-DriverKit` pushes, to `github.com/mkooner/PSVR2-DriverKit`. Commit directly on `main`/`master`; no leftover branches. `git add` **explicit paths only** (untracked binaries `analysis/predict_bench/bench4`, `hands/hand_tier2_sim`, `hands/finetune/candidate-smoke.onnx*` stay out).
- **Commit/push only when the partner approves.** This plan's commits are local until approved.
- **CPU only.** No GPU work in this plan (replay + scoring + C++ tests are CPU). The CPU-only `.venv` (`psvr2-test/hands/finetune/.venv`) stays untouched.
- **Never replace the vendored model;** preserve the MediaPipe/Mercury fallback. This plan changes geometry logic, not the model.
- **No dataset rebalancing** (only add back missing gestures — already done).
- **Python tooling uses `unittest`** where tests are added (no pytest on system python).
- **Source tree:** the hand-tracking geometry lives in the shipping Monado fork `PSVR2-DriverKit/monado/` (built via `ninja -C monado/build`) AND in the upstream worktree `trial/` (they are byte-identical today). Edit the shipping fork `PSVR2-DriverKit/monado/` as the source of truth for this work; **confirm with the partner whether the upstream `trial/` worktree must be mirrored** (see Review Focus #6).
- **C++/Python parity:** `gesture_fit.py`'s `features()` reimplements `jointFeatures` in Python. Any change to feature computation must be mirrored in both, with a parity check.

## Review Focus

The failure modes this spec implies that the tasks must pin down:

1. **Relaxed real hand** (index DIP ~139°, middle PIP ~147°) must read those fingers **extended** — pinned by a new real-hand-angle unit test (Task 2).
2. **Fist** (all four fingers curled, reach 0.8–1.2) must read **none** extended — no false extension (Task 2).
3. **Point** (index extended, middle/ring/little curled) must read **index-only** (Task 2).
4. **Calibrated thresholds must not overfit session-1** — validate on a held-out prompt round, not just the round the thresholds were fitted on (Task 1 acceptance + Task 3).
5. **C++/Python feature parity** must hold after any feature change — a parity test comparing `jointFeatures` output to `gesture_fit.py`'s `features()` on the same landmarks (Task 2).
6. **Source-tree drift:** the shipping fork and the upstream worktree must not silently diverge — the plan edits the shipping fork and flags the mirror decision (Global Constraints).
7. **The fix must not regress hand-level tracking** — active share / gap count during the gesture window must stay at the 100%/99% baseline (Task 3).

---

### Task 1: Calibrate the gesture geometry on session-1 (Python, on the existing dump)

Decides the "proper logic" operating points from data before any C++ is touched. Reuses the already-captured dump `/tmp/opencode/session1-gestures2.csv` (per-frame `joint_features` + `extended_mask` + prompts); no new replay needed.

**Files:**
- Create: `psvr2-test/hands/calibrate_geometry.py`
- Reference (read-only): `psvr2-test/hands/datasets/session-1/prompts.csv`, `/tmp/opencode/session1-gestures2.csv`, `psvr2-test/hands/gesture_fit.py` (feature + state-machine reference)

**Interfaces:**
- Produces: a JSON of calibrated operating points `{"extension": {"reach_on": float, "angle_guard_deg": float}, "pinch": {"<hand>": {"<feature>": {"on": float, "off": float}}}}` and a baseline-vs-calibrated agreement report, consumed by Task 2 (extension) and the Task 4 rules refit (pinch).
- Consumes: the dump CSV columns `t,hand,valid,extended_mask,index_pip,…,thumb_local_z` and `prompts.csv` (`start_ns,end_ns,hand,pose_class,segment`; `FIRST_REC = 14620279551813`).

- [ ] **Step 1: Derive expected per-finger states from the prompts**

In `calibrate_geometry.py`, map each gesture prompt to the expected `extended_mask` for the four non-thumb fingers (thumb is ambiguous in pinch, so calibrate the four fingers on open/fist/point):
- `open` → all four extended (`0x1e`).
- `fist` → none extended (`0x00`).
- `point` → index extended, middle/ring/little curled (`0x02`).
Use only the `gestures` segment; window = prompt `start_ns..end_ns` mapped via `(ns - FIRST_REC)/1e9`; hand 0=left, 1=right; keep rows with `valid == 1`.

- [ ] **Step 2: Baseline the current logic**

For each prompt window, compute agreement of the **current** `extended_mask` (from the dump) with the expected state, per finger: `agreement = fraction of frames where (mask bit == expected bit)`. Record the per-finger and overall baseline. Expect: index agreement is poor on open/point (the 150° gate), confirming the finding with a single number.

- [ ] **Step 3: Grid-search the calibrated extension test**

For the four fingers, search the operating point of a **reach-dominant** test `extended = (reach >= reach_on) AND (pip >= angle_guard) AND (dip >= angle_guard)`:
- `reach_on` ∈ {1.15, 1.20, 1.25, 1.30, 1.35, 1.40}
- `angle_guard` ∈ {90, 100, 110, 120, 130, 140} (a loose guard only; the reach does the work)
Pick the `(reach_on, angle_guard)` maximising overall four-finger agreement across open/fist/point, **with a margin rule**: among ties (within 1%), prefer the higher `angle_guard` (more conservative against curled-finger false extension). Report the chosen point and the agreement gain vs baseline.

- [ ] **Step 4: Held-out validation (anti-overfit)**

The gesture prompts come in rounds per hand (right: pinch×3, open, fist, point; left: same). Fit the operating point on **one round** of prompts and report agreement on the **other** (swap rounds; keep the better generalising direction). Acceptance: held-out four-finger agreement ≥ 95% on open and fist, ≥ 85% on point. If not met, the angle-only separation is insufficient — record which finger/pose fails and stop for a partner decision (do not silently loosen).

- [ ] **Step 5: Calibrate the pinch feature operating points (feeds the rules track)**

For each hand and each active pinch rule (index/middle/ring/little), using the pinch prompts: report the distribution of the relevant `thumb_*` feature (p10/p50/p90) and the on/off thresholds that would fire on ≥ 80% of pinch frames while firing on ≤ 5% of open/fist/point frames. **Do not write a config** — emit the candidate operating points as JSON for the Task 4 rules refit (separate track). This documents why the current 0.018 band fails.

- [ ] **Step 6: Run and record**

Run: `cd psvr2-test/hands && python3 calibrate_geometry.py`
Expected: prints baseline agreement, the chosen `(reach_on, angle_guard)` with margin, held-out agreement (≥ acceptance), and the pinch operating-point table. Write `calibration.json` beside the script.

- [ ] **Step 7: Commit (local, explicit path)**

```bash
cd /home/mehrab/Documents/Claude/Monado/psvr2-test
git add hands/calibrate_geometry.py
git commit -m "hands: calibrate gesture geometry on session-1 (reach-dominant extension + pinch operating points)"
```

---

### Task 2: Implement the calibrated extension logic in C++ (TDD)

**Files:**
- Modify: `PSVR2-DriverKit/monado/src/xrt/tracking/hand/mercury/hg_gesture_geometry.hpp` (`ExtensionLimits`, `fingerExtended`)
- Test: `PSVR2-DriverKit/monado/tests/tests_ovrn_gestures.cpp`
- (Mirror only if the partner confirms: `trial/src/xrt/tracking/hand/mercury/hg_gesture_geometry.hpp`, `trial/tests/tests_ovrn_gestures.cpp`)

**Interfaces:**
- Consumes: `calibration.json` from Task 1 → the concrete `reach_on` and `angle_guard` values, and the existing `ExtensionLimits` fields `min_tip_reach`, `min_joint_angle_deg` (and the thumb fields `thumb_min_angle_deg`, `thumb_min_reach`, calibrated the same way on the thumb's open/fist frames).
- Produces: `fingerExtended(const Landmarks&, int, const ExtensionLimits&)` with the new default limits; `ExtensionLimits` default-constructed values changed. Signature unchanged (header-only, unit tested).

- [ ] **Step 1: Write the failing real-hand tests**

Add to `tests_ovrn_gestures.cpp` (Catch2), building landmark hands with **real-hand angles**, not synthetic straight ones. Use the measured open-hand angles (index DIP 139°, middle PIP 148°) as a relaxed-open fixture and a fist fixture (all reaches < 1.2, angles < 120°):

```cpp
TEST_CASE("relaxed real hand: fingers with sub-150 DIP/PIP still read extended")
{
    // Landmarks where index DIP ~139 and middle PIP ~148 (measured open hand),
    // all four reaches >= the calibrated reach_on.
    const Landmarks lm = relaxed_open_hand(); // helper: exact coords per calibration.json
    const HandGeometry g = measure(lm);
    CHECK((g.extended_mask & 0x1e) == 0x1e); // all four extended (was 0/low before the fix)
}

TEST_CASE("fist reads none extended")
{
    const Landmarks lm = fist_hand(); // reaches 0.8-1.2
    const HandGeometry g = measure(lm);
    CHECK((g.extended_mask & 0x1e) == 0);
}
```

(The `relaxed_open_hand()` helper constructs 21 points whose PIP/DIP angles and tip-to-wrist reaches match the calibration; derive the coordinates from the same angle/reach definitions in `fingerExtended` so the fixture is exact.)

- [ ] **Step 2: Run the tests to verify they fail**

Run: `ctest --test-dir PSVR2-DriverKit/monado/build -R ovrn --output-on-failure` (or `ninja -C PSVR2-DriverKit/monado/build tests_ovrn_gestures && PSVR2-DriverKit/monado/build/tests/tests_ovrn_gestures`)
Expected: the relaxed-real-hand case FAILS (index/middle not extended under the current 150° gate); fist and the existing synthetic cases still pass.

- [ ] **Step 3: Change the default limits in `ExtensionLimits`**

Set the defaults to the calibrated values from `calibration.json` (exact numbers from Task 1 Step 3/4):
- `min_tip_reach` → calibrated `reach_on` (was `1.15`).
- `min_joint_angle_deg` → calibrated `angle_guard` (was `150.0`) — the loose guard.
- `thumb_min_angle_deg`, `thumb_min_reach` → the thumb's calibrated values (thumb calibrated on its open/fist frames in Task 1).
Keep the field names and the `fingerExtended` logic structure; only the defaults (and the doc comment stating the values are calibrated on session-1) change. Update the header comment block for `ExtensionLimits` to record the calibration source and date.

- [ ] **Step 4: Run the tests to verify they pass**

Run: `ctest --test-dir PSVR2-DriverKit/monado/build -R ovrn --output-on-failure`
Expected: PASS — including the pre-existing "normalized pinch distance and finger extension on synthetic hands" (synthetic straight hands must still read extended) and the two new cases.

- [ ] **Step 5: Add the C++/Python parity test**

Add a Catch2 test (or a `unittest` in `psvr2-test/hands/`) that, for a fixed set of landmark inputs (the open/fist/point fixtures), compares `jointFeatures` output to `gesture_fit.py`'s `features()` and asserts max abs diff < 1e-3. This pins Review Focus #5. (If `jointFeatures` is unchanged by this task, the test still guards future drift.)

- [ ] **Step 6: Commit (local, explicit paths)**

```bash
cd /home/mehrab/Documents/Claude/Monado/PSVR2-DriverKit
git add monado/src/xrt/tracking/hand/mercury/hg_gesture_geometry.hpp monado/tests/tests_ovrn_gestures.cpp
git commit -m "hand: calibrate finger-extension limits on session-1; real-hand regression tests"
```
(If mirroring `trial/`: commit there separately on its own branch per that repo's rules — confirm with the partner first.)

---

### Task 3: End-to-end validation with the replay simulation

Proves the C++ change moves the real readout, and that hand-level tracking did not regress.

**Files:**
- Modify: `psvr2-test/hands/driver_ht_replay.c` (already dumps `extended_mask` + `joint_features` via `HT_REPLAY_GESTURES`; no change expected — verify)
- Reference: `psvr2-test/hands/build_driver_replay.sh`, `psvr2-test/hands/calibrate_geometry.py`

**Interfaces:**
- Consumes: the rebuilt `driver_ht_replay` (links the modified geometry through `libt_ht_mercury_model.a` — **rebuild the mercury model lib first** if the geometry is compiled into it, else the replay tool recompile suffices; verify which).
- Produces: a fresh `/tmp/opencode/session1-gestures3.csv` dump + an agreement report vs prompts.

- [ ] **Step 1: Rebuild the replay against the modified geometry**

Determine whether `hg_gesture_geometry.hpp` is header-only-inlined into `libt_ht_mercury_model.a` (it is `#pragma once`, header-only, so consumers must recompile). Rebuild the mercury model lib and the replay:
```bash
cmake --build PSVR2-DriverKit/monado/build --target t_ht_mercury_model   # or the ninja equivalent
cd psvr2-test/hands && MONADO_SRC=/home/mehrab/Documents/Claude/Monado/PSVR2-DriverKit/monado bash build_driver_replay.sh
```
Expected: `built ./driver_ht_replay`.

- [ ] **Step 2: Re-run the session-1 replay**

```bash
cd /home/mehrab/Documents/Claude/Monado/psvr2-test/hands
HT_REPLAY_GESTURES=/tmp/opencode/session1-gestures3.csv HT_REPLAY_HANDS=243-359 \
  ./driver_ht_replay datasets/session-1/session-1.pv2c ~/.config/monado/psvr2-calibration-16111237000976.bin \
  > /tmp/opencode/session1-replay3.log 2>&1
```
Expected: exit 0 (~6 min, real-time).

- [ ] **Step 3: Score the new dump**

Re-run `calibrate_geometry.py` against `session1-gestures3.csv` (add a `--dump` argument). Expected: four-finger `extended_mask` agreement on open/fist/point ≥ the Task 1 held-out acceptance (≥95% open/fist, ≥85% point). Report the before (Task 1 baseline) vs after numbers.

- [ ] **Step 4: Confirm no tracking regression**

From `session1-replay3.log`, confirm the gesture-window active share is still ~100%/99% and gap counts unchanged (Review Focus #7). Report the numbers.

- [ ] **Step 5: Record results (local commit)**

Append the before/after agreement + tracking numbers to `PSVR2-DriverKit/docs/hand-tracking/finetune-results.md` (or a new `gesture-geometry-results.md`), then:
```bash
cd /home/mehrab/Documents/Claude/Monado/PSVR2-DriverKit
git add docs/hand-tracking/gesture-geometry-results.md
git commit -m "docs: session-1 validation of calibrated gesture geometry (before/after)"
```

---

### Task 4 (SEPARATE TRACK — partner-gated): Refit the SteamVR gesture config on session-1

This is the track that actually makes pinch/fist **fire** in SteamVR. It consumes the calibrated features from Tasks 1–3. Listed here so the plan is complete end-to-end, but **do not start without explicit partner approval** (the partner scoped the rules as separate).

**Files:**
- Modify (generated): `psvr2-test/hands/configs/default.json` → `PSVR2-DriverKit/monado/src/xrt/state_trackers/steamvr_psvr2/ovrn_gesture_rules_default.hpp`
- Reference: `psvr2-test/hands/gesture_fit.py` (`--write` / `--header`), `score_prompts.py`

- [ ] **Step 1:** Dump session-1 landmark logs (`MERCURY_DETECTION_LOG`) and retime the labels (`retime_labels.py`).
- [ ] **Step 2:** `gesture_fit.py --replay` on the current config to baseline precision/recall/latency per gesture per hand against the prompts.
- [ ] **Step 3:** Refit with the calibrated operating points from `calibration.json` (Task 1 Step 5) + `gesture_fit.py --write`; validate on a held-out prompt round.
- [ ] **Step 4:** Replay through the driver's state-machine copy; require precision ≥ 0.85 and recall ≥ 0.7 per gesture (the existing validation bar) before writing the header.
- [ ] **Step 5:** Regenerate `ovrn_gesture_rules_default.hpp`; rebuild the SteamVR driver; confirm with the partner before any push.

---

## Out of scope (noted, not planned here)

- **Re-acquisition snap** (184–408 mm single-step wrist jumps during fast motion) — a tracking/hold issue, separate investigation.
- **"Bend little/ring, the drawn hand doesn't follow"** if it is a *rendering* symptom: the fit's finger joints do move (tip-to-knuckle ±45% open→fist), so a visual non-follow would be a render/smoothing path issue — needs a render-path trace, not a geometry change.
- **Landmark-fidelity deep-dive** (world vs 2D crop landmark angle comparison): the calibration in Task 1 is robust to landmark bias by design (it calibrates to the data the model actually produces). If held-out acceptance fails in Task 1 Step 4, revisit whether the world landmarks distort specific fingers and consider a geometry-source change as a follow-up plan.

## Self-review notes

- Spec coverage: every finding maps to a task — broken `extended_mask` → Tasks 1–2; rules misfire → Task 4 (separate); dead-consumer caveat → Findings + Task 2 framing; synthetic-test blind spot → Task 2 Step 1 real-hand tests; overfit risk → Task 1 Step 4 + Review Focus #4; C++/Python parity → Task 2 Step 5; tracking regression → Task 3 Step 4.
- Decision points left to data (not guessed): the exact `reach_on`/`angle_guard`/thumb limits come from Task 1's grid search + held-out validation; the plan specifies the procedure and acceptance criteria, not magic numbers.
- Open partner decisions flagged inline: (a) mirror to the upstream `trial/` worktree? (b) approve starting Task 4 (rules track)?