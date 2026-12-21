# MediaPipe Model Fine-Tuning (C-Phase) — Design

**Date:** 2026-12-21 · **Status:** BUILDER-CHECKED — rulings incorporated; **pending partner review**
(two flagged questions: the GPU-rule interpretation for local CPU-only inference/replay, and the
recording location)
**Repos:** PSVR2-DriverKit (models, docs) + psvr2-test (recording/label/training tooling)
**Predecessors:** A-phase branch `2026-12-21-mediapipe-tracking-improvements` (measurement stack: harness,
knobs, footage workflow in `psvr2-test/hands/TIER2.md`); `reports/FAH hand estimation integration.md`
(scoped C1-C3 as the license-clean model-side path).

## Intent and why

The A-phase made the architecture-side improvements measurable but ships conservative defaults: the
felt change waits on footage. The largest **model-side** lever is a domain mismatch we can measure and
fix: MediaPipe's landmark model was trained on bright RGB; the PS VR2 bottom cameras are monochrome,
dark-exposed (~25/255 mean) and BC4-compressed (grounding: `hg_debug_instrumentation.hpp:69-77`,
`pv2c_frames.py`'s decode path). Fine-tuning it on our own camera crops — 21-landmark supervision,
**no MANO, no FAH/AnyHand data** — is Apache-2.0-clean (Google's model card + our vendored NOTICE)
and is the single largest model-side improvement available (FAH report, section C).

The partner's explicit ask: **a script we can run that records and labels footage**, usable for model
tuning and training when needed. The record→label→fit loop is proven in this repo by the gesture
pipeline (`GESTURES.md`); C-phase tooling extends that pattern. Revised with the partner: **the
partner never hand-reviews crops** — the AI agent reviews them (identify + judge); the partner's
role is recording sessions following the script's prompts.

## Decisions (resolved with the partner + builder-check rulings, 2026-12-21)

1. **Label ground truth: hybrid, AGENT-reviewed — no hand review** (partner, revised same day).
   The gold set is produced by **AI review of the crops**: the reviewing agent looks at each crop
   against its pseudo-label overlay and records identification (is it a hand, which hand, which pose,
   quality flags) plus a judgment (accept / reject / coarse correction). The second label source is
   **prompt-context**: the guided recording script knows which hand, pose and segment each frame came
   from, and that context is machine-verifiable against the review. Training volume comes from
   pseudo-labels above a confidence threshold calibrated on the gold. Both mechanisms the partner
   named are in scope: script-driven review workflow (the tooling prompts the reviewing session
   step-by-step) and a reusable protocol doc + thin skill wrapper.
2. **Scope: C1 first, C2-ready dataset.** C1 = the landmark model. C2 (the handedness-biased
   grayscale detector — left found 0.00-0.12 vs mirrored-right 0.59-0.99, forcing the ~1.8 ms/frame
   mirror-pass crutch) gets a trainability spike and its metadata (bbox, handedness, source) captured
   from day one; its training is a follow-on phase.
3. **Gold set: ~200 crops initially** (the partner's pick). With agent review the manual-effort
   constraint is gone: 200 is a starting target, revisited after the first calibration round. The
   gold set anchors landmark-level error and pseudo-label calibration; **pipeline-level improvement
   is measured on held-out recording replays** (A-phase tools → active share, loss rate), which need
   no labels at all.
4. *(My call)* **Tooling lives in `psvr2-test/hands/`**, extending the gesture-pipeline pattern.
5. *(My call, corrected by the builder check)* **Training backend: spike first — and the contract is
   all four model outputs, not just landmarks.** Verified in `hg_model.cpp:1358-1361`: the driver
   reads Identity (21×3 landmarks in crop pixels), Identity_1 (presence — gates the view at
   `mediapipe_presence` ≥ 0.5), Identity_2 (right-hand score — feeds the gesture embedder) and
   Identity_3 (21 hand-centred metric points — feed `compute_hand_gestures`). A candidate that
   improves landmarks but shifts presence, handedness or metric points can break view gating and
   gestures, so every backend (fine-tune in place, or re-implementation) is held to the full
   four-output contract, and Stage 5 measures its preservation. Time-boxed spike, verdict doc,
   fallback named in Approaches.
6. *(My call)* **CPU-verified pipeline, GPU-scheduled training.** Everything through dataset build,
   tooling and a small-subset train→eval smoke run is CPU-feasible; the full training run executes
   when the RTX 5080 is free or on a partner-approved machine. Environment: system Python 3.14 has
   no onnx/torch; `uv` provisions the venv (grounding).
7. *(Builder-check ruling, Q3)* **Training crops are harvested by replay, with a debug-only dump
   hook — never re-implemented.** The driver's crop is not a box crop: stereographic projection from
   the distortion-corrected view, fingers-up rotation from the previous frame's landmarks, `box_fac`
   2.0, 1st-99th-percentile contrast stretch (measured 2026-11-24: "the dim left hand was rejected
   more, 51-52% vs 35%"), tone mapping, gray replicated to 3 channels (`hg_model.cpp:1295-1354`).
   Rebuilding that outside the driver risks training toward a distribution inference never sees —
   the exact failure this effort exists to fix. Instead: an **env-gated, debug-only hook** in the
   MediaPipe path dumps the exact model input (uint8 crop + stretch parameters, from which the float
   tensor rebuilds bit-identically) together with the model's four outputs and context (view, hand,
   presence, timestamp); `driver_ht_replay`/`hand_sim` over a `.pv2c` produces the dataset. Training
   distribution == inference distribution **by construction** (same code path), and pseudo-labels
   come free (the dump carries the outputs on those exact inputs).
8. *(Builder-check ruling, Q5)* **Correction semantics.** `accept` → pseudo-labels are the training
   target (subject to the calibrated confidence threshold). `correct` is identification-level or
   coarse-only: handedness/pose/quality fixes, or landmark corrections when the agent can point at a
   gross error visible at crop scale (roughly > 20 px) with a rough true position — corrected
   landmarks then override the pseudo-labels as targets, provenance `gold-agent`. Fine landmark
   re-annotation is never asked of the reviewer (LLM vision is not a precision annotator); when a
   correction is not coarse-confident, the judgment is `reject` (excluded from training, counted in
   calibration statistics).
9. *(Default pending partner confirmation, Q2)* **Recording happens on this machine** (the partner
   brings the headset): two headset calibration bins live here, all tooling lives here, and no
   `.pv2c` has ever been recorded here — the record script builds the missing capability. Live
   recording needs the compositor's GPU headroom (the 5080 currently hosts the AI model), so if that
   proves impossible the **remote variant** is the documented contingency: record on the partner's
   machine, transfer, and align clocks with an offset protocol — prompt-context labels are
   `CLOCK_MONOTONIC` on both sides, which only corresponds on one machine, so the machine checks
   (decision 1) consume offset-corrected logs in that case.

## Grounding (verified this design, with sources)

- `.pv2c` decode: `pv2c_frames.py` (BC4, 256-byte header, two 1016×1016 images) — frames start from
  a working decoder. Storage: ~0.9 GB/min at the default 30 Hz (~14 GB per 15-min session; 89 GB
  free disk — about six sessions).
- Gesture loop prior art: `gesture_prompts.py` (spoken prompts), landmark extraction →
  `logs/landmarks/`, `gesture-labels.csv`, `gesture_fit.py`, `gesture_train.py` (numpy fit → C
  header). `psvr2_pinch.onnx` — "a small CNN trained on labelled PS VR2 hand crops"
  (`hg_sync.hpp:457`) — proves training on our data works; its training script is not in the repo,
  so the training pipeline is genuinely new.
- C1 target: `models/mediapipe/hand_landmarks_detector.onnx`, 10.9 MB fp32 (Apache-2.0; TFLite→ONNX
  per the NOTICE; 224 px crop, fingers-up; no per-point confidence — presence is per-crop).
  **Builder-check find (Q6):** the deployed models dir `~/.local/share/monado/hand-tracking-models/`
  is a git checkout of upstream `gitlab.freedesktop.org/monado/utilities/hand-tracking-models`; its
  `hand_landmarks_detector.full.onnx` is **md5-identical** to the vendored model (C1 target
  unambiguous), and the driver loads models from the deployed dir — the repo copy is the source of
  truth, candidates swap into the deployed dir. **The C2 target is a standalone
  `grayscale_detection_160x160.onnx` (7.3 MB) in that same repo**, so Stage 6's spike is "can this
  existing ONNX be fine-tuned", not "extract or replace a library-embedded model". The repo's other
  files (`hand_landmark_COLLABORA/MEDIAPIPE`, `palm_detection_*`, `grayscale_keypoint_*` variants)
  are **not** covered by the MediaPipe NOTICE — the legal checklist is per-file.
- Provenance (`models/mediapipe/NOTICE`): the vendored model is Google's `hand_landmarker.task`
  (float16 TFLite) converted to ONNX with 32-bit weights; outputs match the original within 0.001 px
  on recorded PS VR2 images — a ready-made conversion-fidelity pattern for Stage 5, and the NOTICE's
  original `.task` URL (verified HTTP 200, 2026-12-21) is the spike's re-source if the ONNX graph
  resists conversion.
- Crop construction + four outputs: `hg_model.cpp:1295-1399` (decision 5, 7's sources). The existing
  `MERCURY_CROP_LOG` dumps 112×112 grayscale (`hg_sync.cpp:1547`) — not the training input; the dump
  hook (decision 7) is new, debug-only.
- Toolchain (verified 2026-12-21): system Python 3.14.10 with numpy/PIL/matplotlib/pandas; **no
  onnx, onnxruntime, torch or tensorflow installed**; `uv` available; 89 GB free. Environment setup
  is Stage 0's first task.
- GPU rule (partner's standing constraint, verbatim intent): no workloads on the RTX 5080 (hosts the
  AI model, ~14.8/16.3 GB used); "do not run binaries that could initialize ONNX Runtime's CUDA
  provider." Evidence this session: grep for `ExecutionProvider` across `monado/src` hits **only the
  recolor tool** (opt-in `RECOLOR_EP=cuda`) — the hand path never requests a CUDA provider, so local
  ORT inference is CPU-only by construction (the FAH report §1.2 verified the same). But `TIER2.md`
  §3 states the rule absolutely, so **running replay/inference locally is a flagged partner question,
  not a unilateral relaxation** (see Constraints' decision gate).
- No `.pv2c` recordings exist on this machine (verified 2026-12-21); no headset currently connected.

## Constraints

- **Decision gate (partner question 1):** Stages that run ORT inference locally (Stage 0's overfit,
  Stage 2's harvest, Stage 5's evaluation) are CPU-only by construction but sit under the partner's
  absolute GPU-rule wording. The plan proceeds on this machine's CPU under the interpretation "the
  rule forbids CUDA-provider initialization, which the hand path provably never does" — **pending
  the partner's confirmation**; if they hold the absolute reading, those stages move to a GPU-free
  window or a partner-approved machine and the plan's sequencing note applies.
- **No fine-tuned weight ships from this effort** — shipping is gated on the eval win, the
  four-output preservation checks, the legal pass and the partner's go.
- No MANO supervision; no FAH/AnyHand data or weights.
- No shipping-path driver changes (decision 7's dump hook is debug-only, env-gated, off by default —
  the A-phase extraction precedent: zero behaviour change when off).
- License-clean only; per-file provenance from the upstream models repo (grounding above).
- Commits/pushes only with explicit partner approval; psvr2-test stays local; push target only
  `github.com/mkooner/PSVR2-DriverKit`.
- Full training runs are GPU-scheduled (decision 6); CPU smoke runs only.

## Review quality and its failure modes (agent-reviewed labels)

The gold set's reviewer is an AI session; four containment layers, cheapest first:

1. **Overlay-anchored judgment, not freehand annotation** (decision 8): the agent judges the
   pseudo-label against the rendered image and may reject or coarse-correct; LLM vision is never
   asked to be a precision landmark annotator.
2. **Machine checks on every judgment**: handedness vs the prompt-context log, bbox/landmark sanity,
   temporal continuity within segments, presence consistency. A judgment contradicting its own
   recording context is rejected by tooling, not by taste.
3. **Calibration is measured**: pseudo-label quality on the agent-reviewed gold is a number
   (per-landmark error, acceptance rate); the training-confidence threshold is set from it; systematic
   disagreement halts the phase (anti-goals).
4. **The final arbiter is label-free**: held-out replay metrics judge the candidate regardless of any
   label's quality.

Residual risk, named honestly: an agent review can be confidently wrong in ways the overlay hides.
Mitigation is layer 4 plus the partner's optional summary-level oversight (batch statistics,
rejection rates, disagreement samples) — never required per-crop work.

## Goals

- **G1** A **record script**: guided session (exercises + prompts, each emission logged with
  timestamp and intent) → verified `.pv2c` + session notes, with the flakiness check built in.
- **G2** A **dataset builder + agent-review tooling**: replay-harvested crops (decision 7) → C2-ready
  dataset (versioned JSONL); batch-prep + judgment collection + machine validation produce the
  ~200-crop agent-reviewed gold; provenance (`gold-agent` | `prompt-context` | `pseudo`+confidence)
  on every entry.
- **G3** A **training pipeline**: dataset → fine-tune (backend per the spike) → ONNX candidate
  holding the **four-output contract** → evaluation vs current: landmark error, presence/handedness/
  metric-point preservation, held-out replay metrics.
- **G4** A **C2 spike verdict** (the standalone `grayscale_detection_160x160.onnx`: fine-tunable or
  replace) and the **per-file legal checklist** gating any shipping.
- **G5** Everything CPU-runnable on this machine except the full training run (decision-gate caveat).

## Non-goals

- No shipping fine-tuned weights (gated follow-up decision).
- No C2 training (spike verdict informs a follow-on design).
- No MANO; no FAH/AnyHand data or weights; no GPU workloads on this machine while the 5080 hosts the
  AI model (training is GPU-scheduled or partner-machine).
- **No shipping-path driver changes**: the candidate is a file swap in the models dir; the dump hook
  (decision 7) is debug-only tooling, in scope, off by default.
- No new recording infrastructure beyond `PSVR2_RECORD_CAMERA`.

## Anti-goals

- Do **not** train toward unreviewed pseudo-labels: every training crop carries an agent judgment or
  a pseudo-confidence above the gold-calibrated threshold; systematic review-vs-pseudo disagreement
  halts the phase before GPU time is spent.
- Do **not** train on crops whose distribution differs from inference (decision 7's reason for
  existing): no box crops from raw frames, no upscaled 112 px log dumps.
- Do **not** evaluate only on crops the current model labelled well (selection bias): the gold set
  spans full recordings including weak regimes (left hand, dark, occluded).
- Do **not** replace the vendored model in place: candidates live beside it; A/B via the models dir,
  and the A-phase conservative-default rule applies to any flip.
- Do **not** let the ~200-crop gold carry pipeline-level claims (decision 3).
- Do **not** relax the partner's GPU rule unilaterally (decision gate).

## Approaches considered

1. **Hybrid: gold (agent-reviewed) + filtered pseudo-labels (CHOSEN — decision 1, partner).**
2. **Pure pseudo-labels.** Rejected: unverifiable — training toward the current model's errors cannot
   be detected.
3. **Pure manual labelling.** Rejected: slow, fatigue-prone; the partner will not hand-review (their
   words), and agent review with machine checks is the honest middle.

Crop-generation approaches (decision 7): **(a) replay harvest with a debug-only dump hook (CHOSEN)** —
distribution match by construction, pseudo-labels free, hook is tooling not product. **(b) re-
implement the view pipeline in the builder** — rejected: the mismatch risk is the whole premise.
**(c) the existing 112 px `MERCURY_CROP_LOG` dumps** — rejected: wrong resolution and missing the
224×3 training input.

Training backend (decision 5's options): **(a) fine-tune the vendored ONNX in place** (if convertible
to a trainable graph) — cheapest, keeps Google's features; unknown until the spike. **(b) re-
implement the architecture, initialise from converted weights** (fallback) — must reproduce all four
outputs. **(c) train from scratch** — rejected: data-hungry beyond what recordings provide; revisited
only if (a) and (b) both fail.

## Components (staged — each independently testable)

- **Stage 0 — environment + fine-tune feasibility spike (time-boxed).** First task: `uv` venv on a
  Python version the stack supports; install onnx/onnxruntime/torch (CPU) there. Then inspect
  `hand_landmarks_detector.onnx` (op set, convertibility, graph size, the four output names/shapes);
  attempt a minimal CPU overfit on ≤20 **synthetic** mono-dark hand crops when no recording exists
  yet (mechanics proof; the real-crop overfit rides with Stage 4's smoke run). Verdict doc: (a),
  (b), or escalate. *Why first: every later stage's shape depends on the backend.*
- **Stage 1 — record script** (`psvr2-test/hands/record_session.*`): guided exercise list
  (occlusion/reacquire, fingers-behind-palm, still hand, fast moves, left-hand-weighted segments for
  C2 coverage; gesture segments reuse `gesture_prompts.py`), launches `PSVR2_RECORD_CAMERA` capture,
  verifies the recording from the driver's own log lines (`TIER2.md` §2 checks + transfers-written
  assertion), writes session notes beside the `.pv2c`. **Every prompt emission is logged with
  timestamp and intent (hand, pose class, segment)** — the prompt-context label source and the
  machine-check reference are one artifact.
- **Stage 2 — crop dump hook + dataset builder.** The hook (decision 7): env-gated
  (`MERCURY_MP_CROP_DUMP`, default off), debug-only, in the MediaPipe path — per crop: the uint8
  crop + contrast-stretch parameters (rebuilding the exact float input), the four model outputs, and
  context (view, hand, presence, timestamp). `dataset_build.*` consumes harvests from
  `driver_ht_replay`/`hand_sim` runs: crop-selection policy (segment-aware, per-hand balanced,
  weak-regime inclusion) → versioned JSONL: `{crop_ref, landmarks[21], presence, handedness_score,
  metric_points_ref, bbox, source_recording, frame_ns, segment, prompt_intent, label, pseudo_conf}` —
  C2-ready fields from day one.
- **Stage 3 — agent review tooling + protocol.** (a) `dataset_review.*` prepares **review batches**
  (each crop rendered with its pseudo-label overlay + context sheet: segment, prompt intent, hand,
  presence, bbox) and **collects judgments** — a judgments JSONL, mechanically validated on merge
  (schema; handedness vs prompt context; bbox/landmark sanity; temporal continuity). Judgment schema:
  `{crop, is_hand, handedness, pose_class, quality_flags[], pseudo: accept|reject|correct,
  corrections?, notes}` with decision 8's semantics. (b) `REVIEW_PROTOCOL.md` — canonical procedure:
  batch order, per-field identification rules, overlay-reading rules, stop conditions. (c) A thin
  **skill wrapper** pointing at the protocol *(my call: doc canonical, skill a pointer)*.
- **Stage 4 — training pipeline** (`psvr2-test/hands/finetune/`): JSONL → train (backend per Stage 0)
  → ONNX export → **export check against the four-output contract** (names, shapes, output statistics
  ranges on gold crops vs the current model) → candidate placed beside the current model in the
  deployed models dir, never replacing it. CPU smoke run (small synthetic subset, few steps,
  shape-correctness) in scope; full run GPU-scheduled.
- **Stage 5 — evaluation**: gold-set landmark error (per-landmark + mean, px); **four-output
  preservation** (presence agreement, right-hand-score agreement, metric-point error — decision 5's
  contract); pseudo-label agreement on held-out crops absent from training; held-out `.pv2c` replay
  through `driver_ht_replay`/`hand_sim` (active share, loss rate, gesture-feature sanity); the
  NOTICE's 0.001-px conversion-fidelity pattern as the sanity floor. Results doc; the ship gate reads
  off it.
- **Stage 6 — C2 spike + legal checklist**: convertibility inspection of the deployed standalone
  `grayscale_detection_160x160.onnx` (Stage 0's tooling) → fine-tunable-or-replace verdict doc;
  per-file legal checklist from the upstream models repo (provenance of the COLLABORA/palm/keypoint
  variants, Apache-2.0 derivative-notice obligations, redistribution terms) gating any shipping.

## What ships now vs what waits

- **Now (buildable + testable without recordings):** Stages 0-4 tooling (synthetic crops for smoke
  runs), the review protocol, Stage 6 docs and inspections. The dump hook ships default-off.
- **After the partner records:** Stage 2's real harvest, the agent-review session (~200-crop gold),
  Stage 4's full training run (GPU-scheduled), Stage 5 evaluation → results doc → ship decision.
- **Decision-gate caveat:** any stage running ORT locally waits on the partner's GPU-rule
  confirmation (Constraints) or moves to a GPU-free window.

## What's left to the builder

- Stage-0 conversion tooling specifics, the time-box length, and the venv's Python version.
- The dump hook's exact placement and format (decision 7's contract: bit-identical input rebuild is
  the testable property); batch format and overlay rendering (Stage 3).
- Crop-selection policy details — measured against the gold set, not guessed.
- Pseudo-label confidence threshold — calibrated on the gold set.
- Dataset schema versioning convention beyond the listed fields.

## Resolved open questions

- Label ground truth → hybrid, agent-reviewed gold + filtered pseudo-labels; partner never hand-reviews
  crops (partner, revised 2026-12-21).
- Scope → C1 first, C2-ready dataset (partner).
- Gold-set size → ~200 initially, scaling revisited (partner + design consequence).
- Contract → all four model outputs (builder-check Q4, verified in code; decision 5).
- Crop generation → replay harvest with debug-only dump hook; re-implementation rejected
  (builder-check Q3 ruling; decision 7).
- Correction semantics → identification-level + coarse-landmark-only; corrected crops are training
  targets under decision 8's override rule (builder-check Q5 ruling).
- C2 target → the deployed standalone `grayscale_detection_160x160.onnx` (builder-check Q6 find;
  grounding updated).
- Tooling location, backend strategy, CPU/GPU split, review protocol-as-doc + skill wrapper → my
  calls (decisions 4-6), flagged for the partner's review.
- **Flagged for the partner (not blocking design/plan authorship):** (1) the GPU-rule interpretation
  for local CPU-only ORT inference/replay — evidence says the hand path provably never initializes
  CUDA, but the rule's wording is absolute; (2) recording location — local (default, decision 9) vs
  remote-with-offset-protocol, given the compositor's GPU headroom on this machine.
