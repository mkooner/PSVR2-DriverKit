#!/usr/bin/env bash
# Windows (MinGW-w64 cross) build of driver_ht_replay — the Windows counterpart of
# build_driver_replay.sh. Drives the driver's own hand tracking (psvr2_hand_tracking.c)
# and calibration parser (psvr2_constellation_tracking.c) "as the USB thread would".
# Linux invocation mirrored (build_driver_replay.sh):
#   gcc -std=gnu11 -O2 -D_GNU_SOURCE -DXRT_BUILD_DRIVER_PSVR2 -DXRT_BUILD_DRIVER_HANDTRACKING
#       $INC -c <6 TUs>   (cam_pair_probe_stubs.c adds -DHAVE_AUX_TRACKING;
#                          bcdec_impl.c adds -I$R/src/external/bcdec)
#   g++ <objs> -o driver_ht_replay -Wl,--start-group $LIBS -Wl,--end-group
#       -lopencv_calib -lopencv_core -lopencv_dnn -lopencv_features -lopencv_flann
#       -lopencv_geometry -lopencv_highgui -lopencv_imgcodecs -lopencv_imgproc
#       -lopencv_objdetect -lopencv_stereo -lopencv_video -lopencv_videoio
#       -lonnxruntime -lcjson -lpthread -lm -ldl
# Windows deltas (documented in task-15b report):
#   - cross toolchain x86_64-w64-mingw32-gcc/g++ 16.2 (same as the monado-win-ht tree)
#   - -static (matches monado-win-ht CMAKE_EXE_LINKER_FLAGS)
#   - OpenCV 5.1.0 has no dnn/videoio modules (dnn merged into core upstream in
#     OpenCV 5; nothing in the mercury/hand libs references cv::dnn:: or
#     cv::VideoCapture/VideoWriter — nm-verified), so those two are dropped and the
#     rest map to the libopencv_*510.a statics + their 3rdparty statics
#   - no -lonnxruntime: ONNX Runtime is runtime-LoadLibrary'd via aux_onnx's T3
#     LoadLibraryW seam (headers at compile time only); onnxruntime.dll placement
#     is a deploy/runtime concern (task-15b report §runtime prerequisites)
#   - no -ldl (meaningless on Windows); -lole32 added for OpenCV core's
#     CoCreateGuid ref (link-verified)
#   - three more driver TUs compiled directly: psvr2_top_turn.c (turn adds),
#     psvr2_ht_ut_core.cpp + psvr2_ht_umetrack.cpp (the UmeTrack chain —
#     psvr2_hand_tracking.c now calls psvr2_ht_ut_* unconditionally). The merged
#     tree's hand-tracking path grew past this script's 4-file compile set;
#     ld/nm-verified undefined refs drove the list. Linking libdrv_psvr2.a was
#     tried and rejected: psvr2.c.obj redefines the harness's own HMD-side hooks
#     (psvr2_hmd_offer_hand_tracking_cameras, psvr2_camera_want) and drags in
#     psvr2_blobwatch.c.obj (collides with cam_pair_probe_stubs.c) plus a
#     b_timing_source_create/libusb cascade — the harness deliberately implements
#     those hooks itself. The missing 4-camera hook
#     (psvr2_hmd_offer_all_hand_tracking_cameras, new call site in
#     psvr2_constellation_tracking.c:452) is implemented in driver_ht_replay.c
#     alongside the existing pair hook (platform-neutral additive edit;
#     neutrality proof in task-15b report). ORT stays runtime-LoadLibrary'd
#     (OnnxWrapper in libaux_onnx.a; nm-verified no direct Ort* refs in the UT
#     objects), so no libusb/ORT link additions are needed.
# Env overrides: MONADO_SRC, MONADO_BUILD_DIR, WIN_PREFIX, HARNESS_OUT.
set -e
cd "$(dirname "$0")"
R="${MONADO_SRC:-$PWD/../monado}"
B="${MONADO_BUILD_DIR:-/mnt/NVME/AI-Models/DriverKit-Windows/build_tools/out/monado-win-ht}"
P="${WIN_PREFIX:-/mnt/NVME/AI-Models/DriverKit-Windows/build_tools/prefix}"
OUT="${HARNESS_OUT:-/mnt/NVME/AI-Models/DriverKit-Windows/build_tools/out/harness-win}"
CC=x86_64-w64-mingw32-gcc
CXX=x86_64-w64-mingw32-g++
OBJ="$OUT/obj/driver_ht_replay"
mkdir -p "$OBJ"

# Same include set as build_driver_replay.sh (incl. libusb-1.0 headers for the
# driver sources), plus the prefix seams T10's verified syntax check used
# (prefix root, OpenCV 5, onnxruntime headers).
INC="-I$R/src/xrt/include -I$B/src/xrt/include -I$R/src/xrt/auxiliary -I$B/src/xrt/auxiliary -I$R/src/xrt/tracking -I$B/src/xrt/tracking -I$R/src/xrt/drivers/psvr2 -I$R/src/xrt/drivers -I$R/src/external -I$R/src/external/bcdec -I$R/src/external/cjson -I$P/include/libusb-1.0 -isystem $P/include -isystem $P/include/opencv5 -isystem $P/include/onnxruntime"
DEFS="-D_GNU_SOURCE -DXRT_BUILD_DRIVER_PSVR2 -DXRT_BUILD_DRIVER_HANDTRACKING"

$CC -std=gnu11 -O2 $DEFS $INC -c driver_ht_replay.c -o "$OBJ/driver_ht_replay.o"
$CC -std=gnu11 -O2 $DEFS $INC -c "$R/src/xrt/drivers/psvr2/psvr2_hand_tracking.c" -o "$OBJ/psvr2_hand_tracking.o"
$CC -std=gnu11 -O2 $DEFS $INC -c "$R/src/xrt/drivers/psvr2/psvr2_constellation_tracking.c" -o "$OBJ/psvr2_constellation_tracking.o"
$CC -std=gnu11 -O2 $DEFS $INC -c "$R/src/xrt/drivers/psvr2/psvr2_decode_share.c" -o "$OBJ/psvr2_decode_share.o"
# UmeTrack chain + turn detection (new driver deps of the hand-tracking path;
# see header comment). C++ TUs at monado's C++ standard (gnu++20).
$CC -std=gnu11 -O2 $DEFS $INC -c "$R/src/xrt/drivers/psvr2/psvr2_top_turn.c" -o "$OBJ/psvr2_top_turn.o"
$CXX -std=gnu++20 -O2 $DEFS $INC -c "$R/src/xrt/drivers/psvr2/psvr2_ht_ut_core.cpp" -o "$OBJ/psvr2_ht_ut_core.o"
$CXX -std=gnu++20 -O2 $DEFS $INC -c "$R/src/xrt/drivers/psvr2/psvr2_ht_umetrack.cpp" -o "$OBJ/psvr2_ht_umetrack.o"
$CC -std=gnu11 -O2 -DHAVE_AUX_TRACKING -c cam_pair_probe_stubs.c -o "$OBJ/cam_pair_probe_stubs.o"
$CC -O2 -c -I"$R/src/external/bcdec" bcdec_impl.c -o "$OBJ/bcdec_impl.o"

# Same hand/mercury/aux static libs as build_driver_replay.sh, from the HT-ON
# Windows tree (hand_async, hand_diag, mercury x3, kine_lm, aux_tracking,
# aux_onnx, aux_math, aux_util, aux_os).
LIBS="$B/src/xrt/tracking/hand/libhand_async.a
      $B/src/xrt/tracking/hand/libhand_diag.a
      $B/src/xrt/tracking/hand/mercury/libt_ht_mercury.a
      $B/src/xrt/tracking/hand/mercury/libt_ht_mercury_model.a
      $B/src/xrt/tracking/hand/mercury/libt_ht_mercury_distorter.a
      $B/src/xrt/tracking/hand/mercury/kine_lm/libt_ht_mercury_kine_lm.a
      $B/src/xrt/auxiliary/tracking/libaux_tracking.a
      $B/src/xrt/auxiliary/onnx/libaux_onnx.a
      $B/src/xrt/auxiliary/math/libaux_math.a
      $B/src/xrt/auxiliary/util/libaux_util.a
      $B/src/xrt/auxiliary/os/libaux_os.a"

$CXX "$OBJ/driver_ht_replay.o" "$OBJ/psvr2_hand_tracking.o" "$OBJ/psvr2_constellation_tracking.o" \
	"$OBJ/psvr2_decode_share.o" "$OBJ/psvr2_top_turn.o" "$OBJ/psvr2_ht_ut_core.o" \
	"$OBJ/psvr2_ht_umetrack.o" "$OBJ/cam_pair_probe_stubs.o" "$OBJ/bcdec_impl.o" \
	-o "$OUT/driver_ht_replay.exe" -static -Wl,--start-group \
	$LIBS \
	"$P/lib/libopencv_calib510.a" "$P/lib/libopencv_core510.a" "$P/lib/libopencv_features510.a" \
	"$P/lib/libopencv_flann510.a" "$P/lib/libopencv_geometry510.a" "$P/lib/libopencv_highgui510.a" \
	"$P/lib/libopencv_imgcodecs510.a" "$P/lib/libopencv_imgproc510.a" "$P/lib/libopencv_objdetect510.a" \
	"$P/lib/libopencv_stereo510.a" "$P/lib/libopencv_video510.a" \
	"$P/lib/opencv5/3rdparty/libzlib.a" "$P/lib/opencv5/3rdparty/liblibjpeg-turbo.a" \
	"$P/lib/opencv5/3rdparty/liblibpng.a" "$P/lib/opencv5/3rdparty/liblibopenjp2.a" \
	"$P/lib/opencv5/3rdparty/liblibclapack.a" \
	"$P/lib/libcjson.a" \
	-Wl,--end-group -lm -lole32
echo built "$OUT/driver_ht_replay.exe"