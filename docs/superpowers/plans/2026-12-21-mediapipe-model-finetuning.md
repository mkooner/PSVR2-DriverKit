# MediaPipe Model Fine-Tuning (C-Phase) Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Build the record → harvest → dataset → agent-review → train → evaluate pipeline for fine-tuning MediaPipe's hand landmark model on PS VR2 camera footage, with the record-and-label script the partner asked for as a first-class deliverable.

**Architecture:** Training crops are harvested by *replay*: a debug-only, env-gated dump hook in the driver's MediaPipe path writes the exact model input (uint8 crop + stretch parameters) plus the four model outputs, so training distribution == inference distribution by construction and pseudo-labels come free. Labels are hybrid: an agent-reviewed gold set (~200 crops) plus confidence-filtered pseudo-labels; the partner never hand-reviews crops. Everything runs CPU-only on this machine except the full training run (GPU-scheduled).

**Tech Stack:** C++17 (Mercury/Monado, Catch2 tests), Python 3 (system 3.14: numpy/PIL for tooling + `unittest`; uv venv with CPU-only onnx/onnxruntime/torch for the ML stack), Bash (record runner).

**Spec:** `PSVR2-DriverKit/docs/superpowers/specs/2026-12-21-mediapipe-model-finetuning-design.md` (read it first; decisions 1-9 and the Review-quality section are load-bearing).

## Global Constraints

- **CPU-only on this machine.** The RTX 5080 hosts the AI model (~14.8/16.3 GB used). The venv installs **CPU-only wheels**: `torch` from `https://download.pytorch.org/whl/cpu`, plain `onnxruntime` (the non-GPU wheel has no CUDA provider compiled in). Task 1's `check_env.py` asserts this; no later task may install GPU wheels. (Design decision 6 + the flagged GPU-rule question: the hand path provably never calls `AppendExecutionProvider` — only the opt-in recolor tool does — so CPU-only wheels structurally cannot touch the GPU; the partner's confirmation is pending and recorded in the spec's Constraints.)
- **No FAH/AnyHand data or weights anywhere; no MANO supervision.** License-clean only; per-file provenance.
- **No fine-tuned weight ships from this effort.** Candidates are written *beside* the vendored model, never replacing it in place.
- **The dump hook is debug-only: env-gated (`MERCURY_MP_CROP_DUMP`, unset = off), zero behaviour change when off** (the A-phase extraction precedent).
- **The partner never hand-reviews crops.** Review is agent-driven with machine checks.
- **Commits:** per-task commits on branch `2026-12-21-mediapipe-tracking-improvements` in BOTH repos (partner's standing approval for this branch; no pushes). psvr2-test stays local. `git add` explicit paths only — never `-A` (both repos carry untracked build binaries: `analysis/predict_bench/bench4`, `hands/hand_tier2_sim`).
- **ctest baseline:** 77/80 (the 3 failures — tests_ovrn_camera, tests_psvr2_hand_interaction, tests_joint_estimator — pre-date this work). After Task 2's new test: 78/81. Any other change is a regression.
- **Python tests:** `unittest` (no pytest on system python). From `psvr2-test/`: `python3 -m unittest discover -s hands/tests -v`. Test files put their parent dir on `sys.path` themselves. Venv-dependent tests (Task 8's contract check) run under `.venv/bin/python` and skip with a clear message when `onnx` is absent.
- **Clock domain:** prompt logs and `.pv2c` frame timestamps are `CLOCK_MONOTONIC` on the recording machine only. All joins are same-machine; Task 5's join emits a loud warning when alignment fails (Review Focus #1).

## Review Focus

The five input classes / failure modes the spec implies that no single task's happy-path covers. Each is pinned by a test in the owning task:

1. **Clock-domain mismatch at the prompt join** — if the dump timestamps and the prompt CSV come from different machines (or a re-record), every `prompt_intent` silently misaligns and the machine checks (design decision 1) compare against garbage. Pinned by Task 5's `test_join_warns_on_clock_mismatch` (a deliberately offset prompt CSV must produce the warning, not silent nulls).
2. **Corrupt / truncated / empty dump files** — a killed recording leaves a partial record; the hook may legitimately write zero records. The parser must fail loudly on a torn record and yield cleanly on an empty file. Pinned by Task 5's parser tests (`test_truncated_record_raises`, `test_empty_file_yields_nothing`).
3. **The `hi == lo` stretch edge** — a uniform crop makes `scale = 1.0/fmaxf(0,1) = 1.0` in C (multiply by reciprocal, NOT divide). A Python reconstruction that divides gets the float tensor wrong exactly where the image is featureless. Pinned by Task 2's C++ test (reference formula) and Task 5's loader test (float32 replica).
4. **Mirror-pass handedness ambiguity in review** — the driver mirrors the left-hand search; a reviewer reading an overlay can invert handedness. The protocol must teach the ambiguity and the machine check compares against *prompt context*, never against the model's own `handedness_score`. Pinned by Task 6's `test_handedness_checked_against_prompt_context_not_model` and Task 7's protocol section.
5. **Selection bias in crop selection** — the anti-goal forbids training/evaluating only on crops the model labelled well. The policy must keep the weak regimes (low presence, left hand). Pinned by Task 5's `test_weak_regimes_always_kept`.

---

### Task 1: Environment + commit the design and plan

**Files:**
- Create: `psvr2-test/hands/finetune/setup_env.sh`
- Create: `psvr2-test/hands/finetune/check_env.py`
- Modify: `psvr2-test/.gitignore` (append venv + dataset-output ignores)
- Commit: the design doc + this plan (PSVR2-DriverKit)

**Interfaces:**
- Consumes: nothing (first task).
- Produces: `psvr2-test/hands/finetune/.venv` with `onnx`, `onnxruntime` (CPU), `torch` (CPU); `check_env.py` exit 0 = environment proven CPU-only. Later tasks run venv code as `.venv/bin/python`.

- [ ] **Step 1: Commit the design doc and this plan** (PSVR2-DriverKit repo, branch `2026-12-21-mediapipe-tracking-improvements`):

```bash
git add docs/superpowers/specs/2026-12-21-mediapipe-model-finetuning-design.md \
        docs/superpowers/plans/2026-12-21-mediapipe-model-finetuning.md
git commit -m "docs: C-phase design (builder-checked) + implementation plan — MediaPipe model fine-tuning"
```

- [ ] **Step 2: Write `setup_env.sh`** — the exact commands, idempotent, CPU-wheel URLs pinned:

```bash
#!/usr/bin/env bash
# One-time environment for the fine-tuning pipeline (design Stage 0). CPU-only by construction:
# the 5080 hosts the AI model; the torch CPU index and the non-GPU onnxruntime wheel cannot
# initialise a CUDA provider. Verify with check_env.py after running.
set -euo pipefail
cd "$(dirname "$0")"
uv venv --python 3.12 .venv
uv pip install --python .venv/bin/python \
    numpy pillow \
    "torch --index-url https://download.pytorch.org/whl/cpu" \
    onnx onnxruntime
.venv/bin/python check_env.py
```

(If `uv pip install` rejects the inline index-url syntax, split into two installs: the CPU-index one for torch, the default one for the rest. Python 3.12 unless the resolver says otherwise — record whatever version works in the verdict doc, Task 4.)

- [ ] **Step 3: Write `check_env.py`** — the GPU-safety proof, runnable anywhere:

```python
#!/usr/bin/env python3
"""Prove the fine-tuning environment is CPU-only (global constraint). Exit != 0 on any violation."""
import importlib.util, sys

def main():
    if importlib.util.find_spec("onnx") is None:
        print("FAIL: onnx not installed"); return 1
    import onnx, onnxruntime, torch
    providers = onnxruntime.get_available_providers()
    print(f"onnx {onnx.__version__} | ort {onnxruntime.__version__} providers={providers} | torch {torch.__version__}")
    if providers != ["CPUExecutionProvider"]:
        print(f"FAIL: non-CPU providers present: {providers}"); return 1
    if torch.cuda.is_available():
        print("FAIL: torch sees CUDA"); return 1
    print("OK: CPU-only environment proven")
    return 0

sys.exit(main())
```

- [ ] **Step 4: Run `setup_env.sh`**, expect `OK: CPU-only environment proven` and exit 0. Record the resolved Python version and package versions in the output (they go into Task 4's verdict doc).

- [ ] **Step 5: Append to `psvr2-test/.gitignore`:**

```
hands/finetune/.venv/
hands/datasets/
```

- [ ] **Step 6: Commit** (psvr2-test repo, same branch name):

```bash
git add hands/finetune/setup_env.sh hands/finetune/check_env.py .gitignore
git commit -m "hands: fine-tune environment — uv venv with CPU-only onnx/ort/torch + provider proof"
```

---

### Task 2: Model contract inspection + Stage-0 spike verdict (C++) — the crop dump hook

Two deliverables with one theme — *pin the model/dump contract in code before anything consumes it*: (A) the C++ dump hook + its byte-layout test; (B) the ONNX inspection tool + the Stage-0 backend verdict doc. They are separate commits.

**Files:**
- Create: `PSVR2-DriverKit/monado/src/xrt/tracking/hand/mercury/hg_mp_crop_dump.hpp`
- Modify: `PSVR2-DriverKit/monado/src/xrt/tracking/hand/mercury/hg_model.cpp` (hoist `lo`/`hi`; insert the dump block)
- Create: `PSVR2-DriverKit/monado/tests/tests_hand_mp_crop_dump.cpp`
- Modify: `PSVR2-DriverKit/monado/tests/CMakeLists.txt` (register the test)
- Create: `psvr2-test/hands/finetune/inspect_model.py`
- Create: `PSVR2-DriverKit/docs/hand-tracking/finetune-spike-verdict.md`

**Interfaces:**
- Consumes: nothing outside this task (the hook mirrors the `MERCURY_CROP_LOG` precedent at `hg_model.cpp:1546-1574`).
- Produces:
  - `hg_mp_crop_dump.hpp`: `struct mp_crop_record { int64_t ts; int8_t hand, view; float presence, handedness; uint8_t lo, hi; float landmarks[63]; float world[63]; const uint8_t *crop; }` (crop = 224×224 row-major), `constexpr size_t mp_crop_record_size`, `void write_mp_crop_record(FILE *f, const mp_crop_record &r)`.
  - The **dump record layout** (version 1, little-endian, no padding — `struct.calcsize('<4sHqbbffBB63f63f50176s') == 50706`):

    | offset | size | field |
    |---|---|---|
    | 0 | 4 | magic `MPCD` |
    | 4 | 2 | version = 1 (uint16) |
    | 6 | 8 | `ts` int64 ns (`hgt->current_frame_timestamp`) |
    | 14 | 1 | `hand` int8 (0/1) |
    | 15 | 1 | `view` int8 (0/1) |
    | 16 | 4 | `presence` float32 (Identity_1[0]) |
    | 20 | 4 | `handedness` float32 (Identity_2[0], right-hand score) |
    | 24 | 1 | `lo` uint8 (stretch low percentile) |
    | 25 | 1 | `hi` uint8 (stretch high percentile) |
    | 26 | 252 | `landmarks` 63×float32 (Identity: crop pixels) |
    | 278 | 252 | `world` 63×float32 (Identity_3: hand-centred metric points) |
    | 530 | 50176 | `crop` 224×224 uint8, row-major, post-tone-map PRE-stretch |
    | **50706** | | total |

  - **Reconstruction formula (must be replicated bit-exactly in Python, Tasks 5/8):** with `n = 224*224`, `scale = 1.0f / fmaxf((float)(hi - lo), 1.0f)` (reciprocal *multiply*, not divide), `v = fminf(fmaxf((px[i] - lo) * scale, 0.0f), 1.0f)`, input tensor is planar CHW with all three channels identical: `data[i] = data[n+i] = data[2n+i] = v` (matches `hg_model.cpp:1348-1352`).
  - `inspect_model.py`: `inspect(path) -> dict` with keys `inputs, outputs (name→shape), node_count, op_histogram, param_count, file_size`; CLI `--json` prints the dict.

- [ ] **Step 1: Write the failing C++ test** `monado/tests/tests_hand_mp_crop_dump.cpp` (Catch2, mirroring `tests_hand_joint_flags.cpp`'s header/includes):

  Test cases (exact assertions):
  - `TEST_CASE("record layout: fields land at the pinned offsets")` — build an `mp_crop_record` with distinctive values (ts=0x0102030405060708, hand=1, view=0, presence=0.75f, handedness=-0.25f, lo=13, hi=200, landmarks[i]=i, world[i]=1000+i, crop filled with a 0..255 cycling pattern); `write_mp_crop_record` to a `tmpfile()`; `fseek`/`fread` back and `memcmp`-check: magic bytes `"MPCD"` at 0, version==1 at 4 (uint16 LE), ts at 6 (int64 LE), hand/view at 14/15, presence bits at 16, lo at 24, hi at 25, `landmarks[20]==20.0f` at offset 26+20*4, `world[0]==1000.0f` at 278, last crop byte at 50705; `ftell`/file size == `mp_crop_record_size` == 50706.
  - `TEST_CASE("reconstruction formula: hi==lo edge uses scale 1, not divide-by-zero")` — record with lo==hi==42, crop all 42; the reference float (computed in the test with `float scale = 1.0f / std::fmax(0.0f, (float)(hi - lo)); float v = std::clamp((42 - 42) * scale, 0.0f, 1.0f)`) is 0.0f; and for lo=0,hi=255,crop=128 the reference is `128/255` within 1e-6. (This pins Review Focus #3's formula against the C code's `fmaxf((float)(hi-lo), 1.0f)`.)
  - `TEST_CASE("two records concatenate with no padding")` — write two records to one buffer; `mp_crop_record_size * 2` bytes exactly; second record's magic at offset 50706.

- [ ] **Step 2: Register + run to verify failure** — add `list(APPEND tests tests_hand_mp_crop_dump)` after the `tests_hand_joint_flags` line (~CMakeLists.txt:65) and the matching `target_include_directories(tests_hand_mp_crop_dump PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/tracking/hand/mercury)` block (~:309). Build: `ninja -C monado/build tests_hand_mp_crop_dump` — expect FAIL: `hg_mp_crop_dump.hpp` not found.

- [ ] **Step 3: Implement `hg_mp_crop_dump.hpp`** — header-only, namespace `xrt::tracking::hand::mercury`, the struct/constant/function above. `write_mp_crop_record` uses `fwrite` field-by-field in little-endian order (the tree is x86-only today; a comment notes the layout is LE-pinned and `struct`-format-checked by the Python parser's format string). Copyright 2026, Mehrab Kooner / SPDX-License-Identifier: BSL-1.0 header, matching the repo's test/source convention. Doc comment carries the offset table and the reconstruction formula verbatim (Tasks 5/8 cite it).

- [ ] **Step 4: Run the test** — `ninja -C monado/build tests_hand_mp_crop_dump && ./monado/build/tests/tests_hand_mp_crop_dump` — expect all cases PASS, exit 0.

- [ ] **Step 5: Wire the hook into `mediapipe_run`** (`hg_model.cpp`):
  1. Hoist `int lo = 0, hi = 255;` out of the contrast-stretch block (:1324-1354) so they survive to the dump site (assign inside as today).
  2. Insert the dump block immediately **before** the `ReleaseValue` loop at :1397 (outputs `pts`, `presence`, `handedness`, `world` are all live there; `crop`, `info.hand_idx`, `info.view->view`, `hgt->current_frame_timestamp`, `present` too). Pattern (mirrors `MERCURY_CROP_LOG` :1551-1554): `static FILE *dump = getenv("MERCURY_MP_CROP_DUMP") ? fopen(getenv("MERCURY_MP_CROP_DUMP"), "wb") : nullptr;` + `static std::mutex dump_mutex;` + `if (dump != nullptr && !crop.empty())`. Fields: `ts = hgt->current_frame_timestamp`, `hand = info.hand_idx`, `view = view_idx` (local at :1301), `presence = present`, `handedness = handedness[0]`, `lo`/`hi` from the hoisted vars, `landmarks = pts`, `world = world`, `crop = crop.ptr<uint8_t>(0)` (the Mat is MP_SIZE×MP_SIZE; assert `crop.channels()` matches what the stretch wrote — the stretch block writes `state->wraps[0].data` from `crop.ptr<uint8_t>(0)` assuming 1 channel, so guard `crop.channels() == 1` before dumping and skip otherwise). `fflush` after each record (CROP_LOG precedent).
  3. **No presence filter**: dump every call, including rejected views — the weak regimes are training/eval material (anti-goal: selection bias).
  4. A comment block above, in the `MERCURY_CROP_LOG` comment's voice (:1546-1550): what the record is, the 50706-byte layout, that `dataset_build.py` consumes it, that it is default-off.

- [ ] **Step 6: Full build + test sweep** — `ninja -C monado/build` (exit 0) and `ctest --test-dir monado/build --output-on-failure` — expect **78/81** (baseline 77/80 + the new test passing; the same 3 pre-existing failures). Any other number: stop and investigate.

- [ ] **Step 7: Commit** (PSVR2-DriverKit):

```bash
git add monado/src/xrt/tracking/hand/mercury/hg_mp_crop_dump.hpp \
        monado/src/xrt/tracking/hand/mercury/hg_model.cpp \
        monado/tests/tests_hand_mp_crop_dump.cpp monado/tests/CMakeLists.txt
git commit -m "Mercury hand tracking: MediaPipe crop dump for dataset harvest (MERCURY_MP_CROP_DUMP, default off)"
```

- [ ] **Step 8: Write `inspect_model.py`** (runs under `.venv/bin/python`; `inspect()` pure-onnx, no runtime): load with `onnx.load`, walk `graph.input`/`graph.output` (name → `[d.dim_value or d.dim_param ...]`), count nodes, `collections.Counter` of `op_type`, count `graph.initializer` elements, file size. CLI: `inspect_model.py <model.onnx> [--json]`.

- [ ] **Step 9: Run it on the vendored model and record the facts** — `.venv/bin/python hands/finetune/inspect_model.py models/mediapipe/hand_landmarks_detector.onnx --json > /tmp/opencode/c1-inspection.json`. Verify against the code contract: **four outputs named `Identity`, `Identity_1`, `Identity_2`, `Identity_3`** (hg_model.cpp:1361) with landmark-ish shapes (21×3 data → expect shapes like `[1,63]` or `[1,21,3]`; presence/handedness scalar-ish; metric points 21×3) and a 224×224×3 float input. **Any mismatch between the graph and hg_model.cpp:1356-1370 is a stop-and-report finding, not something to paper over.**

- [ ] **Step 10: Stage-0 verdict doc** `PSVR2-DriverKit/docs/hand-tracking/finetune-spike-verdict.md` — sections: (1) environment (Python version, package versions from Task 1 Step 4); (2) model facts (the inspection JSON's key numbers, output names/shapes vs the code contract); (3) convertibility analysis — which ops the graph uses and whether a trainable path exists: option (a) fine-tune in place (e.g. via `onnx2torch`-style conversion — check op coverage), option (b) re-implement the architecture and initialise from the converted weights (the NOTICE's original `hand_landmarker.task` URL is the re-source if needed), (c) escalate; (4) **verdict: (a), (b), or escalate, with the evidence**; (5) what the ≤20-crop synthetic overfit will prove when Task 7's dummy backend runs (mechanics only — loss decrease on a fixed batch; real-crop overfit rides the first real harvest). Time-box: this task's analysis is bounded; if convertibility cannot be settled from the graph alone, the verdict is "(b) unless Task 8's smoke proves (a) trivially" — record that, don't rabbit-hole.

- [ ] **Step 11: Commit** (both repos — tool in psvr2-test, verdict in DriverKit):

```bash
# psvr2-test:
git add hands/finetune/inspect_model.py
git commit -m "hands: ONNX model inspector — contract facts for the fine-tune spike"
# PSVR2-DriverKit:
git add docs/hand-tracking/finetune-spike-verdict.md
git commit -m "docs: Stage-0 spike verdict — fine-tune backend decision for the landmark model"
```

---

### Task 3: Record script — the partner's guided capture session

**Files:**
- Create: `psvr2-test/hands/record_session.py`
- Create: `psvr2-test/hands/tests/test_record_session.py`

**Interfaces:**
- Consumes: nothing (system python3 + stdlib; `espeak-ng` optional with the print-fallback of `gesture_prompts.py:29-34`).
- Produces:
  - `exercises() -> list[dict]` — the fixed sequence, each `{name, hand, pose_class, segment, duration_s, speech}`.
  - `PromptLogger(csv_path)` — `.log(hand, pose_class, segment, speech)` speaks (espeak-ng, print-fallback) and appends `start_ns,end_ns,hand,pose_class,segment` rows on `CLOCK_MONOTONIC`; `start_ns` = speech-end + 0.5 s (the `HEARD_REACTION_S` semantics of `gesture_prompts.py`), `end_ns` = the next prompt's `start_ns` (gesture held until the next instruction). `close()` finalises the last row.
  - `parse_recorder_log(text) -> dict(start_ok: bool, transfers_written: int|None, transfers_dropped: int|None)` — recognises the driver's own lines: start `Recording camera transfers to <path> (at most 30/s)` (`psvr2_camera_recorder.c:107`), end `Camera recording closed: N transfers written, M dropped (writer behind)` (`:162-163`), failure `PSVR2_RECORD_CAMERA: can't write <path>` (`:86`).
  - `flakiness_verdict(transfers_written, duration_s, hz=30) -> str` — `"FAIL"` if `transfers_written` is None or 0 (the known flakiness, `psvr2.c:728-731` — rerun before drawing conclusions); `"WARN"` if `< duration_s * hz * 0.5`; else `"OK"`.
  - `write_session_notes(path, notes: dict)` — JSON with pinned keys: `pv2c, duration_s, hz, transfers_written, transfers_dropped, start_monotonic_ns, end_monotonic_ns, calibration_serial, prompts_csv, exercises, verdict, recorded_at`.
  - CLI: `record_session.py <session_dir> --calibration <serial> [--service <cmd>] [--dry-run]`; env seam `RECORD_SESSION_SERVICE` overrides the monado-service command (test stub). Launches the service with `PSVR2_RECORD_CAMERA=<session_dir>/<session>.pv2c`, streams its output through `parse_recorder_log`, runs the exercise sequence with `PromptLogger`, writes `<session_dir>/<session>-notes.json`.

- [ ] **Step 1: Write the failing tests** `hands/tests/test_record_session.py` (`sys.path.insert(0, <repo>/hands)` pattern; `unittest.main()` at the bottom):
  - `test_exercise_sequence_covers_the_design` — the sequence contains segments named for: still hand (right AND left), occlusion/reacquire (right AND left), fingers-behind-palm, fast moves, hands-close-together, dashboard-near-face, a **left-weighted segment ≥ 60 s** (C2 coverage, design Stage 1), and a gesture segment whose `pose_class` values ⊇ {pinch, open, fist}. Every entry has all six keys; `hand` ∈ {left, right, both}; durations > 0.
  - `test_prompt_logger_rows` — with `espeak` absent (fallback path) and a monkeypatched clock (inject `now_ns`), three `.log()` calls produce: header + 3 rows; columns exactly `start_ns,end_ns,hand,pose_class,segment`; `row[i].end_ns == row[i+1].start_ns`; `start_ns - logged_now == 500_000_000` (the 0.5 s heard-reaction).
  - `test_parse_recorder_log` — fixture text containing the three exact line shapes (with plausible numbers: 8123 written, 4 dropped) → `start_ok True`, numbers parsed; text without them → `start_ok False`, numbers None; the `can't write` line → a `write_error` key set.
  - `test_flakiness_verdict` — `(0, 60)` → FAIL; `(None, 60)` → FAIL; `(100, 60)` → WARN (< 900); `(8100, 300)` → OK.
  - `test_session_notes_roundtrip` — `write_session_notes` → JSON reload → all pinned keys present, types correct.
  - `test_runner_with_stub_service` — write a stub shell script that prints the start line, sleeps 1 s, prints the end line with `N transfers written` > 0, exits 0; point `RECORD_SESSION_SERVICE` at it; run the CLI with `--dry-run`-equivalent short duration (env `RECORD_SESSION_DURATION_SCALE=0.02` to compress exercises) into a tmpdir; expect: notes JSON exists, `verdict == "OK"`, prompts CSV has ≥ 1 row, and the stub's argv carried `PSVR2_RECORD_CAMERA` in its environment (stub writes its env to a file the test reads).

- [ ] **Step 2: Run to verify failure** — `python3 -m unittest discover -s hands/tests -v` (from psvr2-test): expect ImportError/no-module failures for record_session.

- [ ] **Step 3: Implement `record_session.py`** to the interfaces above. Exercise list (pin these entries, in order — sources: TIER2.md §2's exercise list + design Stage 1):

  | # | segment | hand | pose_class | duration_s | speech (espeak) |
  |---|---|---|---|---|---|
  | 1 | still-right | right | relaxed | 20 | "right hand: hold still, fingers relaxed" |
  | 2 | still-left | left | relaxed | 20 | "left hand: hold still, fingers relaxed" |
  | 3 | occlusion-right | right | occluded | 30 | "right hand: leave the cameras, then come back — three times" |
  | 4 | occlusion-left | left | occluded | 30 | "left hand: leave the cameras, then come back — three times" |
  | 5 | fingers-behind-palm | both | occluded | 20 | "both hands: fingers behind the palm, then open" |
  | 6 | fast-moves | both | other | 15 | "both hands: move fast, then stop" |
  | 7 | hands-close | both | other | 15 | "bring both hands close together, hold" |
  | 8 | dashboard-near-face | both | other | 15 | "raise an open palm near your face, then close it into a fist" |
  | 9 | left-weighted | left | other | 60 | "left hand works the whole time: pinch, open, fist, point — right hand rests" |
  | 10 | gestures | both | pinch/open/fist/point | 60 | per-gesture prompts (pinch, open, fist, point; alternating hands) |

  Gesture segment: emit one prompt per gesture (the `pose_class` column carries it); reuse `gesture_prompts.py`'s say/fallback pattern by copying its 6-line `say()` (do not import — that script has no main guard). `--dry-run` prints the sequence and exits without launching. `RECORD_SESSION_DURATION_SCALE` multiplies durations (test seam only). The runner: launch service → wait for start line (timeout 30 s → abort with the `can't write`/absence diagnosis) → drive exercises with prompts → on service exit, parse the end line → `flakiness_verdict` → notes JSON.

- [ ] **Step 4: Run tests** — expect all PASS. Then `python3 hands/record_session.py /tmp/opencode/rec-dryrun --calibration 16111237000976 --dry-run` prints the 10-segment table.

- [ ] **Step 5: Commit** (psvr2-test):

```bash
git add hands/record_session.py hands/tests/test_record_session.py
git commit -m "hands: guided recording session — exercises, prompt-context log, flakiness check, session notes"
```

---

### Task 4: Dataset builder — dump records → versioned JSONL

**Files:**
- Create: `psvr2-test/hands/dataset_build.py`
- Create: `psvr2-test/hands/tests/test_dataset_build.py`

**Interfaces:**
- Consumes: the record layout from Task 2's header (offset table + `'<4sHqbbffBB63f63f50176s'`); prompt CSV from Task 3; session notes from Task 3.
- Produces:
  - `parse_crop_dump(path) -> Iterator[dict]` — one dict per record with the layout's field names (`ts, hand, view, presence, handedness, lo, hi, landmarks (list[63]), world (list[63]), crop (bytes)`). Raises `DumpFormatError` on bad magic/version or a torn final record; yields nothing for a 0-byte file.
  - `reconstruct_input(crop_bytes, lo, hi) -> np.ndarray` — float32 `[3,224,224]`, the Task 2 formula **replicated exactly**: `scale = np.float32(1.0) / max(np.float32(hi - lo), np.float32(1.0)); v = np.clip((px.astype(np.float32) - lo) * scale, 0.0, 1.0)`, channels identical. (Review Focus #3: reciprocal multiply in float32, not divide.)
  - `select_crops(records, policy) -> list[int]` — deterministic (input order = ts order expected; no RNG): per-`segment` cap `max_per_segment` (default 40); per-hand balance — if one hand has > 2× the other's selected count, trim the larger; **weak regimes always kept** (`presence < 0.9` OR `handedness < 0.5`, Review Focus #5) even when caps would otherwise drop them; `policy` is a dict with those keys.
  - `join_prompts(records, prompts_csv) -> list[dict|None]` — per record, the prompt row whose `[start_ns, end_ns)` contains `ts` (start inclusive, end exclusive); no match → None. **Clock-domain guard:** if ≥ 50 % of records that *should* have context (sessions whose notes list prompts) get None, print `WARNING: prompt join aligned < 50% of records — clock-domain mismatch? (prompt CSV and dump must come from the same machine)` to stderr (Review Focus #1).
  - `build_dataset(dump_path, prompts_csv, notes_path, out_dir) -> str` — writes `out_dir/dataset.jsonl` + `out_dir/crops/crop_<seq:06d>.png` (224×224 grayscale, via PIL); returns the JSONL path. Row schema **v1** (pinned):

```json
{"schema": 1, "crop": "crops/crop_000123.png",
 "landmarks": [[x, y, z], "...×21"], "metric_points": ["...×63 floats"],
 "presence": 0.97, "handedness_score": 0.88, "bbox": [x0, y0, x1, y1],
 "source_recording": "session.pv2c", "frame_ns": 123, "segment": "still-right",
 "prompt_intent": {"hand": "right", "pose_class": "relaxed", "segment": "still-right"},
 "label": "pseudo", "pseudo_conf": 0.97}
```

  `bbox` = landmark min/max extent clamped to [0,224] (C2-ready field). `segment` comes from the joined prompt's segment, else `"unprompted"`. Every record dumps regardless of presence (Task 2 Step 5.3).

- [ ] **Step 1: Write the failing tests** (`test_dataset_build.py`; synthetic records built in-test with `struct.pack('<4sHqbbffBB63f63f50176s', ...)` — the test writes its own bytes, independently of any C code, pinning the table):
  - `test_parse_roundtrip` — pack a known record, parse, every field matches; `struct.calcsize` of the format == 50706 == `mp_crop_record_size` (cross-check against Task 2's constant, hardcoded here as 50706 — if the C++ changes, this test and the header change together).
  - `test_bad_magic_raises` / `test_truncated_record_raises` (`test_empty_file_yields_nothing`) — Review Focus #2.
  - `test_reconstruct_matches_formula` — crop with lo=10, hi=240: expected `v` computed in-test with the float32 reciprocal-multiply expression; `np.array_equal` against `reconstruct_input`. Plus the `hi==lo` edge (scale 1, no ZeroDivisionError, values = clip(px-lo)).
  - `test_selection_caps_and_balance` — 100 records across 3 segments, hands 60/40 → per-segment cap 40 respected; balance trim brings the ratio ≤ 2.
  - `test_weak_regimes_always_kept` — a segment of 50 low-presence (<0.9) records with `max_per_segment=10` still selects all 50 (Review Focus #5); same for `handedness < 0.5`.
  - `test_join_boundaries` — ts == start_ns → matched; ts == end_ns → unmatched; no overlapping row → None.
  - `test_join_warns_on_clock_mismatch` — 10 records, prompt CSV offset by +10 minutes → None for all, and the warning appears in captured stderr (Review Focus #1).
  - `test_build_dataset_end_to_end` — 5 synthetic records + matching prompts + notes → JSONL rows validate against the v1 schema (all pinned keys, types, `bbox` within [0,224], `landmarks` 21×3); PNGs exist and re-decode to the original crop bytes; `segment`/`prompt_intent` populated.

- [ ] **Step 2: Run to verify failure** — `python3 -m unittest discover -s hands/tests -v`: dataset_build import failures.

- [ ] **Step 3: Implement `dataset_build.py`** to the interfaces above. `DumpFormatError(Exception)`. PNG write: `Image.fromarray(crop.reshape(224,224), mode='L')`.

- [ ] **Step 4: Run tests** — all PASS.

- [ ] **Step 5: Commit** (psvr2-test):

```bash
git add hands/dataset_build.py hands/tests/test_dataset_build.py
git commit -m "hands: dataset builder — crop-dump parser, selection policy, prompt join, JSONL v1"
```

---

### Task 5: Agent-review tooling — batches, judgments, machine checks, gold merge

**Files:**
- Create: `psvr2-test/hands/dataset_review.py`
- Create: `psvr2-test/hands/tests/test_dataset_review.py`

**Interfaces:**
- Consumes: Task 4's JSONL v1 rows; Task 3's prompt semantics.
- Produces:
  - `prep_batches(dataset_jsonl, out_dir, batch_size=25) -> list[dict]` — per batch: one overlay PNG per crop (`<out>/batch_<n>/<crop_stem>_overlay.png`: the 224×224 crop with the 21 landmarks drawn — dots radius 2 + the standard MediaPipe hand skeleton edges) and `<out>/batch_<n>/context.json` — a list of `{crop, segment, prompt_intent, presence, handedness_score, bbox, expected_hand}` (`expected_hand` = prompt_intent's hand or None). Batch order: by segment, then `frame_ns` (protocol-pinned).
  - Hand skeleton edges (pin this exact list, MediaPipe's 21-landmark topology): `[(0,1),(1,2),(2,3),(3,4),(0,5),(5,6),(6,7),(7,8),(5,9),(9,10),(10,11),(11,12),(9,13),(13,14),(14,15),(15,16),(13,17),(17,18),(18,19),(19,20),(0,17)]`.
  - `validate_judgments(dataset_jsonl, judgments_jsonl) -> tuple[list[dict], list[str]]` — (validated judgments, issues). Judgment schema (pinned): `{crop: str, is_hand: bool, handedness: "left"|"right"|"unsure", pose_class: str, quality_flags: list[str], pseudo: "accept"|"reject"|"correct", corrections: [[x,y,z],...] (only when pseudo=="correct"; must be 21×3 and every coord within [0,224]; requires non-empty notes), notes: str}`. Checks: schema completeness/type; `pose_class` ∈ vocabulary {open, fist, pinch, point, relaxed, occluded, other, none}; `quality_flags` ⊆ {dark, blur, occluded, cropped-edge, both-hands, low-presence, none}; **handedness vs `expected_hand` from context** — mismatch → issue (and NEVER compared against `handedness_score`, the model's own output — Review Focus #4); `pseudo=="correct"` without 21×3 in-range corrections or without notes → issue; unknown `crop` id → issue; temporal continuity: within one (segment, hand), consecutive *reviewed* crops whose landmark centroid jumps > 100 px → issue `"temporal-jump"` (flag, not silent drop).
  - `merge_gold(dataset_jsonl, validated, out_jsonl) -> dict` — stats `{accepted, corrected, rejected, unchanged}`. `accept` → row's `label` becomes `"gold-agent"` + `review: {verdict, reviewer, notes}`; `correct` → `landmarks` replaced by `corrections`, `label: "gold-agent"`, `review` records both; `reject` → `label: "rejected"` (kept for stats, excluded from training by Task 6's loader); crops not judged keep `label: "pseudo"`.

- [ ] **Step 1: Write the failing tests** (`test_dataset_review.py`, synthetic dataset rows built in-test per the v1 schema):
  - `test_prep_batches_writes_overlays_and_context` — 30 crops → 2 batches (25+5); each overlay PNG exists, is 224×224, and differs from the source crop (skeleton drawn); context.json entries carry all pinned keys.
  - `test_validator_accepts_good` — well-formed accept/reject/correct judgments → zero issues.
  - `test_validator_rejects_bad_vocab_and_schema` — unknown pose_class, unknown flag, missing field, `correct` without corrections/notes → one issue each, message names the crop.
  - `test_handedness_checked_against_prompt_context_not_model` — row with `handedness_score: 0.9` (model says right) but `expected_hand: "left"` and judgment `handedness: "left"` → **no issue** (context wins); judgment `handedness: "right"` → issue (Review Focus #4).
  - `test_temporal_jump_flagged` — two consecutive reviewed crops in one segment/hand, centroids 150 px apart → `"temporal-jump"` issue; 30 px apart → none.
  - `test_merge_semantics` — accept/correct/reject/unjudged → labels + `review` provenance + corrections-override exactly as pinned; stats counts correct.

- [ ] **Step 2: Run to verify failure** — discovery shows dataset_review import failures.

- [ ] **Step 3: Implement `dataset_review.py`** to the interfaces above. Overlay drawing: PIL `ImageDraw` on a copy of the crop's L-mode image converted to RGB (lines white, dots yellow — protocol tells the reviewer the colours).

- [ ] **Step 4: Run tests** — all PASS.

- [ ] **Step 5: Commit** (psvr2-test):

```bash
git add hands/dataset_review.py hands/tests/test_dataset_review.py
git commit -m "hands: agent-review tooling — overlay batches, judgment validation, gold merge"
```

---

### Task 6: Review protocol + skill wrapper

**Files:**
- Create: `psvr2-test/hands/REVIEW_PROTOCOL.md`
- Create: `psvr2-test/hands/review-skill/SKILL.md`

**Interfaces:**
- Consumes: Task 5's tooling (commands, schema, vocabularies).
- Produces: the canonical review procedure any future agent session follows; the skill is a pointer, never a second source of truth (design decision: doc canonical).

- [ ] **Step 1: Write `REVIEW_PROTOCOL.md`** — pinned sections:
  1. **When to use** — after `dataset_build.py`, before `merge_gold`; ~200 crops first pass (design decision 3), scaling revisited after calibration.
  2. **Batch order** — as `prep_batches` emits (segment, then frame_ns); review batches in order; a batch means all its crops.
  3. **Per-field identification rules** — `is_hand`: is a hand visible at all (partial counts; note `quality_flags`); `handedness`: judge from the image **with the mirror caveat** — the driver mirrors the left-hand search, so an overlay can look right-handed when the recording context says left; **prompt context (`expected_hand`) wins over the image when they disagree, and the disagreement goes in `notes`** (Review Focus #4); `pose_class` vocabulary {open, fist, pinch, point, relaxed, occluded, other, none} — one value, the dominant one; `quality_flags` vocabulary {dark, blur, occluded, cropped-edge, both-hands, low-presence, none} — all that apply.
  4. **Overlay-reading rules** — judge the pseudo-label against the image: plausible anatomy? landmarks on the right joints? `accept` when yes; `correct` **only** for gross errors visible at crop scale (roughly > 20 px — the wrist or a fingertip clearly on the wrong side) with a rough true position in `notes`; when not coarse-confident, `reject` (design decision 8 — never freehand re-annotate; LLM vision is not a precision landmark annotator).
  5. **Machine checks you get for free** — list what `validate_judgments` enforces (schema, vocab, context-handedness, corrections sanity, temporal jumps) so the reviewer doesn't duplicate them.
  6. **Stop conditions** — batch rejection rate > 40 % → halt, report to the partner with the batch's statistics; systematic handedness inversion vs context across a batch → halt (the mirror caveat may be misconfigured, not the crops); any `DumpFormatError`/parse failure upstream → halt.
  7. **Judgment file format** — the pinned schema + one worked example row.
  8. **After reviewing** — `validate_judgments` → fix issues → `merge_gold` → the calibration numbers (acceptance rate, per-landmark sanity) go to the partner's summary; the partner never reviews crops (design decision 1).

- [ ] **Step 2: Write `review-skill/SKILL.md`** — frontmatter `name: psvr2-crop-review`, description triggering on "review the crops / label the dataset / gold set for fine-tuning"; body: the tooling commands (`prep_batches`, `validate_judgments`, `merge_gold` invocations), a pointer to `REVIEW_PROTOCOL.md` as canonical ("read it first; this skill is a map, the protocol is the territory"), and the stop conditions verbatim.

- [ ] **Step 3: Verify** — every section heading 1-8 exists (`grep -c '^## ' hands/REVIEW_PROTOCOL.md` ≥ 8); SKILL.md frontmatter parses (`python3 -c "import re,sys; t=open('hands/review-skill/SKILL.md').read(); m=re.match(r'^---\n(.*?)\n---', t, re.S); assert m and 'name:' in m.group(1) and 'description:' in m.group(1)"`); every command in SKILL.md matches a function that exists in `dataset_review.py` (grep).

- [ ] **Step 4: Commit** (psvr2-test):

```bash
git add hands/REVIEW_PROTOCOL.md hands/review-skill/
git commit -m "hands: review protocol + skill wrapper — agent crop review is the canonical procedure"
```

---

### Task 7: Training pipeline skeleton + CPU smoke (dummy backend)

**Files:**
- Create: `psvr2-test/hands/finetune/dataset_loader.py`
- Create: `psvr2-test/hands/finetune/contract.py`
- Create: `psvr2-test/hands/finetune/backend.py`
- Create: `psvr2-test/hands/finetune/backend_dummy.py`
- Create: `psvr2-test/hands/finetune/train.py`
- Create: `psvr2-test/hands/finetune/tests/test_finetune.py`

**Interfaces:**
- Consumes: Task 4's `reconstruct_input` (import from `dataset_build` — same repo, add `hands/` to path), Task 2's model facts (reference shapes for the contract check), Task 1's venv.
- Produces:
  - `dataset_loader.py`: `load_dataset(jsonl_path, threshold=0.5) -> dict` with keys `X [N,3,224,224] float32, y_landmarks [N,21,3], y_presence [N], y_handedness [N], y_world [N,21,3], keep [N] bool`. Training filter (design anti-goal #1): `keep = (label == "gold-agent") | ((label == "pseudo") & (pseudo_conf >= threshold))`; `"rejected"` rows never kept. `threshold` default 0.5 until the gold calibration sets it (Task 8's results doc records the calibrated value).
  - `backend.py`: `class Backend(Protocol)`: `load(model_path) -> None`, `train_step(batch: dict) -> float` (loss), `save(path) -> None`.
  - `backend_dummy.py`: a small torch CNN (3→16→32 convs, stride 2; three heads: landmarks 21×3 (trained, MSE vs `y_landmarks`), presence 1, handedness 1, world 63 — the extra heads output zeros + a tiny bias so the export shape is right). Proves gradient plumbing, target wiring and the export path — **not** model quality.
  - `contract.py`: `check_contract(candidate_path, reference_path, x: np.ndarray) -> list[str]` — runs both models (ORT, CPU), returns issues: output names ≠ {Identity, Identity_1, Identity_2, Identity_3}; shapes ≠ reference's per-output; non-finite outputs. Uses a shared `ort_infer(model_path, x) -> dict[str, np.ndarray]` that **asserts `onnxruntime.get_available_providers()[0] == "CPUExecutionProvider"`** before creating the session.
  - `train.py`: `--dataset --backend {dummy,torch-onnx} --steps --out --threshold`; loops `train_step`, prints `step <i> loss <l>` every 10, `backend.save(out)`; exit != 0 on any backend error. The `torch-onnx` backend raises `NotImplementedError("awaiting Stage-0 verdict — see finetune-spike-verdict.md")` until Task 2's verdict names the path; the interface is what later work fills in.

- [ ] **Step 1: Write the failing tests** (`finetune/tests/test_finetune.py`; runs under the venv: `.venv/bin/python -m unittest discover -s finetune/tests`; `sys.path` includes `finetune/` and `hands/`):
  - `test_loader_filter` — synthetic JSONL (gold-agent accept, gold-agent correct, pseudo conf 0.9, pseudo conf 0.3, rejected) → `keep` exactly [T,T,T,F,F] at threshold 0.5; at threshold 0.95 → [T,T,F,F,F].
  - `test_loader_shapes` — X/Y shapes and dtypes as pinned; PNG crops re-decode through `reconstruct_input` (channel-identical check: `X[0,0] == X[0,1] == X[0,2]`).
  - `test_dummy_backend_smoke` — 20 synthetic crops (random dark mono + random landmark targets), `--backend dummy --steps 200`: runs < 120 s on CPU, final-batch loss < 0.5 × first-batch loss (mechanics proof), saved artifact exists.
  - `test_contract_check_catches_mismatch` — dummy's saved artifact vs the vendored reference: names/shapes/head-counts must agree (the dummy's heads are built to the reference contract from Task 2's inspection — if inspection said `[1,63]` and the dummy emits `[1,21,3]`, this test fails and one of them is wrong; resolve against `hg_model.cpp:1361` + the graph, never by loosening the check). A deliberately corrupted artifact (truncate a weight) → non-finite → issue reported.
  - `test_train_cli` — `train.py --dataset <synthetic> --backend dummy --steps 5 --out <tmp>` exit 0, artifact exists.

- [ ] **Step 2: Run to verify failure** — venv unittest: import failures.

- [ ] **Step 3: Implement** to the interfaces above. ORT session options: default (CPU); no provider overrides anywhere in this task.

- [ ] **Step 4: Run tests under the venv** — all PASS. Also re-run `check_env.py` (unchanged, still OK).

- [ ] **Step 5: Commit** (psvr2-test):

```bash
git add hands/finetune/dataset_loader.py hands/finetune/contract.py hands/finetune/backend.py \
        hands/finetune/backend_dummy.py hands/finetune/train.py hands/finetune/tests/test_finetune.py
git commit -m "hands: fine-tune pipeline skeleton — loader, backend interface, dummy-backend CPU smoke, contract check"
```

---

### Task 8: Evaluation — the ship gate's numbers

**Files:**
- Create: `psvr2-test/hands/finetune/evaluate.py`
- Create: `PSVR2-DriverKit/docs/hand-tracking/finetune-results.md` (template with the pinned ship-gate table)
- Create: `psvr2-test/hands/finetune/tests/test_evaluate.py`

**Interfaces:**
- Consumes: Task 7's `ort_infer`/`load_dataset`; Task 5's gold rows; the replay tools' report lines (`driver_ht_replay.c` usage header — the implementer reads its printf strings to build fixtures).
- Produces (all take **injected inference callables** `infer: path -> dict[str, np.ndarray]` so tests need no models):
  - `landmark_error(gold_rows, infer_current, infer_candidate) -> dict` — per-landmark mean px error + overall mean, candidate vs gold `landmarks` (crop-pixel space, x/y only — z excluded from the px claim, reported separately as mean abs z-diff).
  - `four_output_preservation(gold_rows, infer_current, infer_candidate) -> dict` — presence: agreement rate of `sign(p - 0.5)`; handedness: agreement rate of `sign(h)`; world/metric points: MAE. (Design decision 5's contract — a candidate that shifts these can break view gating and gestures.)
  - `heldout_agreement(heldout_rows, infer_current, infer_candidate) -> dict` — mean |Δlandmarks| on crops absent from training (selection-bias guard, anti-goal #3).
  - `parse_replay_report(lines) -> dict[hand, active_share]` + `render_results_md(numbers) -> str`.

- [ ] **Step 1: Write the failing tests** (fake `infer` callables returning canned arrays — no ORT needed):
  - `test_landmark_error_math` — candidate offset +2 px on landmark 4 for all rows → per-landmark error[4] == 2.0, others 0; overall mean == 2/21.
  - `test_preservation_metrics` — presence straddling 0.5 → agreement rate < 1 reported; handedness sign flip on one row → rate 0.99-style fraction; world MAE exact on canned values.
  - `test_heldout_subset` — rows flagged in-training are excluded from the heldout computation.
  - `test_replay_parser` — fixture lines copied from `driver_ht_replay.c`'s actual report printfs (implementer greps the source; fixture lives in the test file with a comment citing the line) → active shares parsed per hand.
  - `test_results_template` — `finetune-results.md` contains the ship-gate table rows: gold mean landmark error (current/candidate), per-landmark worst-3, presence agreement, handedness agreement, metric-point MAE, heldout Δ, replay active share (current/candidate), replay loss rate (current/candidate), conversion-fidelity sanity floor (the NOTICE's 0.001-px pattern), and a `SHIP: <pending>` line.

- [ ] **Step 2: Run to verify failure** — import failures.

- [ ] **Step 3: Implement** `evaluate.py` + the results template (empty numbers, `SHIP: pending — no real footage evaluated yet`).

- [ ] **Step 4: Run tests** — all PASS.

- [ ] **Step 5: Commit** (psvr2-test for the code+tests; PSVR2-DriverKit for the template):

```bash
# psvr2-test:
git add hands/finetune/evaluate.py hands/finetune/tests/test_evaluate.py
git commit -m "hands: evaluation — gold landmark error, four-output preservation, heldout agreement, replay parser"
# PSVR2-DriverKit:
git add docs/hand-tracking/finetune-results.md
git commit -m "docs: fine-tune results template — the ship gate reads off this table"
```

---

### Task 9: C2 spike inspection + per-file legal checklist

**Files:**
- Create: `PSVR2-DriverKit/docs/hand-tracking/c2-detector-spike.md`
- Create: `PSVR2-DriverKit/docs/hand-tracking/model-license-checklist.md`

**Interfaces:**
- Consumes: Task 2's `inspect_model.py`; the deployed models repo `~/.local/share/monado/hand-tracking-models/` (git checkout of `gitlab.freedesktop.org/monado/utilities/hand-tracking-models`).
- Produces: the C2 verdict (fine-tune the standalone detector vs replace) and the per-file provenance/legal gate for anything shipped later.

- [ ] **Step 1: Inspect the C2 target** — `.venv/bin/python hands/finetune/inspect_model.py ~/.local/share/monado/hand-tracking-models/grayscale_detection_160x160.onnx --json` (facts: input 160×160 gray expected — verify, don't assume); same for `grayscale_detection.onnx` and the `hand_landmark_*.onnx` variants (one line each: what they are, whether the C1 target's md5-identity claim holds — re-verify `hand_landmarks_detector.full.onnx` vs the vendored model).

- [ ] **Step 2: Provenance pass** — for **every** file in the deployed dir: `git -C ~/.local/share/monado/hand-tracking-models log --oneline --follow -- <file>` + the upstream repo's README/LICENSE (fetch or read the checkout's own docs); record per file: origin, license stated, whether the MediaPipe NOTICE covers it (it covers only the three Google models — the COLLABORA/palm/keypoint variants are NOT covered; per-file, no assumptions).

- [ ] **Step 3: Write `c2-detector-spike.md`** — verdict: fine-tunable (op-set evidence from Step 1) or replace; what C2 training would need (dataset fields already captured: bbox, handedness, prompt_intent); the mirror-crutch removal estimate (~1.8 ms/frame — the FAH report's number) as the payoff line.

- [ ] **Step 4: Write `model-license-checklist.md`** — the per-file table from Step 2 + the Apache-2.0 derivative-notice obligations for any fine-tuned weight shipped later (NOTICE update requirements, redistribution terms, model-card provenance) + an explicit "shipping a candidate requires this checklist signed off" gate line (design G4).

- [ ] **Step 5: Doc-lint test** — a 10-line script (keep it in `finetune/`, no test framework): every filename in the deployed models dir appears in `model-license-checklist.md`; run it, expect exit 0. Add its invocation to the README (Task 10).

- [ ] **Step 6: Commit** (PSVR2-DriverKit):

```bash
git add docs/hand-tracking/c2-detector-spike.md docs/hand-tracking/model-license-checklist.md
git commit -m "docs: C2 detector spike + per-file model license checklist"
# and in psvr2-test, the doc-lint script:
git add hands/finetune/check_license_docs.py
git commit -m "hands: license-doc lint — every deployed model file is accounted for"
```

---

### Task 10: Wire the loop — README + knob table

**Files:**
- Create: `psvr2-test/hands/finetune/README.md`
- Modify: `psvr2-test/hands/TIER2.md` (§4 knob table: add the `MERCURY_MP_CROP_DUMP` row)

**Interfaces:**
- Consumes: every command from Tasks 1-9.
- Produces: one document a future session (or the partner) follows end-to-end.

- [ ] **Step 1: Write `finetune/README.md`** — the full loop, commands verbatim:
  1. `./setup_env.sh` (once; `check_env.py` proves CPU-only).
  2. Record: `python3 ../record_session.py <session_dir> --calibration <serial>` (headset attached; flakiness check built in — a FAIL verdict means rerun, TIER2.md §2). **Remote contingency (design decision 9):** if this machine's GPU headroom can't host a live session, record on the partner's machine and transfer — but prompt-context joins assume one clock domain (`CLOCK_MONOTONIC` on the recording machine), so a transferred session needs an offset-corrected prompt CSV before `dataset_build.py`; Task 4's join warning is the canary.
  3. Harvest: `MERCURY_MP_BOTH_VIEWS=1 MERCURY_MP_CROP_DUMP=<dir>/dump.bin driver_ht_replay <session>.pv2c ~/.config/monado/psvr2-calibration-<serial>.bin` (GPU-rule note: CPU-only by construction, Task 1's proof; the TIER2.md wording is the partner's to relax — linked).
  4. `python3 ../dataset_build.py <dir>/dump.bin <session_dir>/prompts.csv <session_dir>/<session>-notes.json <dir>/` → dataset.jsonl + crops.
  5. Review per `../REVIEW_PROTOCOL.md` (agent session; `dataset_review.py prep_batches` → judgments JSONL → `validate_judgments` → `merge_gold`).
  6. Train: `.venv/bin/python train.py --dataset <dir>/dataset.jsonl --backend <per verdict> --steps <n> --out <dir>/candidate.onnx` (full run GPU-scheduled — design decision 6; CPU smoke via `--backend dummy`).
  7. Evaluate: `evaluate.py` → fill `finetune-results.md` → `SHIP` line stays pending until the partner's go + the license checklist (Task 9) is signed.
  8. Calibration feedback loop: gold acceptance rate + per-landmark sanity → the `--threshold` value (design decision 1: the gold set exists to set this number).

- [ ] **Step 2: Add the knob row to TIER2.md §4:**

```
| `MERCURY_MP_CROP_DUMP` | off | append every MediaPipe model input + outputs to a binary file (dataset harvest; `dataset_build.py`) | C-phase plan Task 2 |
```

- [ ] **Step 3: Verify** — every command in the README resolves to a file that exists (`grep -oE '[a-z_]+\.(py|sh)' README.md | sort -u` then test -f each, relative to `hands/`).

- [ ] **Step 4: Commit** (psvr2-test):

```bash
git add hands/finetune/README.md hands/TIER2.md
git commit -m "hands: fine-tune README — the record→harvest→review→train→evaluate loop, plus the dump knob in TIER2"
```

---

## Out of scope (recorded, not done)

- **The full training run** — GPU-scheduled (design decision 6); the pipeline is proven by the dummy-backend smoke, the real backend slots in per Task 2's verdict.
- **Any real harvest / review / evaluation** — needs a `.pv2c` recording (partner + headset; zero recordings on this machine as of 2026-12-21).
- **Shipping any candidate** — gated on the results doc's numbers + the license checklist + the partner's go (design non-goal).
- **C2 training** — the spike verdict informs a follow-on design (decision 2).
- **The partner's two flagged questions** (GPU-rule interpretation for local CPU-only inference; recording location) — the plan proceeds under the spec's stated interpretation; both are recorded in the spec's Constraints and README Step 3's note.