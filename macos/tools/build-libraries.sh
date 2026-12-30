#!/bin/bash
# Copyright 2026, PSVR2-DriverKit contributors
# SPDX-License-Identifier: BSL-1.0
#
# Builds the libraries that the app ships (macos/package-app.sh), so that it runs from macOS 15 on, without Homebrew, and has
# nothing under the GPL. Homebrew's own are built for the macOS they are installed on, and its Ceres brings SuiteSparse.
#
#   macos/tools/with-build-lock.sh macos/tools/build-libraries.sh [NAME ...]     default: all, in order
#
# Sources: build-macos-deps/src/<name>, from macos/tools/get-library-sources.sh: the releases below. Result: build-macos-deps/install. Nothing is
# downloaded or installed elsewhere. Headers only, and so from Homebrew: eigen. The Vulkan headers come from their
# pinned source like the rest: the loader asks for exactly its own version, and Homebrew's may be older — that is
# what stopped the app's first build on GitHub. MoltenVK: Homebrew's, built for macOS 12. onnxruntime: Microsoft's own build, for macOS 14.
#
#   ceres-solver 2.2.0, glog 0.7.1, gflags 2.3.1, hidapi 0.16.0, libusb 1.0.30, jpeg-turbo 3.2.2, sdl2-compat 2.32.76,
#   sdl3 3.4.22, vulkan-headers 1.4.370, vulkan-loader 1.4.370, opencv 4.12.0, onnxruntime 1.32.0 (osx-arm64)
set -euo pipefail
root=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
deps="$root/build-macos-deps" brew=${HOMEBREW_PREFIX:-/opt/homebrew}
to="$deps/install"
export PATH="$PATH:$brew/bin" MACOSX_DEPLOYMENT_TARGET=15.0
jobs=${JOBS:-6}
mkdir -p "$to" "$deps/build"

with_cmake() { # NAME OPTION...
	local name=$1
	shift
	cmake -S "$deps/src/$name" -B "$deps/build/$name" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$to" \
		-DCMAKE_PREFIX_PATH="$to" -DCMAKE_IGNORE_PREFIX_PATH="$brew;/usr/local" -DCMAKE_OSX_ARCHITECTURES=arm64 \
		-DCMAKE_OSX_DEPLOYMENT_TARGET=15.0 -DCMAKE_INSTALL_NAME_DIR=@rpath -DCMAKE_INSTALL_RPATH=@loader_path \
		-DCMAKE_POLICY_VERSION_MINIMUM=3.5 -DBUILD_SHARED_LIBS=ON "$@" &&
		cmake --build "$deps/build/$name" --parallel "$jobs" &&
		cmake --install "$deps/build/$name"
}
build() {
	case $1 in
	gflags) with_cmake gflags -DBUILD_TESTING=OFF -DREGISTER_INSTALL_PREFIX=OFF ;;
	glog) with_cmake glog -DBUILD_TESTING=OFF -DWITH_GTEST=OFF -DWITH_UNWIND=none ;;
	ceres-solver)
		# Eigen 5 is Eigen 3's next version, renumbered; Ceres 2.2.0 asks for "3.3" and so refuses it. Homebrew builds them together too.
		sed -i '' 's/find_package(Eigen3 3.3 REQUIRED)/find_package(Eigen3 REQUIRED)/' "$deps/src/ceres-solver/CMakeLists.txt" &&
		with_cmake ceres-solver -DSUITESPARSE=OFF -DEIGENSPARSE=ON -DEIGENMETIS=OFF -DACCELERATESPARSE=OFF -DLAPACK=ON \
			-DBLA_VENDOR=Apple -DUSE_CUDA=OFF -DBUILD_TESTING=OFF -DBUILD_EXAMPLES=OFF -DBUILD_BENCHMARKS=OFF \
			-DEigen3_DIR="$brew/opt/eigen/share/eigen3/cmake" ;;
	hidapi) with_cmake hidapi -DHIDAPI_BUILD_HIDTEST=OFF ;;
	jpeg-turbo) with_cmake jpeg-turbo -DENABLE_STATIC=OFF -DWITH_JPEG8=1 -DWITH_TURBOJPEG=OFF ;;
	sdl3) with_cmake sdl3 -DSDL_TESTS=OFF -DSDL_EXAMPLES=OFF -DSDL_STATIC=OFF ;;
	sdl2-compat) with_cmake sdl2-compat -DSDL2COMPAT_TESTS=OFF -DSDL2COMPAT_STATIC=OFF ;;
	vulkan-headers) with_cmake vulkan-headers -DBUILD_TESTS=OFF ;;
	vulkan-loader) with_cmake vulkan-loader -DBUILD_TESTS=OFF -DVulkanHeaders_DIR="$to/share/cmake/VulkanHeaders" ;;
	libusb)
		mkdir -p "$deps/build/libusb"
		(cd "$deps/build/libusb" && CFLAGS="-O2 -arch arm64" "$deps/src/libusb/configure" --prefix="$to" --disable-static &&
			make -j "$jobs" && make install) &&
		install_name_tool -id @rpath/libusb-1.0.0.dylib "$to/lib/libusb-1.0.0.dylib" &&
		codesign --force --sign - "$to/lib/libusb-1.0.0.dylib"
		;;
	opencv)
		# Only what the driver asks for; no windows, no video files, and none of what else is on this Mac.
		with_cmake opencv -DBUILD_LIST=core,imgproc,imgcodecs,video,calib3d,features2d,flann -DBUILD_TESTS=OFF -DBUILD_PERF_TESTS=OFF \
			-DBUILD_EXAMPLES=OFF -DBUILD_opencv_apps=OFF -DBUILD_JAVA=OFF -DBUILD_opencv_python3=OFF -DWITH_FFMPEG=OFF \
			-DWITH_GSTREAMER=OFF -DWITH_OPENEXR=OFF -DWITH_TIFF=OFF -DWITH_WEBP=OFF -DWITH_OPENJPEG=OFF -DWITH_JASPER=OFF \
			-DWITH_JPEG=OFF -DWITH_AVIF=OFF -DWITH_PROTOBUF=OFF -DWITH_ADE=OFF -DWITH_ITT=OFF -DWITH_OPENCL=OFF \
			-DWITH_LAPACK=OFF -DWITH_EIGEN=OFF -DWITH_KLEIDICV=OFF -DWITH_OBSENSOR=OFF -DBUILD_PNG=ON -DBUILD_ZLIB=OFF \
			-DOPENCV_GENERATE_PKGCONFIG=OFF ;;
	onnxruntime)
		cp -R "$deps/src/onnxruntime/include/" "$to/include/onnxruntime/" &&
		cp "$deps/src/onnxruntime/lib/libonnxruntime.1.32.0.dylib" "$to/lib/" &&
		ln -sf libonnxruntime.1.32.0.dylib "$to/lib/libonnxruntime.1.dylib" &&
		ln -sf libonnxruntime.1.dylib "$to/lib/libonnxruntime.dylib"
		;;
	*) echo "unknown: $1" >&2; exit 64 ;;
	esac
}
[ $# -gt 0 ] || set -- gflags glog ceres-solver hidapi libusb jpeg-turbo sdl3 sdl2-compat vulkan-headers vulkan-loader opencv onnxruntime
for name in "$@"; do
	[ -d "$deps/src/$name" ] || { echo "no source of $name in $deps/src" >&2; exit 3; }
	echo "== $name"
	build "$name" < /dev/null > "$deps/build/$name.log" 2>&1 || { tail -30 "$deps/build/$name.log" >&2; echo "$name failed; its log: $deps/build/$name.log" >&2; exit 1; }
done
# Our loader looks here, and not in Homebrew's folder. (The app brings its own MoltenVK: macos/package-app.sh.)
mkdir -p "$to/etc/vulkan/icd.d"
sed "s|\"library_path\": *\"[^\"]*\"|\"library_path\": \"$brew/lib/libMoltenVK.dylib\"|" "$brew/etc/vulkan/icd.d/MoltenVK_icd.json" > "$to/etc/vulkan/icd.d/MoltenVK_icd.json"
for f in "$to"/lib/*.dylib; do
	[ -L "$f" ] || echo "$(basename "$f"): macOS $(otool -l "$f" | awk '$1 == "minos" { print $2; exit }') $(otool -L "$f" | grep -c "$brew" || true) from Homebrew"
done
