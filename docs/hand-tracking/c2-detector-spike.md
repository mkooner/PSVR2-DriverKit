# C2 detector spike — can the grayscale detection model be fine-tuned?

**Date:** 2026-12-21 · **Plan:** `2026-12-21-mediapipe-model-finetuning.md` Task 9 · **Design:** decision 2 (C2-ready dataset, training is a follow-on phase)

## The target

The builder check found what the design's grounding had missed: the C2 target is **not** library-embedded.
The deployed models dir `~/.local/share/monado/hand-tracking-models/` is a git checkout of
`gitlab.freedesktop.org/monado/utilities/hand-tracking-models`, and it carries a **standalone
`grayscale_detection_160x160.onnx` (7.3 MB)** — the handedness-biased detector (left hand found in
0.00-0.12 of frames vs mirrored-right 0.59-0.99, forcing the ~1.8 ms/frame mirror-pass crutch).

Inspected facts (`finetune/inspect_model.py`): producer `pytorch 1.11.0`, opset 13, input
`inputImg [1,1,160,160]` float32, outputs `hand_exists [1,2]`, `cx [1,2]`, `cy [1,2]`, `size [1,2]`
(two-view bbox regression), 196 nodes, 1,819,344 params. Op histogram: Constant 88, Conv 51, Clip 36,
Add 10, Slice 4, Gemm 3, BatchNormalization 2, Flatten 1, Sigmoid 1 — all standard ops with
differentiable PyTorch equivalents.

## Verdict: fine-tunable — evidence, same method as the C1 spike

`onnx2torch` conversion on CPU (script re-runnable; 2026-12-21):

- `onnx.checker.check_model`: OK.
- Converted module vs ORT reference on the same input: max |Δ| = **5.4e-07** across all four outputs
  (hand_exists 2.0e-08, cx 5.4e-07, cy 3.6e-07, size 1.2e-07) — float32 noise.
- 1,818,816 trainable parameters.

So C2 training is technically the same path as C1 (verdict (a): `finetune-spike-verdict.md`): convert,
train on our crops with bbox + handedness supervision — fields the C-phase dataset captures from day
one (design decision 2). The mirror-crutch removal (~1.8 ms/frame, FAH report) is the payoff.

## The real gate: license

The upstream repo carries **no LICENSE file** — its README is literally "Here be hand tracking models",
and the 2021 initial commit says only "Initial commit". The detector's weights are therefore of
unclear license (see `model-license-checklist.md`, per-file). Options, in order of preference:

1. **Ask upstream** (the Monado/Freedesktop project) to state the license of the models repo — one
   email/issue; if Apache-2.0 or similar, fine-tuning proceeds under derivative-notice obligations.
2. **Train a replacement on our own data** — license-clean by construction (our crops, our labels);
   the dataset's bbox/handedness/prompt-intent fields already feed it; the C1 pipeline's contract
   check machinery applies unchanged.
3. Do not ship derivatives of the upstream weights until (1) or (2) resolves.

**C2 training itself remains a follow-on design** (decision 2); this spike only settles feasibility
and names the gate.