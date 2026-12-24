#!/usr/bin/env bash
# Windows (MinGW-w64 cross) build of hand_replay — the Windows counterpart of build.sh.
# Offline Mercury hand tracking prototype (.pv2c replay).
# Linux invocation mirrored (build.sh):
#   gcc -O2 -c -I$R/src/external/bcdec bcdec_impl.c -o bcdec_impl.o
#   g++ -std=c++17 -O2 -D_GNU_SOURCE $INC hand_replay.cpp bcdec_impl.o -o hand_replay
#       -Wl,--start-group $LIBS -Wl,--end-group
#       -lopencv_core -lopencv_imgproc -lonnxruntime -lpthread -lm -ldl
# Windows deltas (documented in task-15b report):
#   - cross toolchain x86_64-w64-mingw32-g++ 16.2 (same as the monado-win-ht tree)
#   - -static (matches monado-win-ht CMAKE_EXE_LINKER_FLAGS)
#   - no -lonnxruntime: ONNX Runtime is runtime-LoadLibrary'd via aux_onnx's T3
#     LoadLibraryW seam (onnxruntime headers at compile time only); onnxruntime.dll
#     placement is a deploy/runtime concern (task-15b report §runtime prerequisites)
#   - no -ldl (meaningless on Windows)
#   - OpenCV 5.1.0 statics (libopencv_*510.a) + their 3rdparty statics; imgcodecs
#     added beyond the Linux core+imgproc pair because the mercury statics carry
#     cv::imwrite refs (nm-verified) — harmless superset, same resolution order
#   - geometry+flann added beyond the Linux pair: OpenCV 5's imgproc drawing.cpp
#     carries cv::projectPoints refs (geometry module in OpenCV 5, nm-verified)
#     and geometry's usac carries cv::flann refs (flann module, link-verified)
#   - ole32 for core's CoCreateGuid ref (link-verified)
#   - libcjson.a added: aux_util statics carry cJSON_* refs (nm-verified)
#   - libhand_diag.a added: the mercury statics call t_hand_diag_on/put
#     unconditionally (hg_sync.cpp/hg_model.cpp; nm+ld-verified) and t_hand_diag.c
#     builds into its own libhand_diag.a target in the merged tree. (build.sh's
#     LIBS list predates that split; driver_ht_replay's build_driver_replay.sh
#     already lists hand_diag — this mirrors it.)
# Env overrides: MONADO_SRC, MONADO_BUILD_DIR, WIN_PREFIX, HARNESS_OUT.
set -e
cd "$(dirname "$0")"
R="${MONADO_SRC:-$PWD/../monado}"
B="${MONADO_BUILD_DIR:-/mnt/NVME/AI-Models/DriverKit-Windows/build_tools/out/monado-win-ht}"
P="${WIN_PREFIX:-/mnt/NVME/AI-Models/DriverKit-Windows/build_tools/prefix}"
OUT="${HARNESS_OUT:-/mnt/NVME/AI-Models/DriverKit-Windows/build_tools/out/harness-win}"
CC=x86_64-w64-mingw32-gcc
CXX=x86_64-w64-mingw32-g++
OBJ="$OUT/obj/hand_replay"
mkdir -p "$OBJ"

# Same include set as build.sh, eigen3 from the isolated prefix, plus the prefix
# seams T10's verified syntax check used (prefix root, OpenCV 5, onnxruntime).
INC="-I$R/src/xrt/include -I$B/src/xrt/include -I$R/src/xrt/auxiliary -I$R/src/xrt/tracking -I$R/src/xrt/tracking/hand/mercury -I$R/src/external/bcdec -I$R/src/external/cjson -I$R/src/external -isystem $P/include/eigen3 -isystem $P/include -isystem $P/include/opencv5 -isystem $P/include/onnxruntime"

# Same monado static libs as build.sh, from the HT-ON Windows tree.
LIBS="$B/src/xrt/tracking/hand/libhand_diag.a
      $B/src/xrt/tracking/hand/mercury/libt_ht_mercury.a
      $B/src/xrt/tracking/hand/mercury/libt_ht_mercury_model.a
      $B/src/xrt/tracking/hand/mercury/libt_ht_mercury_distorter.a
      $B/src/xrt/tracking/hand/mercury/kine_lm/libt_ht_mercury_kine_lm.a
      $B/src/xrt/auxiliary/tracking/libaux_tracking.a
      $B/src/xrt/auxiliary/onnx/libaux_onnx.a
      $B/src/xrt/auxiliary/math/libaux_math.a
      $B/src/xrt/auxiliary/util/libaux_util.a
      $B/src/xrt/auxiliary/os/libaux_os.a"

$CC -O2 -c -I"$R/src/external/bcdec" bcdec_impl.c -o "$OBJ/bcdec_impl.o"
$CXX -std=c++17 -O2 -D_GNU_SOURCE $INC hand_replay.cpp "$OBJ/bcdec_impl.o" -o "$OUT/hand_replay.exe" \
	-static -Wl,--start-group \
	$LIBS \
	"$P/lib/libopencv_core510.a" "$P/lib/libopencv_imgproc510.a" "$P/lib/libopencv_imgcodecs510.a" \
	"$P/lib/libopencv_geometry510.a" "$P/lib/libopencv_flann510.a" \
	"$P/lib/opencv5/3rdparty/libzlib.a" "$P/lib/opencv5/3rdparty/liblibjpeg-turbo.a" \
	"$P/lib/opencv5/3rdparty/liblibpng.a" "$P/lib/opencv5/3rdparty/liblibopenjp2.a" \
	"$P/lib/opencv5/3rdparty/liblibclapack.a" \
	"$P/lib/libcjson.a" \
	-Wl,--end-group -lm -lole32
echo built "$OUT/hand_replay.exe"