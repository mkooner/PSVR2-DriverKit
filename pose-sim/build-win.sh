#!/usr/bin/env bash
# Windows (MinGW-w64 cross) build of pose_sim — the Windows counterpart of build.sh.
# Pose-filter jitter vs ground truth; compiles the driver's real pose filter
# (psvr2_pose_filter.c) — all platform-neutral (T10-verified, zero diagnostics).
# Linux invocation mirrored (build.sh):
#   gcc -std=c11 -O2 $INC -c "$R/src/xrt/drivers/psvr2/psvr2_pose_filter.c" -o pose_filter.o
#   g++ -std=c++17 -O2 $INC pose_sim.cpp pose_filter.o -o pose_sim \
#       "$B/src/xrt/auxiliary/tracking/libaux_tracking.a" ... libaux_math.a libaux_util.a
#       libaux_os.a -lpthread -lm
# NOTE: build.sh also builds steamvr_sim — out of scope for the Windows port
# (task-15b covers the four replay harnesses; steamvr_sim can be added the same way).
# Windows deltas (documented in task-15b report):
#   - cross toolchain x86_64-w64-mingw32-gcc/g++ 16.2 (same as the monado-win-ht tree)
#   - -static (matches monado-win-ht CMAKE_EXE_LINKER_FLAGS; replaces -lpthread)
#   - libcjson.a added: aux_util statics carry cJSON_* refs (nm-verified)
# Env overrides: MONADO_SRC, MONADO_BUILD_DIR, WIN_PREFIX, HARNESS_OUT.
set -e
cd "$(dirname "$0")"
R="${MONADO_SRC:-$PWD/../monado}"
B="${MONADO_BUILD_DIR:-/mnt/NVME/AI-Models/DriverKit-Windows/build_tools/out/monado-win-ht}"
P="${WIN_PREFIX:-/mnt/NVME/AI-Models/DriverKit-Windows/build_tools/prefix}"
OUT="${HARNESS_OUT:-/mnt/NVME/AI-Models/DriverKit-Windows/build_tools/out/harness-win}"
CC=x86_64-w64-mingw32-gcc
CXX=x86_64-w64-mingw32-g++
OBJ="$OUT/obj/pose_sim"
mkdir -p "$OBJ"

# Same include set as build.sh, eigen3 from the isolated prefix.
INC="-I$R/src/xrt/include -I$R/src/xrt/auxiliary -I$R/src/xrt/drivers/psvr2 -I$B/src/xrt/include -isystem $P/include/eigen3"

$CC -std=c11 -O2 $INC -c "$R/src/xrt/drivers/psvr2/psvr2_pose_filter.c" -o "$OBJ/pose_filter.o"
$CXX -std=c++17 -O2 $INC pose_sim.cpp "$OBJ/pose_filter.o" -o "$OUT/pose_sim.exe" \
	-static \
	"$B/src/xrt/auxiliary/tracking/libaux_tracking.a" \
	"$B/src/xrt/auxiliary/math/libaux_math.a" \
	"$B/src/xrt/auxiliary/util/libaux_util.a" \
	"$B/src/xrt/auxiliary/os/libaux_os.a" \
	"$P/lib/libcjson.a" -lm
echo built "$OUT/pose_sim.exe"