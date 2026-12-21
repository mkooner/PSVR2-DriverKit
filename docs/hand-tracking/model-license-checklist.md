# Model license checklist — per-file provenance of the deployed models

**Date:** 2026-12-21 · **Plan:** Task 9 · **Gate:** shipping ANY model file — vendored, fine-tuned,
or replaced — requires every line of this checklist resolved and the partner's go.

The deployed dir `~/.local/share/monado/hand-tracking-models/` is a checkout of
`gitlab.freedesktop.org/monado/utilities/hand-tracking-models`. It carries **no LICENSE file**; its
README is "Here be hand tracking models". Provenance below is from the checkout's own git history
(verified 2026-12-21); `finetune/check_license_docs.py` lints that every `*.onnx` there is accounted
for in this table.

## Per-file table

| File | Provenance | License status |
|---|---|---|
| `hand_landmarks_detector.onnx` | local, untracked (deployed by our setup); md5-identical to `models/mediapipe/hand_landmarks_detector.onnx` | **Apache-2.0, Google LLC** — covered by `models/mediapipe/NOTICE` (converted from `hand_landmarker.task`) |
| `hand_landmarks_detector.full.onnx` | local, untracked; md5-identical to the two above (`2ea1051f…`) | **Apache-2.0** — same file, same NOTICE coverage |
| `gesture_embedder.onnx` | local, untracked; from `gesture_recognizer.task` | **Apache-2.0, Google LLC** — covered by the NOTICE |
| `canned_gesture_classifier.onnx` | local, untracked; from `gesture_recognizer.task` | **Apache-2.0, Google LLC** — covered by the NOTICE |
| `grayscale_detection_160x160.onnx` | upstream `beb3de7` 2022-11-02 "Add new detection model!" (producer pytorch 1.11) | **UNCLEAR** — no license file in the repo; the C2 spike target (`c2-detector-spike.md`) |
| `grayscale_detection.onnx` | upstream `b773a48` 2022-03-18 "new models!" (pytorch 1.8) | **UNCLEAR** |
| `grayscale_keypoint_simdr.onnx` | upstream `b773a48` 2022-03-18 (pytorch 1.8) | **UNCLEAR** |
| `grayscale_keypoint_new.onnx` | upstream `05347b8` 2022-03-20 "rename simdr keypoint, add new keypoint" | **UNCLEAR** |
| `grayscale_keypoint_jan18.onnx` | upstream `6d58e54` 2023-01-23 "Add new keypoint model!" | **UNCLEAR** |
| `hand_landmark_COLLABORA.onnx` | upstream `a26d305` 2021-08-17 "Initial commit" (tflite2onnx) | **UNCLEAR** — COLLABORA is a research project; its own terms unknown |
| `hand_landmark_MEDIAPIPE.onnx` | upstream `a26d305` 2021-08-17 (tflite2onnx) | **UNCLEAR** — NOT one of the three NOTICE-covered models (different file) |
| `palm_detection_COLLABORA.onnx` | upstream `a26d305` 2021-08-17 (tflite2onnx) | **UNCLEAR** |
| `palm_detection_MEDIAPIPE.onnx` | upstream `a26d305` 2021-08-17 (tflite2onnx) | **UNCLEAR** — not NOTICE-covered |

## Obligations for fine-tuned weights derived from the NOTICE-covered models (Apache-2.0)

1. **Retain the NOTICE** unaltered in the distributed package, and **extend its "Changes:" section**
   with what we did (the vendored NOTICE already demonstrates the pattern: "converted from TensorFlow
   Lite to ONNX …"). For a fine-tune: e.g. "Changes: fine-tuned on PS VR2 camera recordings
   (21-landmark supervision); derived from the model above."
2. **State changes** prominently (Apache-2.0 §4(b)): a fine-tuned weight is a derivative work — the
   "Changes" line is not optional.
3. **Include the Apache-2.0 license text** with any redistribution.
4. **No trademark implications** — Google's model card names the model; our derivative naming should
   not imply Google endorsement (e.g. `hand_landmarks_detector.psvr2-finetuned.onnx`).
5. Copyright stays **Google LLC** for the derived weights (the NOTICE's attribution carries over).

## Obligations for anything derived from the UNCLEAR files

- Do **not** ship derivatives until the license is resolved: ask upstream (one issue/email to the
  Monado project), or replace with a model trained on our own data (license-clean by construction —
  the C2 spike's option 2).
- Internal use for measurement during development is a separate question from redistribution; this
  checklist gates **shipping**, and the partner decides the internal-use line.

## Ship gate

- [ ] Every file the candidate build loads appears above with a resolved license
- [ ] NOTICE extended for any fine-tuned derivative (Changes + license text + attribution)
- [ ] No UNCLEAR-file derivative ships without upstream's written license statement
- [ ] Partner's go (recorded in `finetune-results.md`'s SHIP line)