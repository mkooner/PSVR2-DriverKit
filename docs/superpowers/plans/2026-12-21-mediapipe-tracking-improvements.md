# MediaPipe Hand-Tracking Improvements — Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Build the measurement infrastructure (Tier-2 harness + behavior-preserving extractions) and ship A1/A2/A3 as configurable, conservative-default code, so every default can be flipped later on real-footage evidence.

**Architecture:** Extract the inline decision components (display gate, fit-error trust, hold rules) into dependency-free headers that the shipped code calls and unit tests pin; add env knobs whose defaults equal today's behavior; build a CPU-only, model-free simulation harness in psvr2-test that drives the extracted units over synthetic scenarios; decouple SteamVR feature gating from per-joint skeleton validity (dormant until per-joint flags ship behind a default-off tunable).

**Tech Stack:** C++17 (monado `src/xrt`), C (psvr2 driver), Catch2 (`catch_amalgamated.hpp`, linked as `xrt-external-catch2`), CMake/Ninja, bash build scripts (psvr2-test/hands).

**Spec:** `docs/superpowers/specs/2026-12-21-mediapipe-tracking-improvements-design.md` (APPROVED 2026-12-21; decisions 1-6 cited below as "design D1-D6").

## Global Constraints

- **CPU-only, no GPU workloads.** Never build/run binaries that could initialize ONNX Runtime's CUDA provider: no `monado-service`, no `hand_sim`, no `driver_ht_replay` execution on this machine. New unit tests link only `xrt-external-catch2` + `aux_util` (the existing default). The harness (Task 5) is plain `g++`, header-only includes, no monado libraries.
- **No default flips (design D3).** Every new env knob ships with a default equal to today's behavior: `MERCURY_NUM_FRAMES_BEFORE_DISPLAY=10`, `MERCURY_JOINT_FLAGS=false` (`MERCURY_JOINT_FLAGS_MIN=0.5` is inert while the flag is off). Flipping any default requires a real-footage A/B on the partner's `.pv2c` recording. No `.pv2c` exists on this machine.
- **Behavior-preserving extraction (design D6).** Tasks 1-3 move logic, never change it: the shipped path calls the extracted unit; `ctest` shows no new failures after each.
- **License-clean only.** No FAH/AnyHand data or weights anywhere. New files: `// Copyright 2026, Mehrab Kooner` + `// SPDX-License-Identifier: BSL-1.0` (pattern: `hg_joint_trust.hpp`).
- **A4 (overlap identity optimizer) is out of scope** (design D4). The `@todo` at hg_sync.cpp:689-691 stays.
- **Commits/pushes only with explicit user approval** (project rule, overrides the skill's default commit step). Push only to `github.com/mkooner/PSVR2-DriverKit`; never to Beyley's GitLab fork. `psvr2-test` commits stay local unless the user says otherwise. Every task's commit step is a *proposal* awaiting approval.
- **Build/test commands** (run from `PSVR2-DriverKit/`): `ninja -C monado/build`, `./monado/build/tests/<test_name>`, `cd monado/build && ctest --output-on-failure`. Baseline: 68/71 pass; pre-existing failures are `tests_ovrn_camera` (54), `tests_psvr2_hand_interaction` (62), `tests_joint_estimator` (66, assertion :176). Criterion for every task: **no new failures**.
- **Line numbers** cited below are from main @ 75876f115 and shift as tasks land; anchors (function/struct names) are authoritative.
- Work in the main tree (established pattern; degraded-mode work committed on main). No worktree.

## Review Focus

Failure modes the spec implies that no single task's happy path exercises, each pinned by a named test:

1. **Extraction drift** — a moved formula changes value (gate off-by-one, doubt/hold boundary). Pinned by Tasks 1-3 boundary tests using the exact shipped values (e.g. `displayable` at exactly `min_frames`, `psvr2_ht_hold` at exactly `hold_ns`).
2. **4b invalidates a protected joint** — wrist (1), palm (0), or metacarpals (6/11/16/21) cleared → `convert()` drops the whole hand when joint 1 is invalid (ovrn_hand_joints.hpp:118) or the skeleton collapses. Pinned by Task 7's `thresholdable` test (protected set false; exactly 20 joints true).
3. **4a keeps a feature up on a truly absent hand** — laser/poke/menu fire off garbage when palm or wrist is invalid. Pinned by Task 6's `features_up` tests (false when `valid[0]` or `valid[1]` false).
4. **Harness measures a reimplementation** — Tier-2 numbers stop meaning anything. Pinned by Task 5: harness includes *only* shipped headers, and `--selftest` asserts known arithmetic consequences (latency == n; false-display frames == max(0, L-n+1)).
5. **A knob silently changes a default** — env option default ≠ today's value. Pinned by Tasks 4 and 7 verification steps (grep the `DEBUG_GET_ONCE_*` defaults) and by full `ctest` green with no env set.

## File Structure

**Create (monado, shipped):**
- `src/xrt/tracking/hand/mercury/hg_display_gate.hpp` — display-gate counter (A1), dependency-free.
- `src/xrt/drivers/psvr2/psvr2_ht_fit_trust.h` — fit-error trust formula (pure function of fit error + palm speed).
- `src/xrt/drivers/psvr2/psvr2_ht_hold.h` — hold-window + filter-restart predicates (pure timestamp functions).
- `src/xrt/tracking/hand/mercury/hg_joint_map.hpp` — the `joints_5x5_to_26` table, moved verbatim from hg_sync.hpp:90 so it is testable without the heavy header.
- `src/xrt/tracking/hand/mercury/hg_joint_flags.hpp` — A3/4b decision: `thresholdable()` + `clears_flags()`.
- `src/xrt/state_trackers/steamvr_psvr2/ovrn_hand_gate.hpp` — A3/4a `features_up()` overloads.

**Create (tests, monado/tests):** `tests_hand_display_gate.cpp`, `tests_psvr2_ht_fit_trust.cpp`, `tests_psvr2_ht_hold.cpp`, `tests_hand_joint_flags.cpp`, `tests_ovrn_hand_gate.cpp` + `tests/CMakeLists.txt` registrations.

**Modify (monado):** `hg_sync.hpp` (counter field → `DisplayGate`; table out), `hg_sync.cpp` (rewire gate sites; A1 + 4b env knobs; 4b hook), `psvr2_hand_tracking.c` (rewire fit-trust + hold sites), `ovrn_hand.hpp` (four feature gates → `features_up`).

**Create (psvr2-test/hands):** `hand_tier2_sim.cpp` + `build_tier2_sim.sh` (Tier-2 harness), `TIER2.md` (capture/replay/A-B documentation).

**Create (docs):** `docs/hand-tracking/mediapipe-improvements-results.md` (harness numbers, candidates, flip status).

---

### Task 1: DisplayGate extraction (A1 component)

**Files:**
- Create: `monado/src/xrt/tracking/hand/mercury/hg_display_gate.hpp`
- Modify: `monado/src/xrt/tracking/hand/mercury/hg_sync.hpp` (field at :343), `monado/src/xrt/tracking/hand/mercury/hg_sync.cpp` (:1140, :1620, :1676, :1787-1792)
- Test: `monado/tests/tests_hand_display_gate.cpp` (create), `monado/tests/CMakeLists.txt` (modify)

**Interfaces:**
- Consumes: nothing (first task).
- Produces (Task 5's harness and Task 4 rely on these exact names):
  ```cpp
  // namespace xrt::tracking::hand::mercury, header hg_display_gate.hpp (#pragma once, <cstdint>)
  struct DisplayGate
  {
      uint64_t frames[2] = {0, 0};
      void tracked(int hand);                                      // frames[hand]++
      void lost(int hand);                                         // frames[hand] = 0
      bool displayable(int hand, size_t min_frames) const;         // frames[hand] >= min_frames
  };
  ```

- [ ] **Step 1: Write the failing test** — `monado/tests/tests_hand_display_gate.cpp`, Catch2 style copied from `tests_hand_joint_trust.cpp` (header comment block, `#include "catch_amalgamated.hpp"`, `#include "hg_display_gate.hpp"`, `using namespace xrt::tracking::hand::mercury;`). Test cases:
  - `"gate: displays at exactly min_frames tracked, not before"` — for each `n` in `{4, 6, 8, 10}`: fresh `DisplayGate g`; loop `k` from 0 to n+1: `g.tracked(0)` then `CHECK(g.displayable(0, n) == (k + 1 >= (uint64_t)n))`. (Pins the sweep range 4/6/8/10 from design Stage 2 and the `>=` boundary.)
  - `"gate: loss resets the count"` — track hand 0 ten times, `CHECK(g.displayable(0, 10))`; `g.lost(0)`; `CHECK(!g.displayable(0, 10))`; track 9 more → still false; one more → true.
  - `"gate: hands are independent"` — track hand 0 twelve times; `CHECK(!g.displayable(1, 10))`; `g.tracked(1)`; `CHECK(!g.displayable(1, 10))`.
- [ ] **Step 2: Run to verify it fails** — register the test first (Step 5's CMake edit), then `ninja -C monado/build tests_hand_display_gate`. Expected: FAIL — `hg_display_gate.hpp: No such file or directory`.
- [ ] **Step 3: Create `hg_display_gate.hpp`** — file header comment (`Copyright 2026, Mehrab Kooner`, BSL-1.0, `@brief Mercury hand tracking: how many frames a hand must be tracked before it is displayed (no dependencies: testable).`, `@ingroup tracking`), namespace as above. Bodies are the one-liners in the Interfaces block. Doc-comment the struct with the measured context: the gate blocks a hand from `is_active` until tracked `num_frames_before_display` frames (~167 ms at 60 Hz with 10); the size-learning reader keeps its own hard-coded 10 (design: lowering the display gate must not affect size learning).
- [ ] **Step 4: Rewire hg_sync (behavior-preserving)**
  - `hg_sync.hpp`: `#include "hg_display_gate.hpp"` with the other hg_ includes (:13-22); replace `uint64_t hand_tracked_for_num_frames[2] = {0, 0};` (:343) with `DisplayGate display_gate;`.
  - `hg_sync.cpp` :1140 (size-learning check): `hgt->hand_tracked_for_num_frames[hand] >= 10` → `hgt->display_gate.frames[hand] >= 10` — **keep the hard-coded 10**.
  - :1620: `hgt->hand_tracked_for_num_frames[hand_idx]++;` → `hgt->display_gate.tracked(hand_idx);`
  - :1676: `hgt->hand_tracked_for_num_frames[hand_idx] = 0;` → `hgt->display_gate.lost(hand_idx);`
  - :1787-1792 gate: `if (hgt->hand_tracked_for_num_frames[hand_idx] < hgt->tuneable_values.num_frames_before_display)` → `if (!hgt->display_gate.displayable(hand_idx, hgt->tuneable_values.num_frames_before_display))`; fix the stale comment at :1788 from "tracked for 4 frames" to "tracked for num_frames_before_display frames (default 10)".
  - `grep -rn "hand_tracked_for_num_frames" monado/src` must return nothing afterwards.
- [ ] **Step 5: Register the test** — `monado/tests/CMakeLists.txt`: `list(APPEND tests tests_hand_display_gate)` in the `XRT_BUILD_DRIVER_HANDTRACKING` block (:56-66); add `target_include_directories(tests_hand_display_gate PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/tracking/hand/mercury)` next to the analogous `tests_hand_track_check` line (:296). No extra link libraries (header is dependency-free; the foreach at :131-137 links catch2 + aux_util).
- [ ] **Step 6: Run to verify it passes** — `ninja -C monado/build tests_hand_display_gate && ./monado/build/tests/tests_hand_display_gate`. Expected: PASS. Then `ninja -C monado/build` (full — catches every rewired site) and `cd monado/build && ctest --output-on-failure`: only the three pre-existing failures.
- [ ] **Step 7: Propose commit** (⚠️ user approval required): `hg_display_gate.hpp`, `tests_hand_display_gate.cpp`, `hg_sync.hpp`, `hg_sync.cpp`, `tests/CMakeLists.txt` — "extract the display gate into a testable DisplayGate unit".

---

### Task 2: Fit-error trust extraction

**Files:**
- Create: `monado/src/xrt/drivers/psvr2/psvr2_ht_fit_trust.h`
- Modify: `monado/src/xrt/drivers/psvr2/psvr2_hand_tracking.c` (`smooth_hand`, :1098-1108)
- Test: `monado/tests/tests_psvr2_ht_fit_trust.cpp` (create), `monado/tests/CMakeLists.txt` (modify)

**Interfaces:**
- Consumes: nothing.
- Produces (Task 5's harness relies on this exact name/signature):
  ```c
  /* psvr2_ht_fit_trust.h — include <math.h>. C header, static inline, matching psvr2_hand_glide.h style.
   * How much Mercury's fit error for this result should doubt the hand (smooth_hand).
   * Full trust to 0.06 (the guard is strict >); beyond: doubt = 1 - max(0.3, 0.06/error),
   * faded by palm speed (no doubt from 0.8 m/s). Measured 2026-12-04: keep the provenance comment
   * from smooth_hand :1087-1097 here. PSVR2_HT_FIT_TRUST gates the call site, not this function. */
  static inline float psvr2_ht_fit_trust(float fit_error, float speed_pos);
  ```
  Body (this formula IS the shipped behavior — copy it exactly from psvr2_hand_tracking.c:1098-1108):
  ```c
  if (!(fit_error > 0.06f)) { return 1.0f; }
  const float doubt = 1.0f - fmaxf(0.3f, 0.06f / fit_error);
  return 1.0f - doubt * fmaxf(0.0f, 1.0f - speed_pos / 0.8f);
  ```

- [ ] **Step 1: Write the failing test** — `tests_psvr2_ht_fit_trust.cpp`, include `"psvr2_ht_fit_trust.h"` + catch. `TEST_CASE` values (all pinned by arithmetic from the shipped formula):
  - `psvr2_ht_fit_trust(0.06f, 0.0f) == 1.0f` (strict-> guard); `(0.03f, 0)` → 1.0; `(-1.0f, 0)` → 1.0 (unknown error); `(NAN, 0)` → 1.0.
  - `(0.12f, 0.0f)` → `Approx(0.5f)` (doubt = 1 - max(0.3, 0.5)); `(0.12f, 0.4f)` → `Approx(0.75f)`; `(0.12f, 0.8f)` → 1.0; `(0.12f, 1.2f)` → 1.0 (fade clamped).
  - `(1.0f, 0.0f)` → `Approx(0.3f)` (doubt floors at 0.7); `(6.0f, 0.0f)` → `Approx(0.3f)`.
  - Monotonicity: `t = 1` down-loop `fit_error` 0.06→10 step 0.1 at speed 0: `CHECK(trust <= last)`, final `== Approx(0.3f)`.
- [ ] **Step 2: Run to verify it fails** — register in CMake first (Step 4), `ninja -C monado/build tests_psvr2_ht_fit_trust`. Expected: FAIL — header not found.
- [ ] **Step 3: Create the header + rewire `smooth_hand`** — create `psvr2_ht_fit_trust.h` (file header comment, `<math.h>`, the function above; move the measured-provenance comment block from psvr2_hand_tracking.c:1087-1097 into the header, leaving a one-line pointer at the call site). Rewire :1098-1108 to:
  ```c
  float trust = 1.0f;
  if (debug_get_bool_option_psvr2_ht_fit_trust() && h->sync != NULL && f->palm.init) {
      struct t_hand_gestures g;
      memset(&g, 0, sizeof(g));
      if (t_hand_tracking_sync_mercury_get_gestures(h->sync, hand, &g) && g.timestamp_ns == ts) {
          trust = psvr2_ht_fit_trust(g.fit_error, f->palm.speed_pos);
      }
  }
  f->trust = trust;
  ```
  Behavior-preserving: the old code only modified `trust` when `g.fit_error > 0.06f`; the helper returns 1.0 otherwise, so `f->trust` is identical for every input. The `#include "psvr2_ht_fit_trust.h"` goes next to the psvr2_hand_fresh.h/glide.h includes (:10-12).
- [ ] **Step 4: Register the test** — `list(APPEND tests tests_psvr2_ht_fit_trust)` in the `XRT_BUILD_DRIVER_PSVR2 AND XRT_BUILD_DRIVER_HANDTRACKING` block (:112-117); `target_include_directories(tests_psvr2_ht_fit_trust PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/drivers/psvr2)` (pattern: `tests_psvr2_hand_glide`, :272).
- [ ] **Step 5: Run to verify it passes** — `ninja -C monado/build tests_psvr2_ht_fit_trust && ./monado/build/tests/tests_psvr2_ht_fit_trust` → PASS; `ninja -C monado/build` + ctest → no new failures. Also `grep -n "psvr2_ht_fit_trust" monado/src/xrt/drivers/psvr2/psvr2_hand_tracking.c` shows the include + the one call.
- [ ] **Step 6: Propose commit** (⚠️ approval): "extract the fit-error trust formula into a testable unit".

---

### Task 3: Hold-rule extraction

**Files:**
- Create: `monado/src/xrt/drivers/psvr2/psvr2_ht_hold.h`
- Modify: `monado/src/xrt/drivers/psvr2/psvr2_hand_tracking.c` (:1076-1078 in `smooth_hand`; :1270-1275 in the locate path)
- Test: `monado/tests/tests_psvr2_ht_hold.cpp` (create), `monado/tests/CMakeLists.txt` (modify)

**Interfaces:**
- Consumes: nothing.
- Produces (Task 5's harness relies on these exact names):
  ```c
  /* psvr2_ht_hold.h — <stdint.h>. Timestamp predicates only; hold_ns is hold_ms * 1e6 at the call sites. */
  //! True while a query within the hold window after the last found result stands the hand in (locate path).
  static inline bool psvr2_ht_hold(int64_t hold_ns, int64_t last_found_ns, int64_t at_ns);
  //! True when the filter must start afresh: the gap past the last step exceeds the hold window plus its 100 ms grace.
  static inline bool psvr2_ht_filter_restart(int64_t last_ns, int64_t ts, int64_t hold_ns);
  ```
  Bodies (exact shipped conditions — psvr2_hand_tracking.c:1273-1275 and :1076):
  ```c
  return hold_ns > 0 && last_found_ns != 0 && at_ns - last_found_ns <= hold_ns && at_ns >= last_found_ns;
  return last_ns != 0 && ts - last_ns > hold_ns + 100000000LL; /* the 100 ms grace: 100 * U_TIME_1MS_IN_NS */
  ```

- [ ] **Step 1: Write the failing test** — `tests_psvr2_ht_hold.cpp`. With `hold_ns = 300000000LL` (the shipped 300 ms profile default, psvr2_hand_tracking.c:180/:208):
  - `psvr2_ht_hold`: at-last `== hold_ns` → true (boundary inclusive); `== hold_ns + 1` → false; `last_found_ns == 0` → false; `at_ns < last_found_ns` → false; `hold_ns == 0` → false (hold disabled).
  - `psvr2_ht_filter_restart`: gap `== hold_ns + 100000000LL` → false (strict >); `== hold_ns + 100000001LL` → true; `last_ns == 0` → false; gap inside the hold window → false.
- [ ] **Step 2: Run to verify it fails** — register in CMake (Step 4, same block/include pattern as Task 2), build → FAIL (header not found).
- [ ] **Step 3: Create the header + rewire** — `psvr2_ht_hold.h` as specified (keep the explanatory comments from :1062-1063 and :1277 at the call sites). Rewire:
  - :1273-1275 → `const bool hold = psvr2_ht_hold(hold_ns, h->last_found_ns[hand], at_timestamp_ns);`
  - :1076-1078 → `if (psvr2_ht_filter_restart(f->last_ns, ts, hold_ns)) { memset(f, 0, sizeof(*f)); }`
  - Include next to the other psvr2_hand_* includes (:10-12).
- [ ] **Step 4: Register the test** — as Task 2 Step 4 (`tests_psvr2_ht_hold`).
- [ ] **Step 5: Run to verify it passes** — targeted test PASS; `ninja -C monado/build` + ctest → no new failures; `grep -c "psvr2_ht_hold\|psvr2_ht_filter_restart" psvr2_hand_tracking.c` ≥ 3 (include + 2 call sites).
- [ ] **Step 6: Propose commit** (⚠️ approval): "extract the hold and filter-restart rules into testable predicates".

---

### Task 4: A1 — expose the display gate as an env knob

**Files:**
- Modify: `monado/src/xrt/tracking/hand/mercury/hg_sync.cpp` (declaration near :47; wiring near :2142; comment from Task 1)

**Interfaces:**
- Consumes: Task 1's `DisplayGate::displayable(hand, min_frames)`; the `DEBUG_GET_ONCE_*_OPTION` pattern (:38-78) and the tuneable-wiring pattern (:2134-2146).
- Produces: env `MERCURY_NUM_FRAMES_BEFORE_DISPLAY` (default 10) → `hgt->tuneable_values.num_frames_before_display` (the `u_var_add_u64` debug-UI entry at :2168 keeps working unchanged). Task 5's harness sweeps this range; no code consumes the env name.

- [ ] **Step 1: Add the option** — after the `mercury_finger_trust` declaration (:47):
  ```c
  //! Frames a hand must be tracked before it is displayed (hg_display_gate.hpp). Default 10 (~167 ms at 60 Hz);
  //! the rationale for 10 is undocumented — sweep 4/6/8/10 in the Tier-2 harness; a default flip needs real footage (design D3).
  DEBUG_GET_ONCE_NUM_OPTION(mercury_num_frames_before_display, "MERCURY_NUM_FRAMES_BEFORE_DISPLAY", 10)
  ```
- [ ] **Step 2: Wire it** — with the other tuneable wiring (:2134-2146): `hgt->tuneable_values.num_frames_before_display = (size_t)debug_get_num_option_mercury_num_frames_before_display();`. Update the Task-1 comment at the gate (:~1788) to name the env var.
- [ ] **Step 3: Verify** — `ninja -C monado/build` (full) → success; `ctest` → no new failures (the wiring is static-macro code with no unit-test seam; behavior is pinned by Task 1's `displayable(n)` tests and the harness sweep — state this in the commit message). `grep -n "MERCURY_NUM_FRAMES_BEFORE_DISPLAY" monado/src` shows exactly the declaration + comment; the default in the declaration is `10` (Review Focus #5).
- [ ] **Step 4: Propose commit** (⚠️ approval): "A1: expose the display gate as MERCURY_NUM_FRAMES_BEFORE_DISPLAY (default unchanged)".

---

### Task 5: Tier-2 simulation harness (psvr2-test)

**Files:**
- Create: `psvr2-test/hands/hand_tier2_sim.cpp`
- Create: `psvr2-test/hands/build_tier2_sim.sh`
- (Documentation lands in Task 8's `TIER2.md`.)

**Interfaces:**
- Consumes (shipped headers only — Review Focus #4): `hg_display_gate.hpp` (Task 1), `psvr2_ht_fit_trust.h` (Task 2), `psvr2_ht_hold.h` (Task 3), plus the existing dependency-free `hg_joint_trust.hpp` (`JointTrust::agreement`) and `hg_stereo_joints.hpp` (`Meeting`). No monado libraries, no OpenCV, no ONNX — plain `g++`.
- Produces: `./hand_tier2_sim` (default: metrics tables; `--selftest`: pinned assertions, non-zero exit on failure) and `./hand_tier2_sim --sweep` (the A1/A2/A3 candidate tables Task 9 records).

- [ ] **Step 1: Write the build script** — `build_tier2_sim.sh`, modeled on `build_hand_sim.sh` but header-only:
  ```bash
  #!/usr/bin/env bash
  # Build hand_tier2_sim: the shipped decision units (display gate, fit trust, hold, joint trust)
  # over synthetic scenarios. Headers only: no monado libs, no OpenCV, no ONNX (GPU-safe).
  set -e
  cd "$(dirname "$0")"
  R="${MONADO_SRC:-$PWD/../../PSVR2-DriverKit/monado}"
  g++ -std=c++17 -O2 -I"$R/src/xrt/include" -I"$R/src/xrt/tracking/hand/mercury" \
      -I"$R/src/xrt/drivers/psvr2" hand_tier2_sim.cpp -o hand_tier2_sim -lm
  echo "built hand_tier2_sim (monado: $R)"
  ```
- [ ] **Step 2: Write `--selftest` first (the failing test)** — `hand_tier2_sim.cpp` with a `selftest()` that asserts these arithmetic consequences of the shipped units (they pin the harness wiring, not the units — the units have their own tests):
  - Gate latency: clean track, loss of D=5 frames, redetect → with `DisplayGate` fed `tracked`/`lost` per frame, `displayable` becomes true exactly **n** frames after the first redetected frame, for n ∈ {4, 6, 8, 10}.
  - False blips: a pure false-detection blip of L frames produces `max(0, L - n + 1)` displayed frames: assert (L=3, n=4) → 0; (L=4, n=4) → 1; (L=5, n=4) → 2; (L=9, n=10) → 0.
  - Fit trust: `psvr2_ht_fit_trust(0.12f, 0.0f)` < 1.0 and `psvr2_ht_fit_trust(0.03f, 0.0f)` == 1.0.
  - Hold: D=200 ms < 300 ms → held; D=400 ms → `psvr2_ht_filter_restart` true.
  - Joint trust: `JointTrust::agreement(0.02f) < JointTrust::agreement(0.002f)`.
  Run: `./hands/build_tier2_sim.sh && ./hand_tier2_sim --selftest` → before implementation: FAIL (no binary / no selftest).
- [ ] **Step 3: Implement the scenario runners** — synthetic per-frame events over a 60 Hz frame clock: `LOSS(D)`, `BLIP(L)`, `KICK(fit_error, speed_pos)` frames, `OCCLUSION(O)` frames (stereo `miss` spiked to 12-30 mm; calm frames 0-4 mm — the ranges the 2026-11-28 measurement in hg_joint_trust.hpp's comment calls "jumped" vs "others"). Runners:
  - `gate_sweep(n)`: LOSS+BLIP scenarios → **reacquisition latency** (frames), **false-display frames**.
  - `trust_ab()`: calm/kick miss sequences through `JointTrust::agreement` → mean agreement + down-weighted-joint share, trust on/off (on: `agreement(miss)` applied; off: 1.0 — mirroring weigh_joints hg_sync.cpp:887's `trust && both && !mercury && m.valid` condition at component level).
  - `fit_sweep()`: labeled kick/calm/fast (fit_error, speed) sequences → kick-suppression rate, calm false-suppression rate via `psvr2_ht_fit_trust`.
  - `hold_sweep()`: loss durations 50-500 ms vs hold 300 ms → held frames vs restarts (each restart is a drawn-wrist-kick opportunity, psvr2_hand_tracking.c:1062-1063's rationale).
  - `flags_sweep(min)`: miss sequences vs threshold `min` ∈ {0.3, 0.4, 0.5, 0.6, 0.7} → share of joints cleared, using `JointTrust::agreement(miss) < min` inline (identical to Task 7's `clears_flags`; if Task 7 landed first, include `hg_joint_flags.hpp` and call it instead).
  `--selftest` runs Step 2's assertions; default prints the metrics tables; `--sweep` prints the A1 (n=4/6/8/10), A2 (on/off) and A3 (min sweep) candidate tables.
- [ ] **Step 4: Run to verify it passes** — `./hands/build_tier2_sim.sh && ./hand_tier2_sim --selftest` → exit 0; `./hand_tier2_sim --sweep` → tables print, all numbers finite. **GPU check (Review Focus / constraint):** `ldd ./hand_tier2_sim` must show no onnxruntime/cuda libraries.
- [ ] **Step 5: Save the sweep output** — `./hand_tier2_sim --sweep > /tmp/opencode/tier2-sweep-$(date +%F).txt` (Task 9 records it; raw numbers must be traceable).
- [ ] **Step 6: Propose commit** (⚠️ approval, psvr2-test repo, stays local): "Tier-2 simulation harness for the hand decision units".

---

### Task 6: A3/4a — decouple feature gating from per-joint validity

**Files:**
- Create: `monado/src/xrt/state_trackers/steamvr_psvr2/ovrn_hand_gate.hpp`
- Modify: `monado/src/xrt/state_trackers/steamvr_psvr2/ovrn_hand.hpp` (:483 `updateTip`, :499 `updateAim`, :1027-1029 palm-pinch, :1100-1101 `updatePoke`; include)
- Test: `monado/tests/tests_ovrn_hand_gate.cpp` (create), `monado/tests/CMakeLists.txt` (modify)

**Interfaces:**
- Consumes: `HandJoints` (ovrn_backend.hpp:69 — lightweight header, no OpenVR/Monado types) and `skel::Joints` (ovrn_hand_joints.hpp:42; `inPalm` copies `valid[i] = j.joint_valid[i]` at ovrn_hand.hpp:470).
- Produces (ovrn_hand.hpp calls these):
  ```cpp
  // namespace ovrn (match the nesting skel::Joints actually lives in — check ovrn_hand_joints.hpp)
  //! A3/4a: aim/laser/poke/menu stay up while palm and wrist are valid, whatever the per-finger
  //! flags say. Dormant today: Mercury sets all flags uniformly (zldtt, lm_main.cpp:781-783).
  inline bool features_up(const HandJoints &j) { return j.joint_valid[0] && j.joint_valid[1]; }
  inline bool features_up(const skel::Joints &in) { return in.valid[0] && in.valid[1]; }
  ```
  `skel::gestures` (ovrn_hand_gestures.hpp:89) reads **no** `valid` flags — pinch/fist values are unaffected by this task and by 4b (which changes flags, not positions). Verified; no change needed there.

- [ ] **Step 1: Write the failing test** — `tests_ovrn_hand_gate.cpp`, include `"ovrn_hand_gate.hpp"` + catch. For **both** overloads (build a `HandJoints` with `joint_valid[]` set / a `skel::Joints` with `valid[]` set; positions irrelevant):
  - all false → false; `valid[0]` only → false (Review Focus #3: a truly absent hand never keeps features up); `valid[0] && valid[1]` → true; `valid[0] && valid[1]` with **all finger joints false** (7-10, 12-15, 17-20, 22-25) → **true** (the decoupling pin: 4b may clear these and features stay up).
- [ ] **Step 2: Run to verify it fails** — register in CMake (Step 5), build → FAIL (header not found).
- [ ] **Step 3: Create `ovrn_hand_gate.hpp`** — file header comment (Copyright 2026 Mehrab Kooner, BSL-1.0, `@brief` naming A3/4a + dormancy), includes `ovrn_backend.hpp` + `ovrn_hand_joints.hpp`, the two overloads above.
- [ ] **Step 4: Rewire the four gates in ovrn_hand.hpp** (behavior-preserving today — with uniform flags every gate already implies `joint_valid[0] && joint_valid[1]` whenever the hand is active):
  - `updateTip` :483: `if (!in_palm.valid[7])` → `if (!features_up(in_palm))`; update the doc comment (:475-478) to say the laser stays up off palm+wrist validity.
  - `updateAim` :499: `!j.joint_valid[7]` → `!features_up(j)` (the `headPose` condition stays).
  - Palm pinch :1027-1029: drop the `kI/kM/kR/kL` conjuncts → `if (m_backend->headPose(now_ns, &head) && head.position_valid && features_up(j))`; delete now-unused `kI/kM/kR/kL` from the :1027 constant list (keep `kW` only if still referenced — check; `kPip/kDip/kTip` at :1100 stay, they index positions below).
  - `updatePoke` :1101: `if (!in_palm.valid[kPip] || !in_palm.valid[kDip] || !in_palm.valid[kTip])` → `if (!features_up(in_palm))`; keep the constants (used at :1106 for positions); note in the comment that a doubted fingertip keeps the poke up by design (D2) and the measurement that justifies it lands in Task 9.
  - Add `#include "ovrn_hand_gate.hpp"`.
- [ ] **Step 5: Register the test** — `list(APPEND tests tests_ovrn_hand_gate)` in the `XRT_FEATURE_STEAMVR_PLUGIN` block (:67-88); include/link exactly like `tests_ovrn_hand_joints` (:309-310: include dir `src/xrt/state_trackers/steamvr_psvr2`, link `xrt-external-openvr xrt-external-cjson aux_util`).
- [ ] **Step 6: Run to verify it passes** — targeted test PASS; `ninja -C monado/build` (full — ovrn_hand.hpp is widely included); ctest → no new failures; specifically `tests_ovrn_hand_joints`, `tests_ovrn_hand_aim`, `tests_ovrn_gestures` stay green.
- [ ] **Step 7: Propose commit** (⚠️ approval): "A3/4a: decouple aim/laser/poke/menu gating from per-joint validity (dormant until MERCURY_JOINT_FLAGS)".

---

### Task 7: A3/4b — honest per-joint flags behind MERCURY_JOINT_FLAGS (default off)

**Files:**
- Create: `monado/src/xrt/tracking/hand/mercury/hg_joint_map.hpp` (table moved verbatim from hg_sync.hpp:90-~130)
- Modify: `monado/src/xrt/tracking/hand/mercury/hg_sync.hpp` (table out, include the new header), `hg_sync.cpp` (knobs, wiring, hook)
- Create: `monado/src/xrt/tracking/hand/mercury/hg_joint_flags.hpp`
- Test: `monado/tests/tests_hand_joint_flags.cpp` (create), `monado/tests/CMakeLists.txt` (modify)

**Interfaces:**
- Consumes: `JointTrust::agreement` (hg_joint_trust.hpp, already included by hg_sync.hpp:17); `Meeting{valid, miss}` (hg_stereo_joints.hpp); `hgt->stereo[hand][21]` filled by `measure_stereo` (hg_sync.cpp:741-760 — clears entries when the views aren't both valid, so no stale miss can leak); `enum xrt_hand_joint` from `xrt/xrt_defines.h` (:1536; hg_sync.hpp:29 already includes it).
- Produces:
  ```cpp
  // hg_joint_map.hpp: #pragma once; #include "xrt/xrt_defines.h"; namespace ...mercury;
  constexpr enum xrt_hand_joint joints_5x5_to_26[5][5] = { /* moved verbatim: row f = finger,
      column 0 = WRIST (thumb row) or metacarpal, columns 1-4 = the finger's four mapped joints */ };
  // hg_joint_flags.hpp: includes hg_joint_trust.hpp + hg_joint_map.hpp
  //! A3/4b: the 20 output joints stereo observes (mapping columns 1-4). Palm 0, wrist 1 and the
  //! metacarpals 6/11/16/21 are never thresholded (design D5; convert() drops the whole hand when
  //! wrist is invalid, ovrn_hand_joints.hpp:118).
  inline bool thresholdable(enum xrt_hand_joint j);   // true iff j == joints_5x5_to_26[f][c] for some f, c in 1..4
  //! Clear a joint's validity flags when its stereo meeting is valid and agreement is below
  //! @p min_agreement (JointTrust scale: 1.0 full, 0.3 floor). No meeting → kept (no evidence, D5).
  inline bool clears_flags(bool meeting_valid, float miss, float min_agreement);
  //   body: return meeting_valid && JointTrust::agreement(miss) < min_agreement;
  ```

- [ ] **Step 1: Write the failing test** — `tests_hand_joint_flags.cpp`, includes `"hg_joint_flags.hpp"` + catch.
  - `thresholdable`: FALSE for every joint in {0, 1, 6, 11, 16, 21} (Review Focus #2); TRUE for all 20 of {2,3,4,5, 7,8,9,10, 12,13,14,15, 17,18,19,20, 22,23,24,25}; and the count of true over 0..25 is exactly 20.
  - Mapping coverage: for f in 0..4, c in 1..4, `joints_5x5_to_26[f][c]` is `thresholdable` and each of the 20 appears exactly once (catches a botched table move).
  - `clears_flags`: `(false, *, *)` → false; `(true, 0.0f, 0.5f)` → false; `(true, -1.0f, 0.5f)` → false (no-evidence miss sentinel); `(true, NAN, 0.5f)` → false; `(true, 0.012f, 0.5f)` → false (agreement == 0.5 exactly — tests_hand_joint_trust.cpp:28 pins agreement(0.012)==0.5, and `<` is strict); `(true, 0.013f, 0.5f)` → true; `(true, 0.5f, 0.5f)` → true (floor 0.3 < 0.5); `(true, 0.005f, 1.0f)` → true (agreement ≈ 0.985 < 1.0).
- [ ] **Step 2: Run to verify it fails** — register in CMake (Step 6), build → FAIL (headers not found).
- [ ] **Step 3: Create `hg_joint_map.hpp` + move the table** — cut `joints_5x5_to_26` (hg_sync.hpp:90-~130) verbatim into the new header (keep `constexpr`, add `#include "xrt/xrt_defines.h"`); `hg_sync.hpp` includes `hg_joint_map.hpp`. `grep -rn "joints_5x5_to_26" monado/src` must show the table once (map header) + its two users (hg_sync.cpp:593, new hook).
- [ ] **Step 4: Create `hg_joint_flags.hpp`** — `thresholdable` loops the table (columns 1..4 only); `clears_flags` as in Interfaces. File header comments cite design D5 + the `convert()` wrist-drop rationale.
- [ ] **Step 5: Knobs + hook in hg_sync.cpp**
  - Declarations after :47:
    ```c
    //! A3/4b: set per-joint validity from the stereo agreement (hg_joint_flags.hpp). Default off: flags stay
    //! uniform as today. The 0.5 default is a CANDIDATE (agreement 0.5 <=> miss > 12 mm); the harness sweeps it;
    //! a flip needs real footage (design D3).
    DEBUG_GET_ONCE_BOOL_OPTION(mercury_joint_flags, "MERCURY_JOINT_FLAGS", false)
    DEBUG_GET_ONCE_FLOAT_OPTION(mercury_joint_flags_min, "MERCURY_JOINT_FLAGS_MIN", 0.5)
    ```
  - Wiring with :2134-2146: no tuneable field needed — read the options inside the hook (they are `DEBUG_GET_ONCE` statics, cheap); do **not** add fields to `hg_tuneable_values`.
  - Hook (static function near `measure_stereo`):
    ```cpp
    //! A3/4b: honest per-joint flags. Clears the two VALID bits (keeps TRACKED, the xrt "was tracked,
    //! not valid now" state) on thresholded joints whose meeting is valid and below the threshold.
    //! hand_pose (:1592) and is_active are never touched; palm/wrist/metacarpals are not thresholdable.
    static void
    apply_joint_trust_flags(struct HandTracking *hgt, int hand, struct xrt_hand_joint_set *set)
    {
        if (!debug_get_bool_option_mercury_joint_flags()) {
            return;
        }
        const float min_agreement = debug_get_float_option_mercury_joint_flags_min();
        for (int f = 0; f < 5; f++) {
            for (int c = 1; c < 5; c++) {
                const int keypoint = 1 + f * 4 + (c - 1); // the mapping hand_joint_set_to_eigen_21 (:585-598) reads
                const Meeting &m = hgt->stereo[hand][keypoint];
                if (clears_flags(m.valid, m.miss, min_agreement)) {
                    set->values.hand_joint_set_default[joints_5x5_to_26[f][c]].relation.relation_flags &=
                        ~(enum xrt_space_relation_flags)(XRT_SPACE_RELATION_POSITION_VALID_BIT |
                                                         XRT_SPACE_RELATION_ORIENTATION_VALID_BIT);
                }
            }
        }
    }
    ```
    (`clears_flags`/`thresholdable` unqualified inside the namespace or via `using` — hg_sync.cpp already uses `JointTrust::` unqualified at :882-887.)
  - Call site: in the per-hand block that finalizes `put_in_set` (:1592-1620), after the fit has written the per-joint values. **Verify before placing:** (a) `put_in_set` aliases `out_xrt_hands[hand_idx]` (check ~:1560-1592) so the flags reach the backends; (b) `measure_stereo` runs unconditionally earlier in the same frame (so entries are this frame's, cleared when not `both`).
  - Include `hg_joint_flags.hpp` in hg_sync.cpp.
- [ ] **Step 6: Register the test + verify** — `list(APPEND tests tests_hand_joint_flags)` in the HANDTRACKING block (:56-66) + mercury include dir (pattern :296). Then: targeted test PASS; `ninja -C monado/build`; ctest → no new failures. **Default-off pin (Review Focus #5):** `grep -n "MERCURY_JOINT_FLAGS" monado/src/xrt/tracking/hand/mercury/hg_sync.cpp` — bool default `false`; with the env unset the hook returns immediately (zero behavior change). **OpenXR mirror (design 4a):** no code change in oxr_hand_tracking.c — :239 passes per-joint flags through unchanged (that is the intended honest signal for OpenXR apps), and the hook never touches `hand_pose` or `is_active`, so `location.isActive` is unaffected; confirm by reading :225-245 and noting it in the commit message.
- [ ] **Step 7: Propose commit** (⚠️ approval): "A3/4b: per-joint stereo-trust flags behind MERCURY_JOINT_FLAGS (default off)".

---

### Task 8: Recording-workflow verification + documentation (psvr2-test)

**Files:**
- Create: `psvr2-test/hands/TIER2.md`

**Interfaces:**
- Consumes: Task 5's harness; the existing capture/replay code (verified below — the doc must cite these exact sites).
- Produces: the single usage document Task 9 and the partner's future recording session rely on.

- [ ] **Step 1: Verify the capture path (no code)** — confirm by reading: `PSVR2_RECORD_CAMERA` option (psvr2.c:189-191), rate cap `PSVR2_RECORD_CAMERA_HZ` (:191), mode 0x10 request (:2255 comment + :2843-2845), writer error path (psvr2_camera_recorder.c:86). Note the :730 comment about the two runs that recorded nothing (a known-flaky area worth a warning line in the doc).
- [ ] **Step 2: Verify the replay path (no code)** — confirm `driver_ht_replay.c` and `hand_sim.cpp` input handling (`.pv2c` + calibration `.bin`; `extract_stereo_calib.py` for calibration; the two calibration bins live at `~/.config/monado/psvr2-calibration-*.bin`). **Do not run either binary on this machine** (they link ONNX Runtime — Global Constraints).
- [ ] **Step 3: Write `TIER2.md`** — sections: (1) Tier-2 harness usage (build, `--selftest`, `--sweep`, what each metric means, GPU-safety note: header-only, `ldd` clean); (2) capture procedure (`PSVR2_RECORD_CAMERA=/path/out.pv2c` + the HZ cap, expected log lines from :2843-2845, the flakiness warning); (3) real-footage A/B procedure (build with `MONADO_SRC`, run `driver_ht_replay`/`hand_sim` **only on a machine without the AI model on the GPU**, env-knob table: `MERCURY_NUM_FRAMES_BEFORE_DISPLAY`, `MERCURY_FINGER_TRUST`, `MERCURY_JOINT_FLAGS`, `MERCURY_JOINT_FLAGS_MIN`, `PSVR2_HT_HOLD_MS`, `PSVR2_HT_FIT_TRUST`, `PSVR2_HT_GLIDE` — each with its default and the task that introduced it); (4) the flip rule: defaults change only on a recorded A/B (design D3), results go in `docs/hand-tracking/mediapipe-improvements-results.md`. Every command in the doc cites the source line it came from.
- [ ] **Step 4: Verify the doc against the code** — re-grep each cited site; fix any drift.
- [ ] **Step 5: Propose commit** (⚠️ approval, psvr2-test, local): "TIER2.md: harness + capture/replay/A-B documentation".

---

### Task 9: Results doc — candidates, no flips

**Files:**
- Create: `PSVR2-DriverKit/docs/hand-tracking/mediapipe-improvements-results.md` (new directory; pattern: `docs/controller-tracking/implementation-results.md`)

**Interfaces:**
- Consumes: Task 5's saved sweep output (Step 5 of Task 5) and the units' measured rationale (hg_joint_trust.hpp comment; psvr2_hand_tracking.c:1087-1097).
- Produces: the record the future flip decision (and the FAH report's Stage-4 follow-up) reads.

- [ ] **Step 1: Re-run the harness fresh** — `./hands/build_tier2_sim.sh && ./hand_tier2_sim --selftest && ./hand_tier2_sim --sweep | tee /tmp/opencode/tier2-sweep-final.txt`; confirm exit 0.
- [ ] **Step 2: Write the results doc** — sections: (1) what shipped (Tasks 1-7, one line each + default-off/default-unchanged status); (2) **A1 sweep table** (n = 4/6/8/10: reacquisition latency ms at 60 Hz vs false-display frames per blip length) + candidate reading — explicitly *not* a flip; (3) **A2 on/off** (kick vs calm down-weight share) + the required note on why the default stays off (design Stage 3: "document any reason it was left off" — here: no real-footage evidence yet); (4) **A3 threshold sweep** (min ∈ {0.3..0.7}: share of joints cleared on synthetic occlusion) + candidate threshold reasoning; (5) flip status: **no default flipped — blocked on the partner's `.pv2c` recording** (design D3), pointer to TIER2.md §3; (6) raw sweep output appended.
- [ ] **Step 3: Full-suite verification** — `ninja -C monado/build && cd monado/build && ctest --output-on-failure`: exactly the three pre-existing failures; record the new pass count (baseline was 68/71 before the five new test binaries).
- [ ] **Step 4: Propose commit** (⚠️ approval): "hand-tracking: Tier-2 results, candidates recorded, defaults unchanged".
- [ ] **Step 5: Remind the partner** — the single unblock for every flip: record a `.pv2c` session (headset required; procedure in TIER2.md §2). Until then the effort ships conservative defaults + harness + knobs, by design.

---

## Self-Review (run against the spec)

1. **Spec coverage:** Stage 1 → Tasks 1, 2, 3 (extractions incl. fit-error trust), 5 (harness), 8 (recording wiring); Stage 2 (A1) → Task 4 + harness sweep; Stage 3 (A2) → harness `trust_ab` + Task 9 §3 (no code — the knob exists); Stage 4a → Task 6 (incl. the OpenXR-path verification in Task 7 Step 6 — no oxr code change needed because the hook never touches hand_pose/is_active and oxr passes flags through); Stage 4b → Task 7; "what ships now vs waits" → Global Constraints + Task 9 §5. A4/C1-C3/B1 → explicitly out (spec non-goals). ✔
2. **Step scan:** each step writes one reasonable thing; formulas appear only where the formula *is* the pinned decision (Tasks 1-3, 6, 7); no "handle edge cases"-style lines. ✔
3. **Type consistency:** `DisplayGate::displayable(int, size_t)` (T1) == harness use (T5); `psvr2_ht_fit_trust(float, float)` (T2); `psvr2_ht_hold(int64_t, int64_t, int64_t)` + `psvr2_ht_filter_restart(int64_t, int64_t, int64_t)` (T3); `features_up(const HandJoints&)` / `features_up(const skel::Joints&)` (T6, both call sites in ovrn_hand.hpp pass exactly those types); `thresholdable(xrt_hand_joint)` / `clears_flags(bool, float, float)` (T7) == `apply_joint_trust_flags` body == harness `flags_sweep` inline equivalence. ✔
4. **Review Focus:** all five failure modes have a named owning test (header). ✔
5. **Proportion:** plan ≈ spec length × 2.5 for 9 tasks with exact values — the density is in pinned formulas and test values, not prose. ✔
