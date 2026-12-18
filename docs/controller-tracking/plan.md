# Plan: fix Sam's drops, get controller tracking to ≥95%

Date: 2026-12-17. Status: awaiting approval — no code changed yet.
Baseline evidence: Sam's logs Dec 15–17 (logs.tar.gz), repo `main` @ 9b8b118db.

## Goal

- Controller tracking ≥95% (weighted, in-use) on Sam's machine — currently 89.66%.
- Eliminate the camera-sample drops ("Tracker is likely running slow").
- No regressions: headset tracking, HMD pose isolation, inputs, SteamVR/Monado.

## Measured baseline (from Sam's Dec 15–17 logs, 852,804 exposures)

| Metric | Value | Source |
|---|---|---|
| Weighted found share | **89.66%** | `joint_log_exposure` lines, all sessions |
| Best session average | 93.03% (Dec 17, latest build) | same |
| Exposures in minutes <90% | 40.6% | same |
| Loss events (3 days) | 919 | `loss_maybe_start` |
| Loss duration | median 0.55–1.0 s, p90 ~3 s | `loss_log_progress` |
| LED match at loss | median 0.97 → losses are sudden | `loss_maybe_start` |
| Distance at loss | 46% ≤0.25 m; median 0.33 m | `loss_maybe_start` |
| Off-axis angle at loss | median 72°, p90 90° (edge of FOV) | `loss_maybe_start` |
| Speed at loss | median 0.32 m/s (most losses are NOT fast motion) | `loss_maybe_start` |
| Recovery snap | median 16 cm, p90 92 cm, worst 95 cm | `pssense_log_return` |
| Sample drops | Dec 15: 3,363 fast + ~19,800 slow; Dec 16/17: ~0 | `Dropping fast/slow sample` |
| Runaway search state | "searches 300 found 0" per device per 5 s + 602 drops in same 5 s | `diag_maybe_report` |
| Stale velocity | 385 m/s reported after a 135 s loss | `loss_maybe_start` |

## Root causes (evidence-backed)

1. **Runaway lost-device search saturates the slow thread → drops.**
   Per-camera processing queues are single-slot (t_constellation_tracker.cpp:1131,
   :5131): one pending sample, overwritten → "drop". On Dec 15 both controllers sat in
   a lost state where every camera kept searching at the `T_CONSTELLATION_LOST_SEARCH_EVERY`
   rate (60 searches/s/device), found nothing, and the slow thread dropped ~120 samples/s.
   Existing mitigations (search every 4th sample; skip when blobs unchanged within 1 px,
   capped at 500 ms — `kLostSameRecheckNs`) are defeated by small head motion and by the
   LED-timing probes that deliberately change the blobs. Tracker code is identical
   between the Dec 15 and Dec 16/17 builds (verified via git), so this is a runtime
   state the current mitigations don't cover — not a regression.
2. **Near-field + edge-of-view losses are the dominant loss mode** (46% within 25 cm,
   median 72° off camera axis at loss). Losses are sudden: the controller was fully
   matched (0.97) one moment and gone the next — consistent with LEDs leaving a
   camera's view/FOV edge or saturating close up, not gradual degradation.
3. **Re-acquisition snaps**: when tracking returns, the shown pose is median 16 cm
   (p90 92 cm) off where it was — a visible jump, worst after multi-second losses.
4. **Stale prediction velocity** extrapolates into garbage (385 m/s) after long losses.
5. **Search rejections dominated by the IMU-up gate** (17.5M over 3 days vs 3.4M
   out-of-range, 1.9M too-few-LEDs). Needs calibration (losscheck/calibrate.py exists
   for exactly this) to tell correct filtering from over-rejection before touching it.

## Phased work plan (each phase measured against baseline before the next)

**Phase 0 — baseline tooling (CPU-only, offline, this machine)**
- Build `monado/` (cmake + ninja), run existing ctest suite; record results.
- Build `ctreplay/ct_replay` (links trial-tree libs; MONADO_SRC override available).
- Replay the four Dec 13 datasets (dataset + sense CSVs exist): fix %, optical gaps,
  jumps, per-frame processing time. This is the algorithm baseline.

**Phase 1 — measurement only (no algorithm changes)**
- Add/verify metrics: per-search cost, search-rate during lost state, drop context
  (what the slow thread was doing), in-view vs out-of-view loss separation.
- Run losscheck oracle (whydark/blur/near/rim) on the Dec 13 datasets to quantify
  "nothing to see" vs "seen and not taken" for the near-field/edge losses.
- Calibrate the IMU-up gate with calibrate.py: measure false-reject rate.

**Phase 2 — kill the drops (runaway search state)**
- Backoff for lost-device searches when nothing is found (exponential, reset on any
  found LED / blob change beyond noise / LED-timing activity), instead of a fixed
  every-4th-sample rate with a 500 ms same-blob cap.
- Keep freshness: single-slot queue stays (dropping stale samples is correct), but the
  thread must not be saturated by hopeless searches.
- Success test: Dec-15-style scenario (controller out of view, head moving) shows
  zero/minimal drops and search rate collapsing; normal tracking unchanged in replay.

**Phase 3 — near-field + edge-of-view losses**
- Use closeup_sim (real LED model, 10–80 cm, real correspondence search) + losscheck
  near/rim results to find where the geometry/thresholds fail close up and at FOV edge.
- Candidate fixes (to be chosen from measurement, not guesswork): near-field blob
  handling (merged/saturated blobs), edge-of-view LED use (already partly done in
  c746d2dd2), per-ring acceptance thresholds, multi-camera fusion at close range.
- Must not raise false-positive acceptance: capeval.py + partial.py measure wrong poses.

**Phase 4 — recovery smoothness + velocity guard**
- Reduce the re-acquisition snap: blend/verify the returned pose against the predicted
  one (the 16 cm median / 92 cm p90 snap), without masking real corrections.
- Guard prediction velocity after long losses (no >~5 m/s extrapolated velocity;
  re-zero on reacquisition mismatch).

**Phase 5 — validation**
- ctest all; replay A/B on all four datasets (baseline vs improved); calib_sim
  scenarios (fast motion, near-field, few LEDs, frame drops) with ground truth;
  report optical vs predicted separately.
- Hardware: on Sam's machine with the headset attached, GPU work on the AMD RX 580,
  offline (the 5080 stays on the AI workload). RECORD_DATASET capture of a normal
  session + the failure patterns; re-measure `joint_log_exposure` share, drops,
  recovery error. Target: ≥95% weighted, zero drop bursts.

## What I need from you

1. Approval of the plan (or changes).
2. When the PSVR2 can be attached for hardware runs (Phase 5) — it is not connected
   to this machine right now.
3. Optionally: a RECORD_DATASET capture from Sam's machine covering one of the bad
   sessions, so the exact failures can be replayed instead of approximated.

## Risks / honest limits

- A controller fully out of view cannot be optically tracked; ≥95% is measured over
  exposures where tracking is expected. Phase 1 will separate "legitimately invisible"
  from "failed while visible" so the target is honest.
- Sim results prove algorithm behaviour, not Sam's room/lighting/GPU; hardware runs
  remain the final proof.