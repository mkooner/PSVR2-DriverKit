# Stage-0 spike verdict — fine-tune backend for the landmark model

**Date:** 2026-12-21 · **Status:** verdict reached with evidence (CPU, this machine)
**Plan:** `docs/superpowers/plans/2026-12-21-mediapipe-model-finetuning.md` Task 2 · **Design:** decisions 5-7
**Model:** `models/mediapipe/hand_landmarks_detector.onnx` (Google's Hand Landmarker, TFLite→ONNX per the vendored NOTICE)

## 1. Environment

`psvr2-test/hands/finetune/setup_env.sh` (uv venv, Python 3.12.12):

| Package | Version |
|---|---|
| onnx | 1.24.0 |
| onnxruntime | 1.32.0 (providers: Azure, CPU — no local accelerator; `check_env.py` proves it) |
| torch | 2.16.0+cpu (CPU index) |
| torchvision | 0.29.2+cpu (reinstalled from the CPU index after onnx2torch pulled the CUDA-bundled build) |
| onnx2torch | 1.5.15 |

## 2. Model facts (`finetune/inspect_model.py`)

- Producer `tflite2onnx`, opset 11, 10,948,267 bytes, 95 nodes, 2,715,682 params in 104 initializers.
- Input: `input_1` `[1, 3, 224, 224]` float32 — matches the driver's crop (MP_SIZE 224, gray replicated to 3 channels).
- Outputs — **the four-output contract of design decision 5**, verified against `hg_model.cpp:1356-1370`:

  | Name | Shape | Driver use |
  |---|---|---|
  | Identity | [1, 63] | 21 landmarks (x, y, z) in crop pixels — flattened 63, matching `pts[27..29]` indexing at hg_model.cpp:1385 |
  | Identity_1 | [1, 1] | presence — gates the view at `mediapipe_presence` ≥ 0.5 |
  | Identity_2 | [1, 1] | right-hand score — feeds the gesture embedder |
  | Identity_3 | [1, 63] | 21 hand-centred metric points — feed `compute_hand_gestures` |

- Op histogram: **Conv 47, Clip 32, Add 9, Gemm 4, Sigmoid 2, ReduceMean 1** — no custom ops; every op has a direct, differentiable PyTorch equivalent (Clip → clamp, Gemm → linear/matmul). The graph is a plain feed-forward CNN.
- `onnx.checker.check_model`: OK.

## 3. Convertibility — evidence, not analysis

Two CPU experiments (scripts in `/tmp/opencode/spike_convert.py`, `spike_grad.py`; re-runnable):

1. **Conversion + output agreement.** `onnx2torch.convert` produces a differentiable torch module whose
   four outputs match the reference ONNX's shapes exactly. On the same random input, ORT (CPU) vs the
   converted module: max |Δ| = 6.1e-05 (Identity, pixel-scale values → ~3e-7 relative), 1.5e-08
   (Identity_1), 2.8e-06 (Identity_2), 2.9e-07 (Identity_3) — float32 engine noise, not structural
   difference.
2. **Gradient mechanics.** Dummy landmark-MSE loss: 96 parameter tensors receive nonzero gradients;
   one SGD step (lr 1e-3) moves all 96. Fine-tune plumbing works on CPU today.

## 4. Verdict: **(a) — fine-tune in place via onnx2torch conversion**

The converted module initialises from Google's weights, is fully differentiable, and reproduces the
reference within float noise. Path: dataset → `onnx2torch.convert(vendored)` → train the landmark head
target (+ the other three outputs held to decision 5's preservation checks) → `torch.onnx.export`
naming the four outputs → contract check → candidate beside the vendored model, never replacing it.

- Fallback (b) (re-implement the architecture, initialise from the initializers) stays available — the
  95-node graph is small — but is unnecessary unless export proves lossy.
- (c) train from scratch: rejected per the design; the evidence above removes the reason to revisit.
- The NOTICE's original `hand_landmarker.task` URL (HTTP 200, re-verified 2026-12-21) remains the
  re-source if the vendored ONNX ever needs rebuilding.

## 5. What the ≤20-crop overfit will prove (Task 7's dummy backend, then real crops)

Mechanics only: loss decrease on a fixed batch through the *real* converted graph, export shape
correctness, and the four-output contract check. The real-crop overfit rides the first real harvest
(no `.pv2c` exists on this machine as of 2026-12-21); full training runs are GPU-scheduled (design
decision 6).

## 6. Note for the backend implementation (Task 7's `torch-onnx` backend)

- Export must name the outputs `Identity`, `Identity_1`, `Identity_2`, `Identity_3` with shapes
  `[1,63] [1,1] [1,1] [1,63]` — `contract.py` checks exactly this against the vendored reference.
- The three non-landmark outputs must not be trained blindly: decision 5's preservation checks
  (presence agreement, handedness agreement, metric-point MAE) are the ship gate's rows.
- Landmarks are flattened 63 in the graph; the dataset stores 21×3 — reshape at the boundary.