#!/bin/bash
# Copyright 2026, PSVR2-DriverKit contributors
# SPDX-License-Identifier: BSL-1.0
#
# Build Khronos hello_xr (and the OpenXR loader it links) at a fixed release, outside the Monado tree.
#
#   macos/tools/build-hello-xr.sh [--clean] [--jobs N] [--src DIR]
#
# Pinned release (change these only with a recorded decision in docs/macos-port/reports/):
#   repo:    https://github.com/KhronosGroup/OpenXR-SDK-Source
#   tag:     release-1.1.65
#   commit:  a9f14c416e383d05c142f5a2539a91fe3931b52a
#   licence: Apache-2.0 (per file headers and the repo LICENSE)
# hello_xr lives at src/tests/hello_xr; the OpenXR loader is built from the same pinned source (src/loader),
# because hello_xr links OpenXR::openxr_loader and the SDK-Source repo carries the loader. The clone and its
# build folder stay outside this repository; the binary is not copied in.
#
# Default clone location: a sibling of the main checkout, <parent of main checkout>/openxr-sdk-source (the
# main checkout, not this worktree). Override with --src or HELLO_XR_SRC. If the folder exists, its
# checked-out commit must equal the pin above, or the script stops.
#
# After this, run the app with macos/run-hello-xr.sh, which needs a Monado build configured with
# -DXRT_MACOS_METAL_HANDLES=ON (see that script's header). The runtime is never registered system-wide.
set -euo pipefail

usage() { sed -n '5,24s/^# \{0,1\}//p' "$0"; }

here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
root=$(cd "$here/../.." && pwd)
# The main checkout, not this worktree: from a worktree, "$root/.." would be .claude/worktrees/.
common=$(cd "$(git -C "$root" rev-parse --path-format=absolute --git-common-dir)" && pwd)
main_root=$(dirname "$common")

repo_url="https://github.com/KhronosGroup/OpenXR-SDK-Source"
tag="release-1.1.65"
commit="a9f14c416e383d05c142f5a2539a91fe3931b52a"

src=${HELLO_XR_SRC:-$(cd "$main_root/.." && pwd)/openxr-sdk-source}
jobs=4
clean=0

while [ $# -gt 0 ]; do
	case "$1" in
	--clean) clean=1 ;;
	--jobs | --src)
		[ $# -ge 2 ] || { echo "$1 needs a value" >&2; exit 64; }
		if [ "$1" = --jobs ]; then jobs=$2; else src=$2; fi
		shift
		;;
	-h | --help) usage; exit 0 ;;
	*) echo "unknown option: $1" >&2; usage >&2; exit 64 ;;
	esac
	shift
done

[ "$(uname -s)" = Darwin ] || { echo "this script is for macOS" >&2; exit 1; }
brew_prefix=${HOMEBREW_PREFIX:-/opt/homebrew}
export PATH="$brew_prefix/bin:$PATH"
for tool in cmake ninja git glslangValidator; do
	command -v "$tool" >/dev/null || { echo "$tool not found; see docs/macos-port/WORK_PACKAGES.md, WP-00" >&2; exit 1; }
done

if [ "$clean" = 1 ] && [ -d "$src/build" ]; then
	[ -f "$src/build/CMakeCache.txt" ] || { echo "$src/build is not a CMake build folder, not deleting it" >&2; exit 1; }
	rm -rf "$src/build"
fi

if [ ! -e "$src/CMakeLists.txt" ]; then
	echo "Cloning $repo_url at $tag into $src"
	git clone --depth 1 --branch "$tag" "$repo_url" "$src"
else
	echo "Using existing checkout at $src"
fi

head=$(git -C "$src" rev-parse HEAD)
if [ "$head" != "$commit" ]; then
	echo "pinned release mismatch: $src is at $head, expected $commit ($tag)" >&2
	echo "Remove the folder (or check out the tag) and run again; the script will not move it for you." >&2
	exit 1
fi
echo "Checked out: $tag ($commit)"

options=(
	-DCMAKE_BUILD_TYPE=RelWithDebInfo
	-DCMAKE_PREFIX_PATH="$brew_prefix"
	-DCMAKE_OSX_ARCHITECTURES=arm64
	-DCMAKE_OSX_DEPLOYMENT_TARGET=15.0
	# hello_xr is a "SDK test"; the other tests and the conformance suite are not needed here.
	-DBUILD_TESTS=ON
	-DBUILD_SDK_TESTS=ON
	-DBUILD_CONFORMANCE_TESTS=OFF
	# hello_xr -g Metal. Its CMake leaves Metal out when it can't find the "metal" compiler, which only comes with the full
	# Xcode, but nothing in the build ever runs it: the shaders are compiled while hello_xr runs. So these two only have to
	# name something that exists; should a later release run them, the build fails and says so.
	-DMetalTools_METAL_EXECUTABLE=/usr/bin/false
	-DMetalTools_METALLIB_EXECUTABLE=/usr/bin/false
)

cmake -S "$src" -B "$src/build" -G Ninja "${options[@]}"
cmake --build "$src/build" --target hello_xr --parallel "$jobs"

binary="$src/build/src/tests/hello_xr/hello_xr"
[ -x "$binary" ] || { echo "build finished but $binary is missing" >&2; exit 1; }
file "$binary"
echo "hello_xr built: $binary"
echo "Run it with macos/run-hello-xr.sh (it sets XR_RUNTIME_JSON, XRT_MACOS_WINDOWED=1, SIMULATED_ENABLE=1)."