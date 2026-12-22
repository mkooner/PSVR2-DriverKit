# Fine-tune results — the ship gate reads off this table

**Status:** evaluated 2026-12-21 on `session-1`; **candidate rejected — does not beat the current
model, and cannot with this dataset** (zero training signal: every target is the current model's own
recorded output). `SHIP` stays pending.

**Candidate:** `psvr2-test/hands/datasets/session-1/candidate.onnx` (local artifact beside the
dataset; the vendored model is untouched) · **Reference:** `hand_landmarks_detector.onnx` (vendored)
· **Dataset:** `session-1` (gold rows: 199) · **Replays:** none (not run — candidate failed the gold
gate)

## Run record

- **Gold review (agent, 2026-12-21):** 200 crops reviewed in batches 0-7 (`dashboard-near-face`
  120, `fast-moves` 80; expected hand `both`): **199 accept, 1 reject, 0 corrections**. Acceptance
  99.5%, rejection 0.5%. Rejected: `crops/crop_001208.png` (p=0.562, thin hand edge; ambiguous).
- **Threshold calibration:** `pseudo_conf == presence` on all 1486 rows. Gold acceptance by
  confidence bucket: <0.3: 4/4; 0.3-0.5: 2/2; 0.5-0.7: 4/5 (the one reject sits at 0.562); 0.7-0.9:
  27/27; 0.9-0.99: 116/116; >=0.99: 46/46. Acceptance does not collapse at any floor, so the
  threshold stays **0.50**: keeps 1428/1486 rows (199 gold-agent + 1229 pseudo), drops 57 pseudo +
  1 rejected. Gestures kept: pinch 51, open 10, fist 16, point 45 (54/10/16/48 before the filter).
- **Training:** `torch-onnx` backend, 1 epoch = 357 steps (all 1428 kept crops once), batch 4,
  lr 1e-5, seed 0, initialised from the vendored model; RTX 5080 via a separate CUDA env (the
  CPU-only `.venv` was not modified; contract at 4 outputs `Identity/Identity_1/Identity_2/
  Identity_3`, opset 18, CPU ORT verified). Pre-update loss ~2e-5; 30-step trial drifted 0.90 px,
  the 1-epoch candidate drifted 2.70 px (below).

## Gold-set metrics (agent-reviewed gold)

| Metric | Current | Candidate | Notes |
|---|---|---|---|
| Gold mean landmark error | 0.0000 px | 2.6991 px | candidate vs gold targets (x/y); current = source of the self-labels |
| Worst-3 landmarks | — | #4 (4.93 px), #3 (4.19 px), #20 (3.89 px) | per-landmark mean, px |
| Mean z-difference | 0.0000 | 1.4954 | reported separately from the px claim |
| Presence agreement (>= 0.5 gate) | — | 0.9849 (196/199 agree, 3 flips) | decision 5's contract |
| Handedness agreement | — | 1.0000 (199/199) | sign agreement |
| Metric-point MAE | — | 0.002686 | Identity_3 preservation |
| Held-out mean displacement | 0.0000 px | 9.5142 px over 57 rows | crops absent from training (pseudo_conf < 0.5, selection-bias guard) |

## Held-out replay metrics (the label-free arbiter)

Not run: the candidate failed the gold gate (2.70 px regression, 3 presence gate flips), so replay
was deferred. The replay rows stay unfilled until a candidate wins the gold gate.

| Metric | Current | Candidate |
|---|---|---|
| Active share — left | not run | not run |
| Active share — right | not run | not run |
| Loss rate — left | not run | not run |
| Loss rate — right | not run | not run |
| Gap count / lost s (per hand) | not run | not run |

## Sanity floor

Conversion-fidelity check on recorded images: the vendored NOTICE's pattern — landmarks within
**0.001 px** of the original model's. Measured through the backend's `save()` path (untrained
converted model, 10 gold crops, PyTorch vs exported ONNX): max abs diff Identity **0.000046 px**,
Identity_1 5.96e-08, Identity_2 3.58e-07, Identity_3 2.57e-07. Converted torch vs vendored ONNX:
max abs diff Identity **0.000046 px**. The floor holds; the candidate export is not broken — the
weights themselves drifted.

## Why the candidate regressed (root cause)

Pseudo-labels are the model's recorded outputs on the exact same crop, and the gold review accepted
all 199 crops with **0 landmark corrections**. Measured target agreement before training: gold-agent
vs current model 0.0000 px, pseudo-kept vs current model 0.0000 px, pre-update loss mean 2.2e-5.
The loss minimum is therefore the current weights; any optimizer step only moves away from it
(30 steps 0.90 px, 357 steps 2.70 px). More steps or more epochs will only increase the drift.
A useful training signal needs corrected landmarks (wrong predictions) or a different objective.

## Ship gate

- [ ] Gold mean landmark error: candidate beats current (FAIL: 2.70 px vs 0.0000 px)
- [ ] Four-output preservation: presence/handedness agreement and metric-point MAE within tolerance
      (presence 0.9849 with 3 gate flips, world MAE 0.002686 — not accepted)
- [ ] Held-out replay: no regression in active share / loss rate (not run)
- [x] Conversion-fidelity floor holds (0.000046 px max diff, measured)
- [ ] License checklist signed (`model-license-checklist.md` — Apache-2.0 derivative notices)
- [ ] Partner's go

SHIP: pending — candidate rejected (zero training signal in session-1; not shippable).
