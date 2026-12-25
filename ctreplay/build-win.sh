#!/usr/bin/env bash
# Windows (MinGW-w64 cross) build of ct_replay — the Windows counterpart of build.sh.
# Linux invocation mirrored (build.sh):
#   g++ -std=gnu++20 -O2 -D_GNU_SOURCE -DGFLAGS_IS_A_DLL=0 -DGLOG_USE_GFLAGS
#       -DGLOG_USE_GLOG_EXPORT $INC ct_replay.cpp -o ct_replay
#       -Wl,--start-group $LIBS -Wl,--end-group
#       -lceres -lglog -lgflags -lopencv_core -lopencv_imgproc -lopencv_imgcodecs
#       -ljpeg -lcjson -lpthread -lm -ldl
# What differs from the Linux build:
#   - cross toolchain x86_64-w64-mingw32-g++ 16.2 (same as the monado-win-ht tree)
#   - -static (matches monado-win-ht CMAKE_EXE_LINKER_FLAGS: no libwinpthread/libgcc
#     DLLs needed at runtime)
#   - no -lglog/-lgflags/-ldl: the prefix ceres 2.2.0 uses bundled header-only
#     miniglog (-isystem .../ceres/internal/miniglog); dl is meaningless on Windows
#   - no -lonnxruntime here (ct_replay has no ORT); ORT is runtime-LoadLibrary'd
#     elsewhere via aux_onnx
#   - OpenCV 5.1.0 statics (libopencv_*510.a) + their 3rdparty statics
#     (zlib/jpeg-turbo/png/openjp2/clapack) from the isolated prefix
#   - geometry+flann added beyond the Linux core/imgproc/imgcodecs trio:
#     OpenCV 5's imgproc drawing.cpp carries cv::projectPoints refs (geometry
#     module in OpenCV 5, nm-verified) and geometry's usac carries cv::flann
#     refs (flann module, link-verified); ole32 for core's CoCreateGuid ref
#     (link-verified)
# Env overrides: MONADO_SRC (source tree), MONADO_BUILD_DIR (Windows build tree),
# WIN_PREFIX (dependency prefix), HARNESS_OUT (output dir for the exe). The last three are in BUILD_TOOLS otherwise (by
# default the folder build_tools beside this repository): out/monado-win-ht, prefix, out/harness-win.
set -e
cd "$(dirname "$0")"
R="${MONADO_SRC:-$PWD/../monado}"
T="${BUILD_TOOLS:-$PWD/../../build_tools}"
B="${MONADO_BUILD_DIR:-$T/out/monado-win-ht}"
P="${WIN_PREFIX:-$T/prefix}"
OUT="${HARNESS_OUT:-$T/out/harness-win}"
CXX=x86_64-w64-mingw32-g++
mkdir -p "$OUT"

# Same include set as build.sh, plus the prefix/Windows include seams
# (miniglog, prefix root, OpenCV 5 headers) matching monado-win-ht's own
# constellation TU compile flags (see compile_commands.json in the build tree).
INC="-I$R/src/xrt/include -I$B/src/xrt/include -I$R/src/xrt/auxiliary -I$R/src/xrt/tracking -I$R/src/xrt/tracking/constellation -I$R/src/xrt/drivers -I$R/src/external -I$R/src/external/cjson -isystem $P/include/ceres/internal/miniglog -isystem $P/include -isystem $P/include/eigen3 -isystem $P/include/opencv5"

# Same monado static libs as build.sh, from the HT-ON Windows tree.
LIBS="$B/src/xrt/tracking/constellation/libconstellation.a
      $B/src/xrt/auxiliary/tracking/libaux_tracking.a
      $B/src/xrt/auxiliary/math/libaux_math.a
      $B/src/xrt/auxiliary/util/libaux_util.a
      $B/src/xrt/auxiliary/util/libaux_util_scribble.a
      $B/src/xrt/auxiliary/util/libaux_util_sink.a
      $B/src/xrt/auxiliary/os/libaux_os.a"

# One link group: monado libs <-> ceres <-> OpenCV <-> 3rdparty <-> cjson are
# mutually circular (static archives); --start-group/--end-group resolves them.
$CXX -std=gnu++20 -O2 -D_GNU_SOURCE $INC ct_replay.cpp -o "$OUT/ct_replay.exe" \
	-static -Wl,--start-group \
	$LIBS \
	"$P/lib/libceres.a" \
	"$P/lib/libopencv_core510.a" "$P/lib/libopencv_imgproc510.a" "$P/lib/libopencv_imgcodecs510.a" \
	"$P/lib/libopencv_geometry510.a" "$P/lib/libopencv_flann510.a" \
	"$P/lib/opencv5/3rdparty/libzlib.a" "$P/lib/opencv5/3rdparty/liblibjpeg-turbo.a" \
	"$P/lib/opencv5/3rdparty/liblibpng.a" "$P/lib/opencv5/3rdparty/liblibopenjp2.a" \
	"$P/lib/opencv5/3rdparty/liblibclapack.a" \
	"$P/lib/libcjson.a" \
	-Wl,--end-group -lm -lole32
echo built "$OUT/ct_replay.exe"