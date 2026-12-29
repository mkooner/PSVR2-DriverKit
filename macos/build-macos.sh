#!/bin/bash
# Copyright 2026, PSVR2-DriverKit contributors
# SPDX-License-Identifier: BSL-1.0
#
# Configure, build and optionally test the Monado tree in this checkout for Apple Silicon.
#
#   macos/build-macos.sh [--clean] [--test] [--configure-only] [--jobs N] [--build-dir DIR] [-- CMake options]
#   --clean deletes the whole build folder first, also a file of yours that was put there later.
#
# Works from any directory. Homebrew does not have to be on PATH. Options after "--" come last, so they win over
# the ones below. On a Mac with little memory, run it alone:
#   macos/tools/with-build-lock.sh macos/build-macos.sh --test
set -euo pipefail

usage() { sed -n '5,12s/^# \{0,1\}//p' "$here/build-macos.sh"; }

here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
root=$(cd "$here/.." && pwd)
build="$root/build-macos"
jobs=4
clean=0
run_tests=0
configure_only=0

while [ $# -gt 0 ]; do
	case "$1" in
	--clean) clean=1 ;;
	--test) run_tests=1 ;;
	--configure-only) configure_only=1 ;;
	--jobs | --build-dir)
		[ $# -ge 2 ] || { echo "$1 needs a value" >&2; exit 64; }
		if [ "$1" = --jobs ]; then jobs=$2; else build=$2; fi
		shift
		;;
	-h | --help) usage; exit 0 ;;
	--) shift; break ;;
	*) echo "unknown option: $1" >&2; usage >&2; exit 64 ;;
	esac
	shift
done

# Keep --build-dir absolute. A relative value is stored relative in the CMake cache, where
# find_package(Python3) ignores it and finds /usr/bin/python3 (3.9) instead, so the manifest
# step runs without the wrapper below and dies on "str | None" (WP-08's relative-build-dir trap).
[[ "$build" = /* || -z "$build" ]] || build="$PWD/$build"

[ "$(uname -s)" = Darwin ] || { echo "this script is for macOS" >&2; exit 1; }
brew_prefix=${HOMEBREW_PREFIX:-/opt/homebrew}
export PATH="$brew_prefix/bin:$PATH"
for tool in cmake ninja glslangValidator pkg-config; do
	command -v "$tool" >/dev/null || { echo "$tool not found; see docs/macos-port/WORK_PACKAGES.md, WP-00" >&2; exit 1; }
done

# Whether the build folder is one of ours: it has the file that this script puts there, or CMake's cache for this source.
ours() {
	local source
	[ ! -f "$build/.driverkit-build" ] || return 0
	source=$(sed -n 's/^CMAKE_HOME_DIRECTORY:INTERNAL=//p' "$build/CMakeCache.txt" 2>/dev/null) || return 1
	[ -n "$source" ] && [ "$source" -ef "$root/monado" ]
}
# Never the source itself, whatever is in it: not monado/, not a folder in it, not one that holds it. By "-ef", so that links
# and another spelling of the name don't matter.
holds() { # holds <folder> <path>: whether the path is the folder or in it
	local at=$2
	while :; do
		[ ! "$at" -ef "$1" ] || return 0
		case $at in / | .) return 1 ;; esac
		at=$(dirname "$at")
	done
}
case $build in /*) ;; *) build=$PWD/$build ;; esac
if holds "$root/monado" "$build" || holds "$build" "$root/monado"; then
	echo "$build is the source, or has it in it. Nothing was changed there. Choose an empty or a new folder." >&2
	exit 1
fi
# Never build into, or delete, a folder with somebody's own files in it.
if [ -e "$build" ] && ! ours && [ -n "$(ls -A "$build" | grep -vxF .DS_Store)" ]; then
	echo "$build has other files in it, or a build of another source. Nothing was changed there. Choose an empty or a new folder." >&2
	exit 1
fi
if [ "$clean" = 1 ] && [ -e "$build" ]; then
	# What tells that it is ours goes last: a deletion that was stopped halfway must be recognised next time.
	find "$build" -mindepth 1 -maxdepth 1 ! -name CMakeCache.txt ! -name .driverkit-build -exec rm -rf {} +
	rm -rf "$build"
fi
mkdir -p "$build"
: >"$build/.driverkit-build"

options=(
	-DCMAKE_BUILD_TYPE=RelWithDebInfo
	-DCMAKE_PREFIX_PATH="$brew_prefix"
	-DCMAKE_FIND_FRAMEWORK=LAST
	-DCMAKE_OSX_ARCHITECTURES=arm64
	-DCMAKE_OSX_DEPLOYMENT_TARGET=15.0
	# In-process runtime only.
	-DXRT_MODULE_IPC=OFF
	-DXRT_FEATURE_SERVICE=OFF
	-DXRT_FEATURE_STEAMVR_PLUGIN=OFF
	# Not before a picture is seen in the headset.
	-DXRT_FEATURE_SLAM=OFF
	-DXRT_HAVE_OPENCV=OFF
	-DXRT_HAVE_ONNXRUNTIME=OFF
	# Constellation tracking is ON again: WP-07 ported the mempcpy blocker in
	# t_constellation_tracker.cpp, and the PSVR2 driver links -lconstellation
	# unconditionally (upstream wiring, base 8052f3e), so with PSVR2 now enabled
	# on macOS, OFF breaks the dylib link (wave-2 checkpoint found it, 2026-12-26).
	-DXRT_MODULE_CONSTELLATION_TRACKING=ON
	# Sky JPEGs: comp_sky_image.c embeds them with ELF assembler directives on Linux and
	# the __APPLE__ Mach-O branch on macOS (WP-06), so ON works here (post-wave-2 cleanup).
	-DXRT_HAVE_JPEG=ON
)

# With our own libraries (macos/tools/build-libraries.sh): those before Homebrew's, and with their OpenCV and onnxruntime also
# hand tracking and the eye calibration, as on Windows. @loader_path/lib: where macos/service.sh and the app have them.
libraries="$root/build-macos-deps/install"
if [ -f "$libraries/lib/libonnxruntime.1.dylib" ] && [ -f "$libraries/lib/libopencv_core.dylib" ]; then
	export PKG_CONFIG_PATH="$libraries/lib/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
	options+=(-DCMAKE_PREFIX_PATH="$libraries;$brew_prefix" -DXRT_HAVE_OPENCV=ON -DXRT_OPENCV_HIGHGUI=OFF -DXRT_HAVE_ONNXRUNTIME=ON
		-DXRT_MODULE_MERCURY_HANDTRACKING=ON -DXRT_BUILD_DRIVER_HANDTRACKING=ON -DONNXRuntime_ROOT_DIR="$libraries"
		-DCMAKE_EXE_LINKER_FLAGS=-Wl,-rpath,@loader_path/lib)
fi

# The manifest generator needs Python 3.10 (it writes "str | None"), Apple's command line tools have 3.9. Without a newer
# one, run Python scripts with their annotations left unevaluated, which is the only part 3.9 can't do.
python=$(command -v python3)
if ! "$python" -c 'import sys; sys.exit(sys.version_info < (3, 10))'; then
	cat >"$build/python3-macos" <<EOF
#!/bin/sh
case "\${1:-}" in
*.py) exec "$python" -c 'import __future__, os, sys
sys.argv = sys.argv[1:]
sys.path[0] = os.path.dirname(os.path.abspath(sys.argv[0]))
__file__ = sys.argv[0]
exec(compile(open(__file__).read(), __file__, "exec", __future__.annotations.compiler_flag))' "\$@" ;;
*) exec "$python" "\$@" ;;
esac
EOF
	chmod +x "$build/python3-macos"
	python="$build/python3-macos"
fi
options+=(-DPython3_EXECUTABLE="$python")

# What monado-service and an app's driver compare, so that two of different builds don't work together. Monado looks for .git in
# its own folder, and ours is above it. The last commit of the driver's source: a change elsewhere needs no new build.
options+=(-DGIT_DESC="$("$root/macos/tools/driver-version.sh")")

cmake -S "$root/monado" -B "$build" -G Ninja "${options[@]}" "$@"
[ "$configure_only" = 0 ] || exit 0
cmake --build "$build" --parallel "$jobs"
if [ "$run_tests" = 1 ]; then
	ctest --test-dir "$build" --output-on-failure
fi
