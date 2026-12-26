# Simulated headset motion tests (WP-10)

**SIMULATED ONLY.** No headset, no USB, no hardware attached or claimed. Every binary, test name and
log line here says "simulated" on purpose; the evidence level is *unit tested / simulated*, never
hardware. These tests check the PS VR2 driver's decoding and pose filtering against motion **we made
up**, so they pin the driver to its own documented convention — whether that convention matches the
physical headset is a confirm-on-hardware item (see `docs/macos-port/reports/WP-10.md`).

## What is here

| File | What it is |
|---|---|
| `tests_psvr2_simulated_motion.cpp` | The 13 test cases: still head, turning left/right, translation, quaternion double cover, re-centering, IMU axes and signs, lost tracking (four flavours), u32 VTS wrap, u16 IMU timestamp + shared-VTS spacing. Includes the `Pump` that models the wire order. |
| `sim_headset.h` | The harness: a fake `psvr2_hmd` (mirrors `psvr2_hmd_create` minus USB, every line cited), the packet encoders (each the documented inverse of the driver's mapping, with the `psvr2.c` line it inverts), an independent int64 clock whose u32/u16 fields wrap naturally, and the feed helpers. |
| `CMakeLists.txt` | The `tests_psvr2_simulated_motion` target; hooked into the Monado build by one `if(APPLE AND XRT_BUILD_DRIVER_PSVR2)` line in `monado/tests/CMakeLists.txt`. |
| `standalone-dev.sh` | The fast dev loop: compiles this worktree's `psvr2.c` + the tests against the **main checkout's** build (`build-macos/compile_commands.json` for flags, its static libs to link), runs the binary. No full Monado build needed — seconds, not minutes. |

## How it works

The driver's decode entry points — `process_status_report` (psvr2.c:611), `process_imu_record`
(psvr2.c:483) and `process_slam_record` (psvr2.c:1171) — are `static` with no external entry point, so
a **test-only seam** was added to `psvr2.c`: two `psvr2_sim_process_*` wrappers inside
`#ifdef XRT_OS_OSX`, purely additive (no existing line changed, the driver never calls them,
Linux/Windows strip to byte-identical). The tests feed raw 512-byte SLAM records and 1016-byte status
reports (32-byte header + 41 x 24-byte IMU records; 1024 bytes is the USB transfer size) through those
wrappers into the driver's real
decoding, then compare the decoded poses against the motion that was encoded.

The wire order is modelled faithfully: IMU records stream in 41-record status reports arriving at
their last sample's host time (so the driver's back-dating recovers each sample exactly), and a SLAM
record is **delivered ~8 ms (16 samples) after its own timestamp** — once the IMU frontier has passed
it, which is the regime the pose filter's history interpolation is built for
(psvr2_pose_filter.c:680). Getting this latency wrong showed up as a ~2.4° filter lag during turns;
it is the single most important thing to keep faithful if you change the feed.

Ground truth inverts the driver's documented mappings (`psvr2.c:1192-1198` SLAM axes,
`psvr2.c:528-534` IMU axes, quaternion double cover), and timestamp expectations are built from an
independent int64 clock — never from the u32/u16 fields — so wrap handling is genuinely tested, not
assumed.

## Running

**Fast dev loop** (needs the main checkout's completed build, e.g.
`~/Documents/Code/PSVR2-DriverKit/build-macos/`):

```sh
macos/tests/headset_sim/standalone-dev.sh
```

**Real build + ctest** (under the build lock; first build in a fresh worktree ~15-20 min):

```sh
macos/tools/with-build-lock.sh macos/build-macos.sh --test
ctest --test-dir build-macos -R tests_psvr2_simulated_motion --output-on-failure
```

Run a single case with Catch2 name filters (commas split filters — use wildcards):

```sh
./build-macos/tests/headset_sim/tests_psvr2_simulated_motion "*turning left*" --success
```

(`--success` shows the passing tests' `INFO` lines with the measured errors.)

## Tolerances

Three tiers, and why (full reasoning in the WP-10 report):

1. **Raw decode** (`last_slam_pose`, IMU fields) and the decode-path orientation: exact or
   float-rounding-tight (2e-5 m / 1e-3 deg) — the packets carry those very values, so byte order,
   axis mapping and timestamp accumulations must come back unchanged. Timestamp accumulations are
   checked with exact integer equality against the independent clock.
2. **Filter outputs** (`hmd->pose.position`, `psvr2_pose_filter_get`, predictions): millimetre/degree
   bounds carrying the filter's own convergence transients (alpha-beta on SLAM, accelerometer fusion,
   correction blending). Measured margins are large — e.g. still-head hold 2e-5 m against a 1 mm
   bound, held-position model 0.02 mm against 3 mm.
3. **Synthetic inputs are noiseless** (plus the ±10 µm per-record wiggle a real still head has, so
   the stuck detector is not tripped by design): these tests check decode and prediction mechanics,
   not headset accuracy.

## Traps learned (read before editing)

- C++ includes: standard headers **before** `psvr2.h` (its `extern "C"` wrapper plus
  `m_mathinclude.h`'s `<cmath>` breaks C++ templates otherwise); `psvr2_constellation_tracking.h`
  needs an `extern "C"` wrap here (the header has no guard).
- `angle_between` must divide the quaternion dot by both norms: float32 quaternion norms measure
  1 ± 1.8e-8, and `acos` amplifies that into fake 0.02-0.04° errors.
- Catch2 v3 `INFO` is stream-style (`INFO("x" << y)`); chained comparisons are not allowed inside
  `CHECK`.
- "Still" phases must carry `record_jitter`: byte-identical positions trip the stuck detector by
  design (psvr2_slam_watch.h:26 — 15372 worn poses never repeat). Only the frozen-position case
  keeps its frozen phase byte-identical (that is the pathology under test).
- The test links the real `drv_psvr2` archive; in the standalone loop the test's own `psvr2.o` must
  come **first** on the link line so its symbols win over the archive's.
- `feed_slam` passes 512 = `sizeof(slam_usb_record)` — matching `slam_xfer_cb`'s
  `actual_length == 512` condition; a different length is silently dropped by the driver.