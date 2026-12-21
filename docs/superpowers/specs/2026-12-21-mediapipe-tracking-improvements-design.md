# MediaPipe Hand-Tracking Improvements — Design

**Date:** 2026-12-21 · **Status:** APPROVED-READY (builder check done; all decisions resolved 2026-12-21)
**Repo:** PSVR2-DriverKit · **Area:** `monado/src/xrt/tracking/hand/` + `drivers/psvr2/` + `state_trackers/steamvr_psvr2/` + `state_trackers/oxr/`
**Companion report:** `reports/FAH hand estimation integration.md` (the investigation that scoped this work)

## Intent and why

Improve the felt quality of bare-hand tracking (the MediaPipe + Mercury stack) using **only license-clean
changes to our own code**. The FAH/AnyHand investigation concluded the dominant user-visible weaknesses are
**architectural, not model-side** — display latency, all-or-nothing hand validity, and an under-used
per-joint confidence channel — and that every foundation-model path (FAH, AnyHand) is license-blocked for a
driver distributed to end users. The goal is to make hand tracking feel more responsive and robust, and to
build the measurement infrastructure so every change is *proven on real footage* before its default flips.

## Decisions (resolved 2026-12-21, with the human partner)

1. **Approach: "build measurable, flip on evidence."** Implement each improvement behind config/env with
   default unchanged or conservative; build a Tier-2 simulation harness to measure trade-offs; wire recording
   capture; **flip defaults only on real-footage evidence.**
2. **A3 (per-joint validity): DECOUPLE features from the skeleton.** The skeleton degrades per-joint, but
   aim/laser/poke/menu-gesture keep working off palm+wrist validity. This requires consumer changes
   (ovrn_hand.hpp + the OpenXR path) — Stage 4 grows beyond the original "no consumer changes" premise, which
   the builder check showed was unsound (joint_valid gates features, and the uncertain fingertips are exactly
   the gating joints).
3. **Default-flip bar: real footage.** The partner will capture a `.pv2c` session (the highest-value unblock;
   needs a headset). Defaults flip **only** after a real-footage A/B. The synthetic harness guides candidate
   selection but does **not** flip defaults on its own. Until footage exists, this effort ships conservative
   (unchanged) defaults + the harness + configurable knobs.
4. **A4 (overlap identity optimizer): SPLIT to a follow-up.** This effort = harness + A1 + A2 + A3. A4 gets
   its own design once those are proven. (It needs new state — recent detection history — that the current
   stop-both code doesn't carry.)
5. **My call (builder-check Q4):** joints with *no* stereo measurement (palm 0, metacarpals 6/11/16/21)
   **default to valid**; only the 20 stereo-observed finger joints are thresholded, so `valid_chain` never
   collapses a finger from a no-evidence joint. Per-joint flags are set **post-hoc in hg_sync.cpp** (where the
   stereo data lives), not in the kine_lm optimizer (which can't see `HandTracking::stereo`).
6. **My call (builder-check Q5):** the display gate, hold, and fit-error trust are inline in files that pull
   in OpenCV/ONNX, so they are **behavior-preservingly extracted** into small testable units; the shipped code
   path calls the extracted unit, so the harness tests the *real* logic, not a reimplementation. ⚠️ This
   touches `hg_sync.cpp` / `psvr2_hand_tracking.c` (refactor-for-testability, no behavior change).

## Grounding (verified this effort, with sources)

- **Display gate:** `num_frames_before_display = 10` (~167 ms @ 60 Hz) blocks a hand from `is_active` until
  tracked 10 frames; the use-site comment still says "4 frames" (stale). Rationale for 10 is **undocumented**.
  Biggest single latency lever. Counter increments per processed frame (hg_sync.cpp:1620), resets on loss
  (:1676), gates display (:1789). Also gates hand-size learning (:1140, separate `>= 10` check — lowering the
  display gate does not affect size learning). [hg_debug_instrumentation.hpp:43; hg_sync.cpp:1140,1620,1676,1789]
- **Finger trust:** `MERCURY_FINGER_TRUST` defaults **false** (hg_sync.cpp:47). The `JointTrust` machinery is
  **measured and documented**: "the finger jumped in 11-21% of camera-disagreement frames, 2-5% of the others"
  (2026-11-28 recordings); trust = 1.0 while stereo rays pass within 4 mm, then 1/(1+x²) (scale 8 mm), floor
  0.3. Applied at hg_sync.cpp:887 **only to MediaPipe views** (`trust && both && !mercury && m.valid`) —
  exactly our target. Per-joint stereo agreement is already computed for all 21 joints
  (`hgt->stereo[hand][21]`, measure_stereo hg_sync.cpp:742-760). [hg_joint_trust.hpp; hg_sync.cpp:47,742-760,887]
- **Per-joint validity consumer chain (SteamVR):** the backend reads each joint's `relation_flags` into
  `joint_valid[i]` (ovrn_backend_monado.cpp:985), and `ovrn_hand_joints.hpp` `convert()` falls an invalid
  joint back to rest pose so "a bad joint never stretches or snaps the hand" (valid_chain uses a finger up to
  its first bad joint). Dormant **only because Mercury sets all four relation flags uniformly** (`zldtt`,
  lm_main.cpp:775-792). **But `joint_valid` also gates features** (ovrn_hand.hpp): hand active/in-use
  `joint_valid[0]` (:87,:114,:1028); dashboard laser + aim ray `joint_valid[7]` (:483,:499); palm-pinch menu
  `joint_valid[0,1,7,12,17,22]` (:1027-1029); poke `valid[8,9,10]` (:1100-1101). The same flags also flow to
  OpenXR via oxr_hand_tracking.c:239 → `jointLocations.locationFlags`. → hence decision 2 (decouple).
- **Overlap:** hands overlapping (IoU > 0.7 in any view) **stop both**, with an open `@todo` for a discrete
  identity optimizer. [hg_sync.cpp:689-719] → hence decision 4 (A4 split).
- **Measurement constraint:** no `.pv2c` recordings on this machine (verified); GPU off-limits (AI runtime).
  Real-footage A/B is deferred until the partner records (decision 3). Tier-2 pipeline simulation (synthetic
  trajectories + occlusion, CPU-only, no models) is the available *candidate-selection* path. [verified]

## Goals

- **G1** Reduce reacquisition→display latency (A1) with a *measured* false-detection trade-off.
- **G2** Use the existing per-joint stereo confidence to down-weight unreliable joints in the fit (A2),
  measurable on/off.
- **G3** Expose per-joint validity so a partial hand degrades gracefully (weak joints → rest pose) instead of
  all-or-nothing (A3), **decoupled from feature gating** so aim/laser/poke/menu stay up.
- **G4** Build a Tier-2 simulation harness + wire the recording workflow so every change is measured
  (synthetic for candidates, real footage for the flip).
- **G5** Keep every change configurable, **default unchanged or conservative**, until a real-footage A/B flips it.

## Non-goals

- **A4 overlap identity optimizer** — split to a follow-up design (decision 4).
- No model fine-tuning (C1-C3) — license-clean (MediaPipe model is Apache-2.0 per Google's model card + our
  vendored NOTICE) but **blocked on recordings + a training pipeline**; out of scope here.
- No GPU inference changes (B1, CUDA execution provider) — **blocked on GPU availability**.
- No FAH / AnyHand integration — license-blocked for distribution (companion report).
- No changes to unrelated PSVR2 driver features.
- No claiming an improvement, and **no flipping a default**, without a real-footage measurement.

## Anti-goals

- Do **not** flip defaults on synthetic/harness evidence alone (decision 3).
- Do **not** add a float confidence field to the public `xrt_hand_joint_set` API if boolean relation-flags +
  decoupled feature gating suffice — avoid API churn until measurement shows the boolean threshold is too coarse.
- Do **not** mark the wrist/palm invalid (convert() drops the whole hand if joint 1 is invalid —
  ovrn_hand_joints.hpp:118); the no-evidence-defaults-valid rule (decision 5) protects hand-level joints.
- Do **not** let A3's per-joint invalidation disable aim/laser/poke/menu (decision 2 — decouple).
- Do **not** lower the display gate so far that false detections become the norm.

## Constraints

- **No GPU workloads**; do not run binaries that could initialize ONNX Runtime's CUDA provider. Simulation
  must be CPU-only and model-free where possible (drive decision components directly, as existing unit tests do).
- **No `.pv2c` recordings on this machine** → real-footage A/B deferred until the partner records (needs a
  headset). Synthetic harness guides candidates now.
- **License-clean only** (our code + Apache-2.0 MediaPipe). No FAH/AnyHand data or weights.
- **Commit/push only with explicit user approval**; nothing leaves our own repo.
- **Preserve MediaPipe/Mercury as the fallback**; all changes additive and configurable.
- Extraction for testability (decision 6) touches core tracking files — behavior-preserving only.

## Approaches considered

1. **Build measurable, flip on evidence (CHOSEN).** Improvements behind config/env, defaults conservative;
   Tier-2 harness measures trade-offs; recording capture wired; defaults flip only on real-footage A/B.
   *Trade-off:* no felt change until footage is recorded and a default flips, but nothing unproven ships and
   every change is defensible. Matches the project's prove-first rule.
2. **Safe wins now, measure after.** Immediately enable A2 / retune A1 as new defaults. *Trade-off:* violates
   prove-first; flips values whose rationale is undocumented. Rejected.
3. **Harness + recordings first, code later.** Build infra only; change no tracking code until footage exists.
   *Trade-off:* slowest. Rejected (the partner wants the configurable improvements built now).

## Components (staged — each independently testable)

### Stage 1 — Measurement infrastructure (FIRST; everything depends on it)
- **Tier-2 simulation harness:** drives the decision components (display gate, finger-trust weighting, hold,
  glide, TrackCheck, fit-error trust) with synthetic hand trajectories + controlled false-detection blips +
  occlusion/dropout patterns. CPU-only, no models. Per decision 6, the inline components (gate, hold,
  fit-error trust) are **behavior-preservingly extracted** into testable units first. Metrics: reacquisition
  latency, false-display rate, joint jitter, drawn-wrist-kick rate, fit-error distribution.
- **Recording-workflow wiring:** verify/document `PSVR2_RECORD_CAMERA` capture (mode 0x10) and wire
  `hands/driver_ht_replay` + `hands/hand_sim` to consume `.pv2c` for real-footage A/B. Calibration `.bin`
  already present. **The partner records a session (needs a headset)** — the unblock for every default flip.
- *Why first:* without this, no change can be proven. This is the "measurable" half of the chosen approach.

### Stage 2 — A1 display-gate retune
- Expose `num_frames_before_display` via the profile/env system like the other MERCURY_* knobs. Sweep
  4 / 6 / 8 / 10 in the Stage-1 harness to **select candidates**; measure false-display vs reacquisition
  latency. **Default stays 10 until a real-footage A/B flips it** (decision 3).

### Stage 3 — A2 finger-trust A/B
- `MERCURY_FINGER_TRUST` is already an env knob. Measure on/off in the harness + (when available) recordings
  (kick rate, jitter, lag). It applies to MediaPipe views only — our target. **Default stays off until a
  real-footage A/B flips it.** Document any reason it was left off.

### Stage 4 — A3 per-joint validity, DECOUPLED (decision 2)
- **4a. Decouple feature gating from skeleton validity (consumer changes, ships as safe infrastructure):**
  in `ovrn_hand.hpp`, gate aim/laser/poke/menu-gesture off **palm+wrist validity** (or hand-level `is_active`)
  instead of the per-joint `joint_valid[]` that the skeleton degrades on; mirror the protection in the OpenXR
  path (oxr_hand_tracking.c locationFlags) so OpenXR apps behave the same. Dormant until 4b is on.
- **4b. Mercury sets honest per-joint flags (behind a tunable, default off):** post-hoc in hg_sync.cpp
  (decision 5), set each observed finger joint's `relation_flags` from a **thresholded** per-joint
  stereo-agreement confidence (`JointTrust::agreement(hgt->stereo[hand][i].miss)`); no-evidence joints (palm,
  metacarpals) stay valid. The existing skeleton chain (backend `joint_valid[i]` → `convert()` rest-pose
  fallback) activates with the 4a decoupling keeping features up.
- Measure (harness + recordings when available): does graceful skeleton degradation with features staying up
  beat today's fit-down-weight + all-or-nothing? **Graded (float) confidence is a later extension** only if
  the boolean threshold proves too coarse. *Builder detail:* confirm the `need` flag bits at
  ovrn_backend_monado.cpp:985 so cleared bits match.

### Follow-up (out of scope — decision 4)
- **A4 overlap identity optimizer** (the `@todo`): discrete least-bad choice among drop-left / drop-right /
  switch-handedness / keep-both, using recent detection history. Its own design once A1-A3 + the harness are
  proven; the harness will then need multi-hand overlap scenarios + history.

### Deferred (blocked — recorded, not done)
- **C1-C3 fine-tuning** (MediaPipe landmark model, detector, synthetic augmentation): unblock = recordings +
  training pipeline + a legal pass on Apache-2.0 derivative-notice obligations. License-clean; needs data.
- **B1 CUDA execution provider:** unblock = GPU availability + in-VR co-residency measurement.

## What ships now vs. what waits for footage

- **Now (no recordings/GPU needed):** Stage-1 harness + extraction; A1/A2/A3 as **tunable, conservative-default**
  code; A3's 4a decoupling infrastructure (dormant until 4b). Defaults unchanged → **no felt change yet.**
- **After the partner records footage:** real-footage A/B via driver_ht_replay/hand_sim → flip the A1 gate
  value, the A2 finger-trust default, and the A3 tunable **on measured evidence**. *That* is when the felt
  improvement lands.

## What's left to the builder

- Exact synthetic-trajectory generator + occlusion/false-blip patterns for the harness.
- The A3 validity threshold on the float confidence (measure, don't guess) and the `need`-flag mapping.
- The 4a decoupling: exactly which validity signal aim/laser/poke/menu read after decoupling (palm+wrist vs
  hand-level), and the OpenXR-path mirror.
- The extraction boundaries for the inline components (keep them behavior-preserving; cover with unit tests).

## Resolved open questions

- A3 feature side-effect → **decouple** (decision 2).
- A4 scope → **split to follow-up** (decision 4).
- Default-flip bar → **real footage** (decision 3); partner records a session (needs a headset).
- A3 no-evidence joints + hook location → **my call** (decision 5).
- Harness extraction vs simulation → **my call: behavior-preserving extraction** (decision 6).