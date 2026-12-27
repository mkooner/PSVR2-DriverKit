#!/bin/bash
# Copyright 2026, PSVR2-DriverKit contributors (macOS port)
# SPDX-License-Identifier: BSL-1.0
#
# WP-10 (macOS port): standalone dev loop for tests_psvr2_simulated_motion — the SIMULATED
# headset motion test. SIMULATED ONLY: no headset, no USB, nothing here talks to hardware.
#
# This is a development convenience, NOT the project's build: it compiles this worktree's
# psvr2.c (with the XRT_OS_OSX-guarded psvr2_sim_* decode seams) and the test against the main
# checkout's completed build-macos/ — its headers, generated files and static libraries, which
# are the same sources on this branch — so the decode path can be iterated on in seconds instead
# of a 15-20 minute locked build. The link order puts the test's own psvr2.o first, so the
# driver code under test is THIS worktree's; the archive's psvr2.o is never pulled in.
#
# The real proof is the same test inside the project build (see macos/tests/headset_sim/README.md):
#
#   macos/tools/with-build-lock.sh macos/build-macos.sh --test
#   ctest --test-dir build-macos -R tests_psvr2_simulated_motion --output-on-failure
#
# Usage:
#   standalone-dev.sh [REPO] [WORKTREE]
#     REPO      main checkout with a completed build-macos/
#               (default: the main checkout that this worktree belongs to)
#     WORKTREE  the checkout holding these tests (default: where this script lives)
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
REPO="${1:-$(cd "$(git -C "$HERE" rev-parse --path-format=absolute --git-common-dir)/.." && pwd)}"
WORKTREE="${2:-$(cd "$HERE/../../.." && pwd)}"
BUILD="$REPO/build-macos"
OUT="$(mktemp -d "${TMPDIR:-/tmp}/wp10-standalone.XXXXXX")"

echo "SIMULATED headset test (WP-10) — standalone dev loop; no headset, no USB, no hardware"
echo "  REPO     = $REPO"
echo "  WORKTREE = $WORKTREE"
echo "  out      = $OUT"

test -f "$BUILD/compile_commands.json" || {
	echo "error: $BUILD/compile_commands.json not found — build the main checkout first (macos/build-macos.sh)" >&2
	exit 1
}

# The two source paths to mirror: the driver's psvr2.c and the closest existing test
# (tests_psvr2_pose_filter.cpp — same includes the driver's tests get).
SRC_PATHS="$(python3 - "$BUILD/compile_commands.json" <<'PYEOF'
import json, sys
with open(sys.argv[1]) as f:
    db = json.load(f)
psvr2 = test = None
for e in db:
    if e["file"].endswith("psvr2/psvr2.c"):
        psvr2 = e
    if "tests_psvr2_pose_filter.cpp" in e["file"]:
        test = e
if psvr2 is None or test is None:
    sys.exit("compile_commands.json lacks a psvr2.c or tests_psvr2_pose_filter.cpp entry")
print(psvr2["file"])
print(test["file"])
PYEOF
)"
PSVR2_SRC="$(printf '%s\n' "$SRC_PATHS" | sed -n 1p)"
MAIN_TEST_SRC="$(printf '%s\n' "$SRC_PATHS" | sed -n 2p)"

# The driver: same flags as the main build, this worktree's source, object into $OUT.
# XRT_OS_OSX comes from xrt_config_os.h (auto-detected on __APPLE__), so the psvr2_sim_*
# seams compile here exactly as they do in the project build.
echo "== compiling $WORKTREE psvr2.c (with the psvr2_sim_* seams)"
eval "$(python3 - "$BUILD/compile_commands.json" "$PSVR2_SRC" "$WORKTREE" "$OUT" <<'PYEOF'
import json, sys
db_path, src, worktree, out = sys.argv[1:5]
with open(db_path) as f:
    db = json.load(f)
cmd = next(e["command"] for e in db if e["file"] == src)
cmd = cmd.replace(" -o src/xrt/drivers/CMakeFiles/drv_psvr2.dir/psvr2/psvr2.c.o",
                  " -o " + out + "/psvr2.o")
cmd = cmd.replace(" -c " + src, " -c " + worktree + "/monado/src/xrt/drivers/psvr2/psvr2.c")
print(cmd)
PYEOF
)"

# The test: the pose-filter test's flags, plus this directory (sim_headset.h) and libusb's
# headers (psvr2.h includes <libusb.h>).
echo "== compiling tests_psvr2_simulated_motion.cpp"
eval "$(python3 - "$BUILD/compile_commands.json" "$MAIN_TEST_SRC" "$HERE" "$OUT" <<'PYEOF'
import json, sys
db_path, src, here, out = sys.argv[1:5]
with open(db_path) as f:
    db = json.load(f)
cmd = next(e["command"] for e in db if e["file"] == src)
cmd = cmd.replace(" -o tests/CMakeFiles/tests_psvr2_pose_filter.dir/tests_psvr2_pose_filter.cpp.o",
                  " -o " + out + "/tests_psvr2_simulated_motion.o")
cmd = cmd.replace(" -c " + src, " -c " + here + "/tests_psvr2_simulated_motion.cpp")
cmd += " -I" + here + " -I/opt/homebrew/include/libusb-1.0"
print(cmd)
PYEOF
)"

# Link: the test's own psvr2.o FIRST (its symbols win; the archive's psvr2.o is never pulled in),
# then the test object, then the main build's libraries — the set drv_psvr2 links
# (src/xrt/drivers/CMakeLists.txt:280-292), plus catch2 and libusb.
echo "== linking"
/usr/bin/c++ -o "$OUT/tests_psvr2_simulated_motion" \
	"$OUT/psvr2.o" "$OUT/tests_psvr2_simulated_motion.o" \
	"$BUILD/src/xrt/drivers/libdrv_psvr2.a" \
	"$BUILD/src/xrt/auxiliary/math/libaux_math.a" \
	"$BUILD/src/xrt/auxiliary/util/libaux_util.a" \
	"$BUILD/src/xrt/auxiliary/os/libaux_os.a" \
	"$BUILD/src/xrt/auxiliary/tracking/libaux_tracking.a" \
	"$BUILD/src/xrt/tracking/constellation/libconstellation.a" \
	"$BUILD/src/xrt/auxiliary/util/libaux_util_scribble.a" \
	"$BUILD/src/xrt/auxiliary/util/libaux_util_sink.a" \
	"$BUILD/src/xrt/base/libbase.a" \
	"$BUILD/src/external/libxrt-external-catch2.a" \
	-L/opt/homebrew/lib -lusb-1.0 -lceres

echo "== running (SIMULATED)"
"$OUT/tests_psvr2_simulated_motion" --success
echo "== PASS: $OUT/tests_psvr2_simulated_motion (dev loop only — prove it in the project build too)"