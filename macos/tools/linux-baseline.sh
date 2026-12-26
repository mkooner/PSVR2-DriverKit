#!/usr/bin/env bash
# PSVR2-DriverKit — Linux baseline for the macOS port.
#
# Run this on a LINUX PC (the owner's), not on the Mac. It builds the Monado fork at the
# project's base commit and runs the test suite twice, capturing everything into one file
# to hand back to the lead. That file is the regression reference: after the macOS changes
# land, the same build+tests must produce the same results, or we broke Linux.
#
#   ./linux-baseline.sh            # clone, build, test, capture to ~/psvr2-baseline/
#
# What it builds (matches build-driver.sh, minus the SteamVR plugin and hand tracking, which
# the ctest suite does not use and which only add build time and failure modes):
#   PSVR2 driver, Sense driver, simulated driver, monado-service, OpenXR runtime, all tests.
# Deviations from build-driver.sh, stated on purpose:
#   - XRT_FEATURE_STEAMVR_PLUGIN=OFF  (the SteamVR plugin is not exercised by ctest; its
#     Steam-runtime detection would fail on a PC without Steam)
#   - hand tracking OFF (OpenCV/onnxruntime not needed for the core baseline; the hand
#     tracking tests are M5 work)
# If you want the full shipped configuration instead, run ./build-driver.sh and ctest by hand.
#
# Needs: git, and internet. install-deps.sh asks for your password (sudo) to install the
# build packages. Supported distros: Arch, Debian/Ubuntu, Fedora.
set -u

COMMIT=8052f3ee74dfd5c44450e1ea7c8f036fe59c97a3
REPO_URL=https://github.com/mkooner/PSVR2-DriverKit.git
WORK="${HOME}/psvr2-baseline"
SRC="$WORK/source"
BUILD="$SRC/build"
OUT="$WORK/baseline-$(date +%Y%m%d-%H%M%S).txt"

mkdir -p "$WORK"
# Everything printed is also written to the output file.
exec > >(tee "$OUT") 2>&1

echo "== PSVR2-DriverKit Linux baseline =="
echo "started: $(date -Is)"
echo "output file: $OUT"

echo
echo "--- system ---"
uname -a
[ -r /etc/os-release ] && . /etc/os-release && echo "distro: ${PRETTY_NAME:-unknown}"
echo "arch: $(uname -m)   cpus: $(nproc 2>/dev/null || echo '?')"
free -h 2>/dev/null | head -2
echo "cc:   $(cc --version 2>/dev/null | head -1)"
echo "c++:  $(c++ --version 2>/dev/null | head -1)"
echo "cmake: $(cmake --version 2>/dev/null | head -1)"
echo "ninja: $(ninja --version 2>/dev/null || echo 'not found')"
echo "python3: $(python3 --version 2>&1)"

echo
echo "--- get the source at $COMMIT ---"
if [ ! -d "$SRC/.git" ]; then
	echo "cloning $REPO_URL (this is a one-time ~60 MB download)"
	git clone "$REPO_URL" "$SRC" || { echo "ERROR: clone failed"; exit 1; }
fi
cd "$SRC" || exit 1
git checkout "$COMMIT" 2>&1 | tail -2 || { echo "ERROR: cannot check out $COMMIT"; exit 1; }
echo "HEAD now: $(git rev-parse HEAD)"
git log -1 --format='commit %h  %cd  %s' --date=iso
ACTUAL="$(git rev-parse HEAD)"
if [ "$ACTUAL" != "$COMMIT" ]; then
	echo "ERROR: expected $COMMIT but got $ACTUAL — the baseline would be for the wrong code"
	exit 1
fi

echo
echo "--- install build dependencies (asks for your password) ---"
if [ -x ./install-deps.sh ]; then
	./install-deps.sh --no-hand-tracking || echo "NOTE: install-deps.sh returned an error; continuing in case the packages are already present"
else
	echo "ERROR: install-deps.sh not found in the repo"
	exit 1
fi

echo
echo "--- configure (Monado, PSVR2 + Sense + simulated, tests on) ---"
cmake -S "$SRC/monado" -B "$BUILD" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo \
	-DXRT_FEATURE_STEAMVR_PLUGIN=OFF -DXRT_FEATURE_SERVICE=ON -DXRT_FEATURE_OPENXR=ON \
	-DXRT_BUILD_DRIVER_PSVR2=ON -DXRT_BUILD_DRIVER_PSSENSE=ON -DXRT_BUILD_DRIVER_SIMULATED=ON \
	-DXRT_HAVE_GST=OFF -DXRT_HAVE_SDL2=OFF -DXRT_OPENCV_HIGHGUI=OFF \
	-DXRT_FEATURE_DEBUG_GUI=OFF -DXRT_FEATURE_SLAM=OFF -DXRT_FEATURE_RENDERDOC=OFF \
	-DXRT_HAVE_BLUETOOTH=OFF -DXRT_HAVE_HIDAPI=OFF -DXRT_HAVE_REALSENSE=OFF -DXRT_BUILD_DRIVER_EUROC=OFF \
	-DXRT_FEATURE_RECOLOR_CAMERA=OFF -DXRT_HAVE_OPENCV=OFF -DXRT_HAVE_ONNXRUNTIME=OFF
CFG=$?
echo "configure exit: $CFG"
if [ "$CFG" -ne 0 ]; then
	echo "ERROR: configure failed. The lines above name the missing package; install it and re-run."
	exit 1
fi

echo
echo "--- build (this is the long part) ---"
ninja -C "$BUILD"
BUILD_RC=$?
echo "build exit: $BUILD_RC"
if [ "$BUILD_RC" -ne 0 ]; then
	echo "ERROR: build failed; the compiler errors are above in this same file"
	exit 1
fi

echo
echo "--- ctest, run 1 ---"
( cd "$BUILD" && ctest --output-on-failure )
echo "ctest run 1 exit: $?"
echo
echo "--- ctest, run 2 (same build; finds tests that flap) ---"
( cd "$BUILD" && ctest --output-on-failure )
echo "ctest run 2 exit: $?"

echo
echo "--- the full test list (names only) ---"
( cd "$BUILD" && ctest -N )

echo
echo "== done =="
echo "Hand this file back to the lead:  $OUT"
echo "It contains: system info, the exact commit, configure/build exit codes, both ctest runs,"
echo "and the test list. Known expected failure: tests_joint_estimator (fails on Linux too;"
echo "it is not a regression)."
