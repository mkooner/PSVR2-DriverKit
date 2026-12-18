# Controller tracking reliability — progress checklist

Goal (2026-12-17, user): fix all the tracking drops Sam is having and raise controller
tracking to at least 95%. Plan and proof came before code (plan.md, approved).

Environment constraints:
- This machine: AMD RX 580 + NVIDIA RTX 5080. The 5080 is busy with local AI models;
  anything touching the GPU must run on the AMD card, offline.
- PSVR2 headset is NOT currently attached to this machine (no Sony USB device present).
  Hardware validation happens when it is attached; everything else runs offline here.
- Recorded datasets for replay: `psvr2-test/logs/dataset-20261213-{200132,203924,215431,220450}`
  with matching `sense-20261213-*-{L,R}.csv` IMU traces.

## Completed

### Understanding and evidence
- [x] Repo state recorded: `main` @ 9b8b118db, clean tree.
- [x] User logs unpacked and analysed (`/tmp/opencode/psvr2-logs/logs`, Nov 22–Dec 17;
      focus Dec 15–17): baseline 89.66% weighted found share over 852,804 exposures;
      919 losses with fingerprints (sudden, 46% within 0.25 m, median 72° off-axis);
      recovery snaps 16 cm median / 92 cm p90; 385 m/s stale-velocity defect.
- [x] Dec 15 drop anomaly root-caused: runaway lost-device search state (300 searches/5 s
      per device, 0 found, 602 slow drops in the same 5 s; 17,266 slow drops in one
      session). Tracker code identical between Dec 15 and Dec 16/17 builds (git-verified)
      — runtime state, not a regression. Drop mechanism: single-slot per-camera queues
      (t_constellation_tracker.cpp:1131/:5131).
- [x] Code maps delivered (pipeline + sim/test infrastructure); log fields mapped to
      emitting code directly.
- [x] plan.md written and approved; PROGRESS.md + baseline-results.md created.

### Phase 0 — baseline
- [x] Full monado build: 831/831 targets (driver plugin, monado-service, tests).
- [x] ctest baseline: 68/71. Pre-existing failures: tests_joint_estimator (false-positive
      guard fails on clean main — tracking-relevant), tests_ovrn_camera (env-dependent,
      passes standalone), tests_psvr2_hand_interaction (gesture, unrelated).
- [x] ct_replay built against monado/build (reusing existing tooling); baseline replayed
      on all four Dec 13 datasets — baseline-results.md §2.

### Phase 1 — measurement
- [x] Oracle analysis (148 losses, 3,171 exposures): 49.0% of loss exposures had the
      right pose recoverable from ≥6 visible LEDs; 20.7% blobs-but-no-pose-fits;
      26.3% barely/nothing visible. orep/whydark/near/blur/rim all run.
- [x] Failure mechanisms quantified: LED-sync "dark in plain view" signature (expected
      7–16, got 0 for 100–1000 ms, then 16–30 at re-lock); visibility cliff 95%→37%
      across 74–86° off-axis (losses at median 72°); near-field 0.15–0.3 m partial
      acceptance despite 94–99% geometric visibility; blur alone does not reduce
      visibility even at 3–9 m/s.
- [x] baseline-results.md written with all numbers + reproduction commands.

## Key facts for the remaining docs

- LED blob detection runs in the headset firmware; the host reads precomputed "LD"
  blob lists off libusb (iface 8/EP9, 36944-byte transfers, 508x508 binned coords).
  Host-side QC: max blob 48 px (160 px near a controller with a pose <300 ms old),
  Sony LD detector settings (gain 85 / exposure 500 / threshold 0xb4) at startup.
- Tracker: per-camera fast path (prior → blob recovery RANSAC → prior snap) and slow
  path (shallow/deep correspondence search, LambdaTwist P3P), multi-camera fusion,
  per-device joint all-cameras estimator (T_CONSTELLATION_JOINT=1), per-device Ceres
  sliding-window IMU+camera fusion.
- Loss = no pose for T_CONSTELLATION_LOST_MS (300 ms). Reacquisition ladder: predicted
  prior → blob recovery → prior snap → last-known → slow search → multi-camera /
  two-light / far-few-light → joint estimator.
- Display side (pssense): 150 ms prediction cap, hidden-hand hold after 100 ms,
  20 cm fusion-divergence override, catch-up blend τ 0.12 s, 6 m/s velocity glitch
  filter, pose-check fusion restart.
- Tooling: ct_replay (+ CT_DROP_LIST/CT_CAP_LEDS/CT_ROOM_LIGHTS fault injection),
  calib_sim, closeup_sim, losscheck oracle scripts, ctest suite, analysis harness.

## Current work

- [x] Phase 2 step 1 — FIX 1 (lost-search adaptive backoff): implemented, proven,
      documented (implementation-results.md §Fix 1). Real-time drops −70% in the repro;
      dataset 215431 dev0 fix rate 15%→79% (92.5% of the new fixes verified on real
      blobs within 1 cm); other datasets unchanged; ctest no new failures. Committed
      (d2d434ea4, with Fixes 2a/2b/2c/2d).
- [~] Phase 2 step 2 — FIX 2 (recovery of the 49% oracle bucket), diagnosis complete:
      - Target measured on the worst dataset (215431, 321 recoverable loss exposures,
        oracle-proven right pose from ≥4 visible LEDs):
      - PRIOR IS GOOD: gyro-corrected prior rotation 5.7° median / 9.3° p90 vs truth
        (0% beyond the 55° search turn gate); prior position 12.6 cm median. Measured
        with temporary CT_PRIOR_LOG instrumentation (native convention, no conversion
        assumptions).
      - BLOCKER A (proven, fixable now): the 35° IMU-up gravity gate rejects hundreds
        of true per-camera search candidates — cumulative "IMU up" turn-downs of
        176–525 per found-again event in baseline logs, ~0 with the gate at 90°.
        Cause is documented in the driver itself (pssense_optical_tilt comment): the
        3DoF fusion's tilt drifts 13–47° in play and the optical correction only holds
        while tracked, so during a loss the up estimate is stale and the gate vetoes
        correct poses. A/B at 90° on 215431: +344 fixes (dev0 +14.5%, dev1 +11%),
        332/344 (96.5%) verified correct by blob landing (≥6 LEDs, ≥70% expected),
        8 baseline fixes lost, common fixes unchanged (0.0 mm). The recorded CSV IMU
        quaternion is the live fusion output, so this transfers to Sam's machine.
      - BLOCKER B (measured, fix design pending): the multi-camera search never
        generates the true pose in clutter — 0/321 exposures even with the up gate
        off. Sub-causes: ~27% anchor cap (cameras with 13–20 free blobs skipped
        entirely, kMultiCameraSearchMaxBlobs=12); ~5% true 2+2 splits (no camera with
        ≥3 LEDs — a single-camera anchor triple cannot express them); the rest still
        unattributed (model LED-triple coverage vs label-based free-blob set).
      - NOT the blockers (measured): prior rotation (good), P3P range gate (0.05–15 m,
        true poses pass), IMU-file pairing (ct_replay swaps correctly, verified).
- [x] Phase 2 step 2a — FIX 2a (IMU-up gravity gate 35°→70°): implemented + proven
      (implementation-results.md §Fix 2a). Sweep {55,70,90}° × 4 datasets: net +658/
      +859/+1122 fixes; new fixes 1.4–2.4 cm from the trajectory (the 12 blob-landing
      suspects are all ≤5.4 cm / ≤0.58 s from trajectory fixes — occlusion, not false
      locks); healthy tracking 0.0 mm at common fixes; default verified to reproduce
      the env-var sweep byte-for-byte. 90° measures better but 70° keeps margin for
      the upside-down/mirror ambiguity; hardware run decides between them.
- [x] Phase 2 step 2a follow-up: ctest after the gate change: 68/71, the same three
      pre-existing failures, no new ones. tests_joint_estimator's false-positive guard
      is in joint_estimator.hpp, which contains no gravity/gate references — the gate
      change provably cannot affect it (isolation noted for the later investigation).
- [x] Phase 2 step 2b — FIX 2b (strong-stop prior consistency): strong candidates now
      stop the multi-camera search only within the refine's 25° turn limit
      (implementation-results.md §Fix 2b). Measured: strong stops 121→40 on 215431;
      60/80 recoverable exposures with candidates now have one within 3 cm of truth
      (median 1.4 cm), 58/60 fixed within 0.15 s; net +55 unique fixes across the four
      datasets (200132 −3, 203924 +18, 215431 +13, 220450 +27); frame-time fix%
      +1 pp on 215431/220450 dev0; one small documented regression (200132 dev1 tail
      segment, threshold-independent); frame times flat-to-better (worst outlier
      115 ms→13.9 ms); ctest 68/71 unchanged. Note: an earlier "0/321 near-true
      candidates" diagnosis was a frame-convention bug in the analysis (MCS candidate
      positions are OpenCV-world, oracle OpenXR-world) — corrected with the fix.
- [x] Phase 2 status measurement: re-oracle on the current build (oracle2.py, gaps to
      20 s). Remaining loss time: ~30% still oracle-recoverable (~17 s over the four
      datasets), ~50% barely/nothing visible (LED-sync/occlusion/out-of-view), ~20%
      spots-but-no-pose-fits. 200132's low fix% is mostly an invisible session tail
      (both devices, +12 s of 23.2 s, ~2 blobs/frame — identical in every build).
      implementation-results.md §Phase 2 status.
- [x] Phase 2 step 2c/2d — FIX 2c/2d (search upright-gate convention): the two
      search-side up-checks (multi-cam MCS gate; single-cam IMU-up check in
      correspondence_search.c, both call sites) computed a camera-frame form that
      applied the OpenCV/OpenXR flip inconsistently — they were derived to match
      passesImuChecks and didn't. Both now compute the acceptance-equivalent device-
      frame form −(R^T @ up_in_camera)·(F @ imu_up) (implementation-results.md
      §Fix 2c/2d). Proven: net +643 vs cur (673 new / 30 lost), frame% equals the
      nogate upper bound on EVERY device (200132 100/91 — dev1 57→91; 203924 97/94;
      215431 83/84; 220450 86/81), capturing 100% of the nogate-new fixes with the
      gate still on; 96.9% blob-verified (all suspects on-trajectory, 1.9–3.8 cm);
      0 new jumps (215431 dev1's 0.10 m is pre-existing); 180° flip still rejected
      (−0.83 vs 0.342); ctest 68/71 unchanged. Dissections: 220450 dev0 ts
      33774098015486 (13 of 19 near-fix solutions died at upright, true pose accepted
      at 7.5° by passesImuChecks) and 200132 dev1 ts 26374142147013 (nogate's fix
      comes from the slow single-cam deep search — MCS refine turns it down in both
      builds, joint estimator excluded via T_CONSTELLATION_JOINT=0 identical replay).
- [x] Re-measure remaining recoverable loss time on the fix2d build (oracle2 +
      categorize_fix2d.py; fresh deterministic traces): recoverable pool shrank
      19.5 s → 8.8 s (blob-fit criterion; 12.1 → 7.6 s near-truth); 200132 fully
      exhausted (0.0 s recoverable — remaining 0.9 s is 100% invisible-tail).
      **Tracker-side ceiling: ~92.3%** (315 s device window, 48.2 s loss, only
      8.8 s oracle-recoverable → ≤ +2.8 pp over the current 89.5% mean). ≥95% on
      these sessions requires capture-side work (Fix 2e: LED-sync/edge-of-view/
      near-field), not search/acceptance. implementation-results.md §Phase 2 status
      after Fix 2c/2d.
- [x] Decision (Sam): commit the fixes (done, d2d434ea4), then Phase 4 / Fix 3;
      Fix 2e capture-side work parked for later; leftover gate-margin fixes optional.
- [x] Phase 4 / Fix 3 (velocity half) — stale-velocity guard: implemented + proven
      (implementation-results.md §Fix 3 velocity half). Bound the predicted/reported
      velocity to 10 m/s (the existing seed bound, a physical limit) at the tracker's two
      consumption points, covering BOTH the joint and fusion sources. Engages (fired
      10,055× with the bound temporarily dropped to 1.0 m/s, capping the observed 4.2 m/s
      max); no regression (all four Dec 13 datasets byte-identical at the real 10.0 bound —
      Dec 13 velocities never exceed ~4.2 m/s); ctest no new failures. The 385 m/s defect
      (Sam's logs, after a 135 s loss) is now capped at the source. Committed locally.
- [ ] Investigate the failing tests_joint_estimator (false-positive guard) — must not
      regress further when the up gate changes.

## Remaining work

- [~] Phase 4 — recovery smoothness (snap reduction) and stale-velocity guard. Velocity
      guard DONE (source clamp, proven); snap OPEN — needs a measurement harness first
      (implementation-results.md §Fix 3). Next: the snap.
- [ ] Phase 5 — validation: ctest, replay A/B (baseline vs improved), calib_sim
      scenarios, hardware run on Sam's machine (AMD GPU, offline).
- [ ] Parked: Fix 2e capture-side (LED-sync/edge-of-view/near-field) — needs driver
      work + hardware; the only path past the ~92.3% tracker-side ceiling.
- [ ] Phase 1 leftover: IMU-up gate calibration (needs a candidate-dump mode in
      ct_replay for calibrate.py; not present in current ct_replay).
- [ ] Docs: project-architecture.md, tracking-pipeline.md, log-analysis-guide.md,
      simulation-design.md, hardware-validation.md (plan.md, PROGRESS.md,
      baseline-results.md, implementation-results.md done).

## Tests run / results

- ctest (baseline, no code changed): 68/71 pass; failures listed above.
- ctest (after Fixes 1+2a+2b+2c+2d, commit d2d434ea4): 68/71 — the same three
  pre-existing failures (tests_ovrn_camera, tests_psvr2_hand_interaction,
  tests_joint_estimator), no new ones.
- ct_replay baseline + oracle on the four Dec 13 datasets: numbers in baseline-results.md.
- ct_replay after the fixes: frame% 70.6 → 89.5 mean (per-fix proofs in
  implementation-results.md); cleanup verified passive (fixes byte-identical on all four).
- ct_replay after the Fix 3 velocity clamp: all four datasets byte-identical (the clamp
  only engages above 10 m/s; Dec 13 max is ~4.2 m/s); engagement proven with the bound
  temporarily dropped to 1.0 m/s (10,055 triggers). ctest: no new failures.

## Blockers

- PSVR2 hardware not attached to this machine (needed for Phase 5 hardware validation).
- Sam's Dec 15–17 failure sessions have no recorded camera datasets; exact replay of
  those sessions needs a RECORD_DATASET capture on his machine (or the failure patterns
  reproduced via calib_sim/losscheck scenarios instead).

## Next concrete action

- [x] Commit: Fixes 1 + 2a + 2b + 2c + 2d committed locally (d2d434ea4, not pushed);
      TEMP instrumentation removed beforehand and verified passive (fixes byte-identical
      on all four datasets), ctest 68/71 unchanged.
- Phase 4 / Fix 3: velocity guard DONE (source clamp, committed locally). NEXT is the
  recovery snap (16 cm median / 92 cm p90 re-acquisition pops) — the other half of Fix 3,
  measured in Sam's live logs (baseline-results.md §4). Per the proof rule, build the
  measurement harness FIRST (`.solves` fusion-state dumps + predict_bench re-pointed at the
  Dec 13 datasets) before touching pssense_hold.h.
- Parked (per Sam): Fix 2e capture-side work (LED-sync "dark in plain view", edge-of-view,
  near-field) — the only path past the ~92.3% tracker-side ceiling on these datasets;
  needs driver-side work + the PSVR2 attached.
- Optional leftovers if % work resumes (bounded by the 8.8 s oracle-recoverable pool,
  ≤ +2.8 pp): facing grazing margin, range CLOSEST_ACCEPTABLE_POSE_M depth gate at
  grazing angles, pre-check starvation, far-few-light around-last-seen sphere — each
  A/B-proven against fix2d-*.
- Sam's Dec 15–17 failure sessions still unrecorded: a RECORD_DATASET capture on his
  machine would confirm whether their mechanism matches these datasets.
## Dec 18 live audit + non-capture-side gap closure (2026-12-18)

- Sam's Dec 18 run (build `8a7e7658e`, Gorilla Tag): steady-state tracking left 92.6% /
  right 93.9% (overall 88.9/89.8). The joint model is LIVE for him (head-rig calibration
  saved + settled), so his ~20 cm median snap is the model-on residual; the Dec 13 replays
  (model off) are not his baseline. Full audit in implementation-results.md §"Dec 18 live
  audit".
- Gap audit of the Dec 18 logs: LED visibility ("fewer than 2 LEDs matched" = 68% of
  turn-downs) and near-field blob rejection dominate → both capture-side (Fix 2e). The
  non-capture-side gaps were each investigated:
  - **Gap 6 keyframe "is full" — dedup ATTEMPTED then REVERTED.** A per-camera dedup was landed
    (`a65f3fff0`) on the reading that a re-delivered sample was corrupting the keyframe. The
    2026-12-18 15:38 fast-motion recording (first with near-field content) disproved it: a pose
    comparison showed all 35 "re-deliveries" were *distinct* multi-solve observations (0.11–36 cm
    apart, quat dot down to −0.87), and dropping them hurt (dev1 47%→44%, bad fixes 14→17). Reverted
    to `8a7e7658e`; release already handles the overflow safely. The real fix is at the source
    (push only the best pose per camera per sample) — an open follow-up, not a safe dedup.
  - **Gap 2 blob threshold — NOT a gap.** 48 px limit + 160 px near-field exception are tuned
    and proven (sunny replay 73%→78%); datasets have zero blobs >48 px; the 817 K drops are
    sun patches / out-of-focus close LEDs. Left alone.
  - **Gap 3 IMU gaps — BT transport level.** Read loop already optimized; fusion/hold integrate
    by timestamp. Polling-rate change risky + untestable in sim. Left alone.
  - **Gap 4b reconnect thrash — expected.** Controllers moved during the outage (no IMU while
    disconnected); LED sync restarts by design. Not a provable software gap. Left alone.
  - **Gap 5 camera drops — performance.** Replay is single-threaded (drop paths never run);
    deepening queues adds latency without fixing throughput. Left alone.
- Build/verify: `ninja -C monado/build constellation`, `MONADO_SRC=$PWD/monado
  MONADO_BUILD_DIR=$PWD/monado/build ctreplay/build.sh`; ct_replay A/B on the four Dec 13
  datasets; ctest.

## Corrections landed (2026-12-18): metric discipline + validation protocol

Two process fixes after the Dec 18 15:38 fast-motion recording exposed them (details in
implementation-results.md §"Corrections"):

- **Metric discipline.** The "47%" I quoted for the right hand was the model-OFF optical
  fix rate, not tracking. Model-on replay = 86%, live tracked-time = 93.5%. Rule: tracking
  baselines are model-on replay (`T_CONSTELLATION_JOINT=2`) or live logs; model-off optical
  fix rate is a diagnostic, never "the tracking rate". Corrected model-on baselines recorded
  for all five datasets (calm mean 93.1%, dynamic 153816 = 93/86).
- **Validation protocol.** The dedup was "proven" on calm data + code reading and was wrong.
  Rule: the Dec 18 recording is the standing dynamic test case (copied to psvr2-test/logs);
  a tracker change is proven only if model-on A/B holds on BOTH calm and dynamic sets (fix%
  not down, bad fixes not up, jumps not up). Suite: psvr2-test/ctreplay/validate-tracking.sh.
- Net code state: the dedup is reverted (tree == 8a7e7658e behaviour for fusion); no new
  code change was landed under these corrections — they are process + tooling + docs.
