#!/bin/bash
# Copyright 2026, PSVR2-DriverKit contributors
# SPDX-License-Identifier: BSL-1.0
#
# The Vulkan loader for Intel programs, for Windows Vulkan games under Wine (macos/pcvr.sh). The same source as the arm64 one
# of build-libraries.sh, which has to be there: build-macos-deps/src/vulkan-loader — and so its headers too, from
# build-macos-deps/install: the loader asks for exactly its own version, and Homebrew's may be older.
#
#   macos/tools/build-pcvr-loader.sh DIR      makes DIR/lib/libvulkan.1.dylib, the layer of macos/pcvr-vulkan-features.c
#                                             and the library of macos/pcvr-launcher-hook.c
set -euo pipefail
root=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
[ $# = 1 ] && [ -n "$1" ] || { echo "It takes the folder of the Intel build, such as build-pcvr-x86_64." >&2; exit 64; }
source="$root/build-macos-deps/src/vulkan-loader" deps="$root/build-macos-deps/install" brew=${HOMEBREW_PREFIX:-/opt/homebrew}
[ -f "$source/CMakeLists.txt" ] || { echo "The loader's source isn't in $source (build-libraries.sh says where it comes from)." >&2; exit 3; }
[ -f "$deps/share/cmake/VulkanHeaders/VulkanHeadersConfig.cmake" ] || { echo "The Vulkan headers aren't installed in $deps — run build-libraries.sh first: the loader needs exactly its own version." >&2; exit 3; }
export PATH="$PATH:$brew/bin"
mkdir -p "$1/lib"
out=$(cd "$1" && pwd)
cmake -S "$source" -B "$out/vulkan-loader" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_OSX_ARCHITECTURES=x86_64 -DCMAKE_OSX_DEPLOYMENT_TARGET=15.0 \
	-DCMAKE_IGNORE_PREFIX_PATH="$brew;/usr/local" -DBUILD_TESTS=OFF -DVulkanHeaders_DIR="$deps/share/cmake/VulkanHeaders" > "$out/vulkan-loader.log"
ninja -C "$out/vulkan-loader" >> "$out/vulkan-loader.log"
cp -L "$out/vulkan-loader/loader/libvulkan.1.dylib" "$out/lib/libvulkan.1.dylib"
clang -arch x86_64 -mmacosx-version-min=15.0 -O2 -Wall -Wextra -Werror -fvisibility=hidden -dynamiclib -install_name @rpath/libpcvr_vulkan_features.dylib \
	-I"$deps/include" -o "$out/lib/libpcvr_vulkan_features.dylib" "$root/macos/pcvr-vulkan-features.c"
clang -arch x86_64 -mmacosx-version-min=15.0 -O2 -Wall -Wextra -Werror -fvisibility=hidden -dynamiclib -install_name @rpath/libpcvr_launcher_hook.dylib \
	-o "$out/lib/libpcvr_launcher_hook.dylib" "$root/macos/pcvr-launcher-hook.c"
echo "Vulkan loader for Intel programs: $out/lib/libvulkan.1.dylib"