# UmeTrack PSVR2 Hand-Tracking Prototype — Implementation Plan

- **Date:** 2026-12-21
- **Status:** DRAFT — awaiting partner approval. Nothing in this plan is built yet.
- **Scope:** The gated prototype effort (Phase 0 environment spike → Phase 1 offline prototype on `session-1`). Phase 2 (in-driver) and Phase 3 (production) are outlined but **not** authorized by this plan.
- **Companion record:** `reports/UmeTrack-PSVR2-hand-tracking-feasibility.md` (the feasibility report) and the four source notes in `research_notes/UmeTrack PSVR2 hand tracking feasibility/`.
- **Licence note:** This plan covers work on a **non-commercial** project. UmeTrack is CC BY-NC 4.0; see §7 (Gate L) and §9.

---

## 1. Intent and why

The partner's lived problem is that **fingers, not hands, were not tracking** in the 20:03 live test, which ran the `mediapipe` ht_profile whose left-hand/finger landmarks are weak (left hand ~34% valid). The UmeTrack feasibility investigation concluded:

> **Conditional GO for the gated offline prototype on session-1; NO-GO for any production swap** until UmeTrack is objectively demonstrated superior on recorded footage.

This plan is the **prototype effort**. Its purpose is to answer, with numbers from the partner's own recorded data, whether UmeTrack can deliver better / more stable / lower-latency **finger-level** 3D hand pose than the existing Mercury/MediaPipe stack — **without touching production**. The governing principle throughout: **preserve all existing tracking functionality until a replacement is objectively demonstrated to be superior.**

## 2. Goals, non-goals, anti-goals

**Goals**
- Prove the toolchain can run UmeTrack on the RTX 5080 (Gate R) — the cheapest kill-shot.
- Build an **isolated** offline prototype that runs UmeTrack over `session-1.pv2c` and produces 3D hand/finger pose.
- Reuse the **existing PSVR2 camera calibration** (never re-derive) via pre-rectification → `NoDistortion`.
- Produce the three dataset-grounded calibration artifacts **C1/C2/C3** and both simulation tracks on session-1 (**Gate D**).
- Score UmeTrack against the Mercury/MediaPipe baseline on the eight metric families, **per hand**, and issue a go/no-go.

**Non-goals**
- No production code changes; no driver edits; no changes to the Mercury/MediaPipe path.
- No gesture changes (UmeTrack is pose-only; MediaPipe gestures stay untouched — hybrid D).
- No model replacement, no re-licensing, no dataset rebalancing.
- No default-profile flip (that is a Phase 3 decision requiring fresh recordings).

**Anti-goals** (a failure even if it technically works)
- Fabricating any benchmark number, latency, or accuracy figure.
- Touching the finetune `.venv` (`psvr2-test/hands/finetune/.venv`).
- Letting any CC BY-NC material enter `monado-service` or the distributed driver.
- Silently loosening thresholds to make a score pass.
- Regressing existing tracking or the found-hand rates.

## 3. Constraints (hard)

**Partner requirements (carried from the investigation):**
- **R1 — Activation switch.** UmeTrack must sit behind its own switch, default OFF, opt-in, standalone process, clean fallback; the production path is never altered unless explicitly enabled. (Validated here as design + acceptance tests; implemented in Phase 2.)
- **R2 — Calibration reuse.** Setup must reuse the existing factory `SIE` calibration (intrinsics + `T_DISTORTION_PSVR2` + extrinsics) via pre-rectification → `NoDistortion`; never a generic/guessed camera model.
- **R3 — Dataset-grounded plan.** Every phase includes calibration AND simulation on `session-1.pv2c` (11.2 GB, recorded 2026-12-21 16:34, the only recording). This is Gate D.
- **R4 — Hybrid D.** Recommended target is UmeTrack pose-only + existing MediaPipe gestures (wiring a, parallel).
- **R5 — Non-commercial licensing.** CC BY-NC 4.0 permits integration for this non-commercial project, with conditions (§7, §9).

**Project constraints:**
- Preserve all existing tracking; investigation-first; no production changes until Gate D passes **and** the maintainer approves.
- **Prove with numbers; never invent measurements.**
- Do not touch the finetune `.venv`; never replace the vendored model silently; preserve MediaPipe/Mercury fallback; no dataset rebalancing; do not hand-loosen thresholds.
- **CPU-only BY DESIGN (accessibility) — a design principle, not just a temporary constraint.** Partner decision: keep *all* hand tracking on CPU so the driver works on **any hardware regardless of GPU** ("so people with any GPU can use it"). This matches production — the driver **already** runs Mercury + MediaPipe inference on **CPU** via ONNX Runtime's CPU execution provider (`onnx_wrapper.cpp`: `CreateCpuMemoryInfo`/`OrtArenaAllocator`, `SetIntraOpNumThreads`, and **no** CUDA/GPU execution provider anywhere in the hand-tracking path). So UmeTrack — prototype *and* any future in-driver integration — must run on **CPU**. Consequences:
  - **(a)** GPU/RTX-5080 performance (report §6) and the CUDA/TensorRT deployment path are **not** the shipping target; **CPU inference is**. This *simplifies* deployment — no sm_120 / cu128 / PyTorch3D-GPU-rebuild problems (Phase 0 already runs the model on CPU).
  - **(b)** The metric that matters is **CPU latency + quality**, not GPU. Phase 0 measured ~13 ms/frame for one 2-view sample on 24 threads.
  - **(c)** Whether UmeTrack is fast enough **on CPU for real-time two-hand tracking** (both hands, every frame, at the display rate) is a **Phase 2 validation item** — the offline prototype (Phase 1) has no real-time budget, so it is not blocked by this, but production would be if CPU inference can't keep up.
  - I will **not** occupy or use the GPU for the prototype, calibration, or simulation.

## 4. Environment reality (verified by recon, 2026-12-21)

| Item | Finding | Implication |
|---|---|---|
| GPU | RTX 5080, sm_120, 16 GB, driver 620.85.02 — **present but BLOCKED/RESERVED** | **Do NOT occupy.** Reserved for the partner's test. All work is CPU. |
| CUDA toolkit | 13.5 (V13.5.79) | **Not used** — CPU-only path; do not initialize CUDA. |
| Python | system **3.14.10** | **Too new for PyTorch wheels** — must provision Python 3.11/3.12. |
| Env tooling | **uv 0.14.0** available; no conda/pyenv | Use `uv` to create an isolated Python 3.12 venv. |
| UmeTrack repo | cloned at `/tmp/opencode/UmeTrack` **with** `pretrained_models/pretrained_weights.torch` (32 MB) | `/tmp` is volatile tmpfs → **re-clone / pin to a stable path** (commit `e263ec0`). |
| Finetune venv | `psvr2-test/hands/finetune/.venv` | **Do NOT touch.** New isolated env only. |
| Replay tooling | `pv2c_frames.py`, `extract_stereo_calib.py`, `score_prompts.py`, `rectify_probe.cpp`, `hand_replay.cpp`, `driver_ht_replay` all present; `build_hand_sim.sh` present (hand_sim binary not yet built) | All Gate D tooling is real; hand_sim must be built first. |
| session-1 assets | `session-1.pv2c` (11.2 GB), `prompts.csv`, `gold.jsonl`, `dataset.jsonl`, `dump.bin` (1.8 GB), **1,486** gold crops | Complete for Gate D. |
| Calibration cache | `~/.config/monado/psvr2-calibration-16111237000976.bin` (session-1 headset) | R2 reuse source is present. |
| Disk | 69 GB free on `/home` | Adequate for prototype + extracted crops. |

**The honest risk:** the GPU is ready, but the **software stack is the unverified part** — Python 3.14 is an obstacle, and the cu118→cu128/PyTorch-≥2.7 upgrade plus the **PyTorch3D source rebuild** and **ONNX export** are exactly the items the report marked "feasible but unverified." That is why Phase 0 is a spike, not a formality.

## 5. Approaches considered (and the pick)

The high-level architecture (hybrid D vs full-replace vs parallel-fusion) was settled in the feasibility report (hybrid D wins). The open **how** decisions for this prototype are:

1. **Sequence — Phase 0 spike first vs. build the adapter directly.**
   - *Spike first (picked):* verify UmeTrack loads + runs a forward pass on the 5080 in an isolated env **before** writing any adapter. Trade-off: delays the "real" prototype by a few steps, but the report flags the runtime as the least-verified link; if the env can't run the model, the adapter is moot. Cheapest kill-shot first.
   - *Adapter first (rejected):* faster to a demo, but risks building on a stack that can't run.

2. **Environment provisioning — `uv` venv vs conda vs system Python.**
   - *`uv` + Python 3.12 (picked):* uv is installed, fast, reproducible, and sidesteps the system Python 3.14 problem. Isolated venv outside the repo; finetune venv untouched.
   - *System Python 3.14 (rejected):* no PyTorch wheels.

3. **Prototype location — isolated dir vs inside `psvr2-test/hands/`.**
   - *New isolated dir `Monado/umetrack-prototype/` (picked, provisional):* keeps the experiment fully separate from production and from the finetune venv; easy to discard. Reuses `psvr2-test/hands/` tooling by path (read-only). *Location is my call — override if you prefer it under `psvr2-test/`.*

4. **Repo handling — pin + vendor snapshot.** UmeTrack is archived (single commit `e263ec0`, April 2023). Pin the exact commit and vendor a snapshot for reproducibility (the `/tmp` clone is volatile).

## 6. Detailed phases

### Phase 0 — Environment / feasibility spike (Gate R, CPU) — *isolated, no production changes, NO GPU*
Goal: prove the released weights run on **CPU**. **Any failure here is a stop-and-report, not a workaround.** The GPU is **not touched** (reserved for the partner's test).

- **0.1** Create isolated prototype dir + `uv` venv with **Python 3.12** (system 3.14 has no PyTorch wheels).
- **0.2** Install **PyTorch (CPU) wheels**; assert `import torch` works. Do **not** initialize CUDA — the run is CPU-only by constraint.
- **0.3** Install **PyTorch3D** and verify `import pytorch3d` + `so3_exp_map` run on **CPU** tensors (the only symbol UmeTrack's skinning uses). **Risk:** PyTorch3D CPU support is shaky; if `so3_exp_map` fails on CPU, fall back to a small pure-PyTorch reimplementation (a simple SO3 exponential map) and record which path works.
- **0.4** Clone UmeTrack **@ `e263ec0`** + weights to the stable prototype path (not `/tmp`); record the commit hash.
- **0.5** Load `pretrained_weights.torch`; run **one forward pass on CPU** on a real 2-view input (start from a session-1 frame pair). Record: does it run, **CPU wall-time per frame**, peak RAM.
- **0.6** *(Optional)* Prototype an **ONNX export** + CPU (ONNX Runtime CPU) fidelity check. GPU/TensorRT export is **deferred** (GPU reserved).

**Gate R pass (CPU):** weights load, a CPU forward pass runs, PyTorch3D/skinning resolves (native or pure-PyTorch fallback), RAM is sane.
**Deliverable:** the isolated CPU env + a logged "it runs on CPU" result (per-frame time, RAM) + the pinned commit + the PyTorch3D path decision.

### Phase 1 — Offline prototype on session-1 (Gate D) — *isolated, no production changes*
Goal: score UmeTrack's finger pose against the baseline on the partner's own recording.

- **1.0** Build `hand_sim` (`build_hand_sim.sh`) — prerequisite for the baseline task-scoring track.
- **1.1 Baseline pass (Mercury/MediaPipe).** Run `driver_ht_replay session-1.pv2c psvr2-calibration-16111237000976.bin` (real-time, 11 ms cadence → active share, wrist, CPU) **and** `hand_sim session-1.pv2c <calib> vrhandlog.csv out.csv` (full stack + session head poses → per-frame validity/world poses → `score_prompts.py` vs `prompts.csv`). Capture the **profile-F baseline** (existing local measurements: tracking L 99% / R 98%, pinch 5/6 & 5/6, fist 2/2 & 2/2) and record the Mercury/MediaPipe **tracks that seed UmeTrack's crops**.
- **1.2 Frame extraction.** `pv2c_frames.py` extracts the bottom pair (cams 0,1) at the 21 prompt timestamps; exclude the torn tail record (both tracks).
- **1.3 Pre-rectification (R2 bridge).** Rectify each fisheye frame to a virtual **pinhole** crop using Monado's existing `T_DISTORTION_PSVR2` / `build_unwarp` machinery (serial `16111237000976`), then declare the result `NoDistortion`. Right-hand crops x-mirrored with the mirror baked into the extrinsics. **Reuse the calibration; do not re-fit.**
- **1.4 C3 first — axis/handedness.** Before any UmeTrack output is read as metric 3D, settle the **undocumented y-direction/handedness** empirically via `rectify_probe.cpp` on session-1 frames (project known 3D points through UmeTrack's eye-space projection, compare sign conventions). Record the settled axis-conversion matrix as **C3**.
- **1.5 Run UmeTrack.** Seed crops from the 1.1 baseline tracks; run **both skeleton modes** (known + unknown/`skel_scales`); surface the hidden `landmark_uncertainty_sigmas`.
- **1.6 C1 — hand-size / skeleton-scale.** Convert Mercury's `hg_hand_size_learn` (wrist→middle-knuckle, meters, median of both-cameras-agreeing frames) and UmeTrack's `skel_scales` to **one comparable physical quantity**; cross-check against `gold.jsonl` `metric_points`/`landmarks`.
- **1.7 C2 — camera-projection validation.** Project `gold.jsonl` landmarks through the pre-rectification chain and measure **reprojection error against the 1,486 agent-reviewed gold crops** — validating "the right starting calibration and orientation" on real footage.
- **1.8 Score vs baseline.** Eight metric families (§8), **per hand, left/right separately** (right is a mirror artifact). UmeTrack measured **raw and through Mercury's hold/gate/glide** path.
- **1.9 Switch acceptance tests (R1 logic, validated here).** (1) default-off replay reproduces the profile-F scores exactly; (2) switch-on run produces + scores UmeTrack poses; (3) kill-test fallback — UmeTrack side killed/absent mid-run ⇒ replay continues on Mercury, no crash, hands transition through hold/glide; (4) the harness log states the active mode in both states.

**Gate D (Phase 1) go/no-go — ALL must hold:**
- **(i)** No task-success regression vs profile F: pinch ≥ 5/6, fist 2/2, found-hand ≥ 98% L / ≥ 96% R (floor).
- **(ii)** Beats profile F on **finger-specific** metrics: S3/S4 jump rate, fingertip jitter, reprojection error.
- **(iii)** Fits the latency budget: mean + p95 delivery latency ≤ current pipeline + one frame at the 11 ms cadence.
- Plus C1/C2/C3 produced and within tolerance, and the four switch acceptance tests pass.

**Any failure → stop; findings still feed the report.** No production work begins.

### Gate D acceptance bar — partner-set, 2026-12-21

**Two independent gates, BOTH must hold** (partner, verbatim: *"There are two bars 95% accuracy
and beat the previous model"*):

1. **≥95% accuracy in the simulation tests** (A1–A3 below), and
2. **beat the previous model** — the Mercury/MediaPipe baseline on the same session-1 data
   (A5 below), via the calibration fine-tuning loop.

### Bar 1 — ≥95% accuracy in simulation tests (partner-set, 2026-12-21)

Partner decision: "perfect" calibration is not the bar; **≥95% accuracy in the simulation
tests** is. Definitions fixed **before** measurement so no threshold or denominator can be
tuned after the fact. All run on `session-1.pv2c` + `gold.jsonl` (1,486 records), CPU-only.

- **A1 — Calibration/landmark accuracy (C2, PCK-style).** Denominator: all 21 gold landmarks ×
  1,486 records. A landmark "passes" when the projected 3D reference lands within **5 px** of the
  gold 2D landmark in 224-crop space (≈2.2% of crop width, ≈5 mm at hand scale).
  **Gate: ≥95% pass.** Two references, reported separately so calibration error and model error
  cannot be confused:
  - **A1a** — 3D = stereo-Mercury baseline joints (`joints.csv`, head frame, m): tests the
    calibration chain + crop mapping.
  - **A1b** — 3D = UmeTrack landmarks (adapter output): tests calibration + crop mapping +
    UmeTrack end-to-end. The A1b−A1a gap isolates UmeTrack's own contribution.
  Reported regardless of pass/fail: median and p95 error in px, plus the PCK curve at
  2/5/10/20 px (the full distribution, so one threshold can't hide the shape).
- **A2 — Handedness (C3).** Denominator: frames where both hands are valid in the baseline.
  A frame "passes" when UmeTrack's left-only prediction + x-mirror convention yields the correct
  left/right assignment (settled empirically against gold/driver handedness, not assumed).
  **Gate: ≥95% correct.**
- **A3 — Gesture simulation accuracy.** Prompted windows from `prompts.csv`, scored from the
  replay's `gestures.csv`. Reported under **both** denominators, pre-stated: per-prompt-segment
  (12 segments → one miss = 8.3%, coarse) and per-query (every 11 ms query inside a prompt
  window, correct category on the correct hand). **Gate: ≥95% per-query**; per-segment reported
  alongside. Note: the existing profile-F baseline measured pinch 5/6 segments — if the
  per-segment reading is the intended one, that historical miss counts against the bar too.
- **A4 — Tracking availability (reported, not an accuracy gate).** Share of frames where UmeTrack
  produces a finite 21-landmark pose while the baseline had a valid hand; floor per Gate D(i)
  (found-hand ≥98% L / ≥96% R).

**No-fudge clause:** thresholds and denominators above are fixed as of 2026-12-21. A metric below
bar is reported as **FAIL** with diagnosis (A1a vs A1b separates calibration from model error).
No re-tuning, no denominator shopping, no silent exclusion of weak frames — the weak-regime
records (presence <0.9 or handedness <0.5) stay in the denominator.

### A5 — Comparative bar: beat the Mercury baseline via calibration fine-tuning
(partner-set, 2026-12-21, second directive: *"we must continue fine tuning calibration until it
beats the baseline performance from our mercury hand tracking model"*)

- **Comparison target:** the Mercury/MediaPipe profile-F baseline **on the same session-1 data,
  same metrics, per hand** — never against a remembered number.
- **Finger-specific metrics to beat** (Gate D(ii)): C2 reprojection error (PCK), fingertip
  jitter, S3/S4 jump rate — plus the ≥95% bars (A1–A3) and the no-regression floors (Gate D(i)).
- **Calibration fine-tuning loop** (partner-authorized; for this prototype it **supersedes** the
  earlier "reuse the calibration; do not re-fit" default of §1.3 — still never a generic
  re-derived model: every iteration starts from this headset's factory `SIE` block). Partner,
  verbatim: *"we smartly follow a recursive improvement calibration loop until we achieve our
  goal"* — the loop is **recursive**: each iteration's decomposition (A1a vs A1b, per-parameter
  sensitivity) picks the next refinement target; refine → re-validate (time-split) → repeat
  until both bars hold or the iteration budget is exhausted (then an honest NO-GO with numbers).
  1. Measure C2 (A1a/A1b) + baseline fingerprint metrics on session-1.
  2. Below bar → refine calibration by bundle adjustment on dataset-grounded observations, in
     increasing order of freedom, each only if the previous is insufficient:
     **F1** extrinsics-only (intrinsics + distortion frozen) → **F2** + intrinsics
     (fx/fy/cx/cy) → **F3** + distortion coefficients.
  3. Every fit uses a **time-split** of session-1 (fit on earlier frames, validate on later
     frames); every iteration is logged with before/after numbers, per hand.
  4. Loop ends when validation numbers beat the baseline on all finger-specific metrics **and**
     hold the ≥95% bars; or when the iteration budget is exhausted → honest NO-GO report with the
     A1a/A1b decomposition (it says whether calibration or the model is the bottleneck).
- **Overfitting caveat (stated once, held throughout):** session-1 is the only recording and has
  **no held-out round**. Time-split holdout within one session is the best available validation;
  fine-tuned calibration values must **not** ship to production without a fresh held-out
  recording (Phase 3 requirement, unchanged).

**Deliverable:** scored comparison (8 families × 2 hands) + C1/C2/C3 artifacts + a written go/no-go recommendation.

### Phase 2 — In-driver hybrid (shadow first) — *dev branch, gated; OUT OF SCOPE for this plan*
Outline only, executed **only if** Phase 1 passes and the maintainer approves: add `PSVR2_HT_PROFILE=umetrack` + `PSVR2_UMETRACK` opt-in (and `PSVR2_UMETRACK_SHADOW`) to `select_profile`; standalone-process spawn/IPC/heartbeat (shared-memory ring vs unix socket, frame hand-off, heartbeat timeout — settled here); shadow sub-mode first; **Gate D regenerated against the in-driver build** (switch off/on A/B, kill-test fallback, and a build-artifact check confirming **no NC material in `monado-service`** or its loaded libraries).

### Phase 3 — Production — *only if Gate L resolved by the maintainer; OUT OF SCOPE*
Outline only: A/B on **fresh guided recordings** (60 Hz, held-out), scored per MODEL_COMBOS conventions; default-profile flip only via the established flip rule ("real footage decides every default flip"); permanent `PSVR2_HT_PROFILE=mercury` rollback; switch stays opt-in for any distributable build.

## 7. Gates and go/no-go (summary)

| Gate | What it checks | When | Status today |
|---|---|---|---|
| **L — Licensing** | Non-commercial ⇒ CC BY-NC permitted; maintainer decides whether spawning/distributing an NC process is acceptable at all | Before Phase 2 | Permitted w/ conditions; **maintainer decision open** |
| **C — Camera compatibility** | PSVR2 2-camera geometry expresses cleanly as UmeTrack pinhole intrinsics/extrinsics + crop cameras | Phase 0 | Structurally sound (report §3) |
| **R — Runtime (CPU)** | PyTorch **CPU** runs the released weights; PyTorch3D/skinning resolves (native or pure-PyTorch fallback) | **Phase 0** | **Unverified — the spike's job** |
| **D — Dataset validation** | C1/C2/C3 + both simulation tracks + switch tests on session-1 | Phase 1 (and regenerated in Phase 2) | Tooling + data verified present |

## 8. Success criteria / metrics (the eight families, per hand)

1. **3D positional accuracy** — MPJPE-style vs gold where it exists; else fingertip reprojection into both cameras, bone-length rigidity vs learned hand size, inter-camera disagreement.
2. **Joint jitter** — velocity/jerk during scripted holds, median + p95 mm/frame (UmeTrack raw **and** through Mercury's delivery filters).
3. **Frame-to-frame continuity** — joint-displacement jumps (e.g. >12 mm fingertip jumps in calm motion).
4. **Tracking-loss frequency** — per-hand active share over in-view intervals (baseline L 99% / R 98%).
5. **Reacquisition time** — frames from re-entry to a valid displayed track.
6. **Pinch / task success** — `score_prompts.py` (pinch→trigger, fist→grip, dashboard→system, false presses) + pinch-distance error vs gold.
7. **Latency** — mean + p95 of (delivery − capture); UmeTrack inference wall-time + warm-up reported separately.
8. **GPU / CPU cost** — `nvidia-smi` sampling + `driver_ht_replay` CPU report.

**Model FPS alone is explicitly rejected** as a criterion (Mercury's cost spans detection + keypoints + LM fit + gesture embedder + filtering + gating; UmeTrack's published speed is inference-only on different hardware).

## 9. Risks and honest limitations

- **session-1 coverage:** has still holds, occlusion leave/re-enter ×3/hand, fingers-behind-palm, fast moves, hands-close, dashboard-near-face, left-weighted, and index-pinch/open/fist/point per hand + 1,486 gold frames. It has **NO finger/2-finger-pinch prompts** (all pinch prompts are index–thumb) and **NO held-out round**; 30 Hz capture + torn tail; single session/user/headset. → **2-finger-pinch recall and held-out accuracy cannot be validated on session-1**; additional 60 Hz recordings (with finger/2-finger variants, individual-finger articulation, far-distance, and a fully held-out second session) are **explicit requirements** for Phase 3, not assumed coverage.
- **UmeTrack limits:** confidence hardcoded to **1.0** (uncertainty head unwired); right hand is a **mirror artifact** (score per hand, never averaged); training domain is a **4-fisheye-camera rig** vs PSVR2's 2-camera pair at different image statistics, with **no fine-tuning code released**; repo is **archived and inference-only**; **ONNX export and the PyTorch3D/cu128 rebuild are unverified**; published MPJPE (9.4–10.9 mm) is on Meta's own rig and **not transferable** as a PSVR2 accuracy claim.
- **Environment:** system Python 3.14 blocks the obvious path; the cu118 pin will not run on sm_120; ORT wheels have a documented sm_120 kernel gap (must be settled empirically).
- **Licensing:** stay non-commercial; keep CC BY-NC 4.0 + attribution; Adapted Material stays CC BY-NC; label the project **"free + source-available + non-commercial," not OSI open source**; standalone process contains NC terms to one process; archived repos ⇒ the project owns all maintenance (pin `e263ec0`, vendor a snapshot).

## 10. Proposed file / directory layout (isolated)

```
Monado/umetrack-prototype/          # NEW, isolated, disposable; no production code
  env/                              # uv venv (Python 3.12) + install notes; finetune venv untouched
  umetrack/                         # pinned clone @ e263ec0 + vendored weights snapshot
  scripts/                          # adapter: pv2c_frames → pre-rectify → crop-seed → UmeTrack → score
  results/                          # C1/C2/C3 artifacts, scored comparisons, logs, go/no-go
```
Read-only reuse of `psvr2-test/hands/` tooling (`pv2c_frames.py`, `extract_stereo_calib.py`, `score_prompts.py`, `rectify_probe.cpp`, `driver_ht_replay`, `build_hand_sim.sh`) and `session-1` data. **No writes** to the production driver, the finetune venv, or session-1.

## 11. Open questions / decisions needed before Phase 0

1. ~~**GPU confirmation**~~ — **RESOLVED:** the GPU is blocked and reserved for the partner's test. All prototype/calibration/simulation work is **CPU-only**; I do not occupy the GPU. GPU latency/real-time validation is deferred until the GPU is ready for the partner's test.
2. **Prototype location** — `Monado/umetrack-prototype/` (my pick) vs under `psvr2-test/`. *(My call unless you object.)*
3. **Plan file location / commit** — written here at `PSVR2-DriverKit/docs/superpowers/plans/`. **Not committed** (commits need your approval per your rules). Move/commit as you prefer.
4. **Gate L (maintainer)** — is spawning/distributing an NC process from the driver acceptable use at all? This gates Phase 2/3, not the Phase 0/1 prototype.
5. **Build hand_sim now?** — Phase 1 step 1.0 needs it; OK to build it as part of the prototype?

## 12. References

- Feasibility report: `reports/UmeTrack-PSVR2-hand-tracking-feasibility.md`
- Source notes: `research_notes/UmeTrack PSVR2 hand tracking feasibility/01..04-*.md`
- Dataset: `psvr2-test/hands/datasets/session-1/` (`session-1.pv2c`, `prompts.csv`, `gold.jsonl`, `crops/` ×1,486)
- Calibration: `~/.config/monado/psvr2-calibration-16111237000976.bin`
- UmeTrack: `github.com/facebookresearch/UmeTrack` @ `e263ec0` (CC BY-NC 4.0, archived)