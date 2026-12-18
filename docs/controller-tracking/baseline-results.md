# Baseline results — controller tracking reliability

Date: 2026-12-17. Repo: `main` @ 9b8b118db (clean tree, no local changes at baseline).
All numbers below were measured on this machine; commands in §6.

## 1. Build and test baseline

Build: `cmake -S monado -B monado/build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo`
with the build-driver.sh driver flags (PSVR2 + pssense + simulated drivers, SteamVR
plugin, service, tests; GST/SDL2/DebugGUI/SLAM/RealSense/HIDAPI/Bluetooth/Recolor off;
BIGCERES + constellation tracking ON). `ninja`: **831/831 targets built** (incl.
`driver_monado_psvr2.so`, `monado-service`, all test binaries).

ctest: **68/71 pass** (61 s). Pre-existing failures on clean main, none caused by this
work:

| Test | Result | Relevance |
|---|---|---|
| `tests_joint_estimator` | FAIL — 9× `CHECK_FALSE(found)` at tests_joint_estimator.cpp:176 | **Tracking-relevant.** The false-positive guard "doesn't take the other device's spare LEDs after a loss": the joint estimator accepts a pose while the device is hidden (1 s) / few-LED (0.5 s) with another device 10 cm away. A false-positive risk in exactly the two-controllers-close scenario. Investigate in Phase 1/3. |
| `tests_ovrn_camera` | FAIL under ctest, PASSES standalone (1138 assertions) | Environment-dependent (reads vrcompositor log paths). Not tracking. |
| `tests_psvr2_hand_interaction` | FAIL — 2 assertions (:776-777) | Gesture recognition (grab/click on ClosedFist). Not tracking. |

## 2. Replay baseline (current code, real recorded datasets)

`ct_replay` (deterministic, single-threaded) replaying the four Dec 13 recordings
(camera blob datasets + Sense IMU CSVs) through the real tracker:

| Dataset | Length | Camera frames | dev0 fix% (gaps >0.1 s) | dev1 fix% (gaps) | jumps |
|---|---|---|---|---|---|
| 200132 | 23.2 s | 2,679 | 99% (0) | 49% (7 gaps, 5.8 s) | 0 |
| 203924 | 86.1 s | 14,972 | 94% (11 gaps, 5.9 s) | 91% (17 gaps, 8.2 s) | 0 |
| 215431 | 46.3 s | 8,376 | **15% (49 gaps, 23.8 s)** | 75% (25 gaps, 11.1 s) | 2 (max 0.39 m) |
| 220450 | 41.9 s | 7,784 | 69% (26 gaps, 15.8 s) | 73% (23 gaps, 13.3 s) | 0 |

Per-camera-frame processing (fast+slow, deterministic): mean 902–1,096 µs,
p50 631–741, p95 1,464–4,125, p99 5,810–10,918, max 16,829–25,378 µs.
The heavy tail (p99/max) is the lost-device search frames.

Note: "frames solved both live and in replay: 0" for all datasets — the live tracker
did not solve these frames during the original recording; these recordings capture
sessions with poor live tracking (they were recorded for analysis).

## 3. Oracle analysis — what was in the pictures during losses

losscheck `oracle.py` over the three long datasets (148 losses, 3,171 loss exposures),
then `orep/whydark/near/blur/rim`:

**Loss exposure categories (orep.py):**

| Share | Category | Meaning |
|---|---|---|
| **49.0%** | right pose there, ≥6 LEDs | The correct pose was recoverable from ≥6 visible LEDs — **the tracker missed clearly visible LEDs. Primary target.** |
| 20.7% | 4+ free spots, no pose fits | Blobs present but nothing consistent with the LED model (false positives / unidentifiable) |
| 14.9% | 1–3 free spots | Barely anything visible |
| 11.4% | no spots at all | Genuinely invisible (occlusion / out of view) |
| 4.0% | right pose there, 4–5 LEDs | Partially visible |

- 78 of 148 losses (40.1 s of 72.8 s loss time) had the right pose present in ≥half
  their pictures.
- Gyro error over losses: median 3.4°, p90 6.5° — IMU is accurate enough; the failures
  are not IMU drift.
- Speed before loss: median 1.4 m/s.
- Pictures in a row with the right pose present just before re-found: median 6, p90 23
  — the tracker was missing visible LEDs right up to the moment of recovery.

**whydark.py (expected vs got, per loss):** the dominant bucket across all three
datasets is "expected ≥8 LEDs | got 4+" with the nearest camera at **0.15–0.3 m**
(1,084 exposures in 215431 alone), plus "expected ≥8 | got 0" (72–113 exposures per
dataset) — LEDs geometrically in view, none seen: consistent with the LEDs not being
lit at the sampled exposure (blink-timing/LED-sync), not occlusion.

**near.py (by distance):** LEDs expected are seen 91–99% at every distance including
12.5–35 cm — close-range geometric invisibility is NOT the mechanism; the problem is
acceptance/identification at close range.

**rim.py (by off-axis angle) — the visibility cliff:**

| Angle from camera axis | LEDs on a spot |
|---|---|
| 0–74° | 95–98% |
| 74–78° | 85.3% |
| 78–82° | 57.9% (cam0/1: 44–48%) |
| 82–86° | 37.3% (cam0/1/3: 24–31%) |
| 86–90° | 0.9% |

Sam's losses sit exactly on this cliff: median 72° off camera axis at loss, p90 90°
(§4). Edge clutter is also largest there (22–39 k stray spots per ring in the
recordings), so edge matches are both rarer and riskier.

**blur.py (by speed, tracked pictures):** expected-LEDs-seen stays 93–96% from 0 to
9 m/s; spot size grows 8→17 px with speed. Motion blur alone does not remove LED
visibility even at 3–9 m/s. The "dark in plain view" loss list shows the signature
pattern: 7–16 LEDs expected, **0 seen for 100–1,000 ms**, then suddenly 16–30 seen
(more than expected) at recovery — consistent with blink-phase (LED sync) loss and
re-lock, matching the live logs' "checking the LED timing" recovery lines.

## 4. Sam's live logs (Dec 15–17, the user-provided archives)

From `/tmp/opencode/psvr2-logs/logs` (31 sessions, 852,804 exposures):

- **Weighted found share 89.66%** (target ≥95%); best session 93.03%; 40.6% of
  exposures in minutes below 90%.
- 919 loss events: median duration 0.55–1.0 s, p90 ~3 s; LED match at loss median
  0.97 (losses are sudden); 46% within 0.25 m of a camera; median 72° off camera axis;
  median speed 0.32 m/s.
- **Recovery snaps**: re-acquired pose median 16 cm / p90 92 cm off (worst 95 cm after
  a 3.4 s loss).
- **Drops**: Dec 15 had 3,363 fast + ~19,800 slow sample drops; Dec 16/17 had ~0.
  Dec 15 shows the runaway state: "searches 300 found 0" per device per 5 s with 602
  slow drops in the same 5 s (one session: 17,266 slow drops). Tracker code is
  identical between the Dec 15 and Dec 16/17 builds (verified via git) — a runtime
  state, not a code regression. Queues are single-slot
  (t_constellation_tracker.cpp:1131, :5131): a drop = processing thread slower than
  the incoming camera rate.
- Search rejection counters over 3 days: IMU-up 17.5 M, out-of-range 3.4 M,
  too-few-LEDs 1.9 M — the IMU-up gate dominates candidate rejection; whether it is
  over-rejecting correct poses is not yet calibrated (calibrate.py needs a candidate
  dump mode ct_replay does not currently have).
- Stale-velocity defect: 385 m/s reported after a 135 s loss.

## 5. Failure-mode synthesis (evidence-backed)

1. **Runaway lost-device search** saturates the slow thread → sample drops (Dec 15
   pattern). Existing throttles (every-4th-sample, 500 ms same-blob memo) are defeated
   by small head motion and LED-timing probes.
2. **LED blink-timing (sync) failures**: LEDs in view but dark at the sampled exposure
   → loss → 0.5–2 s recovery via timing re-probe. The "dark in plain view" signature
   and the "expected ≥8 | got 0" bucket.
3. **Edge-of-view**: LED visibility collapses 95%→37% across 74–86°; losses occur at
   median 72° off-axis, right at the cliff, amid the most clutter.
4. **Near-field partial acceptance**: at 0.15–0.3 m, 8+ LEDs expected but few
   accepted, despite 94–99% geometric visibility — identification/fit/size handling
   at close range (blob size cap exception needs a pose <300 ms old, which a lost
   controller may not have).
5. **Recovery snaps** (16 cm median / 92 cm p90) and **stale prediction velocity**.
6. **False-positive risk** with two controllers close together (failing
   tests_joint_estimator on clean main).

Uncertain / needs more measurement:
- Whether the IMU-up gate over-rejects correct poses during losses (needs candidate
  dumps; calibrate.py ready but the dump mode is missing from ct_replay).
- The exact LED-sync failure trigger (drift? Bluetooth command delay? count-calibration
  hold?) — the live logs show the recovery probe but not the cause.
- Sam's Dec 15–17 sessions have no recorded datasets; exact replay of those sessions
  needs a RECORD_DATASET capture on his machine.

## 6. Reproduction commands

```sh
# build + tests
cmake -S monado -B monado/build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DXRT_FEATURE_STEAMVR_PLUGIN=ON -DXRT_FEATURE_SERVICE=ON -DXRT_FEATURE_OPENXR=ON \
  -DXRT_BUILD_DRIVER_PSVR2=ON -DXRT_BUILD_DRIVER_PSSENSE=ON -DXRT_BUILD_DRIVER_SIMULATED=ON \
  -DXRT_HAVE_GST=OFF -DXRT_HAVE_SDL2=OFF -DXRT_OPENCV_HIGHGUI=OFF -DXRT_FEATURE_DEBUG_GUI=OFF \
  -DXRT_FEATURE_SLAM=OFF -DXRT_FEATURE_RENDERDOC=OFF -DXRT_HAVE_BLUETOOTH=OFF \
  -DXRT_HAVE_HIDAPI=OFF -DXRT_HAVE_REALSENSE=OFF -DXRT_BUILD_DRIVER_EUROC=OFF \
  -DXRT_FEATURE_RECOLOR_CAMERA=OFF
ninja -C monado/build
ctest --test-dir monado/build --output-on-failure

# replay baseline (per dataset d in 200132 203924 215431 220450)
L=~/Documents/Claude/Monado/psvr2-test/logs
MONADO_SRC=$PWD/monado MONADO_BUILD_DIR=$PWD/monado/build ctreplay/build.sh
CT_TRACE=/tmp/opencode/replay-baseline/tr-$d.txt \
  ctreplay/ct_replay $L/dataset-20261213-$d $L/sense-20261213-$d-L.csv \
  $L/sense-20261213-$d-R.csv /tmp/opencode/replay-baseline/tr-$d.csv

# oracle analysis
cp ctreplay/losscheck/truth.py /tmp/opencode/replay-baseline/
# trace files renamed tr-20261213-$d.txt
cd ctreplay/losscheck
python3 oracle.py /tmp/opencode/replay-baseline $L 20261213-$d
python3 orep.py /tmp/opencode/replay-baseline
python3 whydark.py /tmp/opencode/replay-baseline $L 20261213-$d
python3 near.py /tmp/opencode/replay-baseline $L
python3 blur.py /tmp/opencode/replay-baseline $L 20261213-$d
python3 rim.py /tmp/opencode/replay-baseline $L
```