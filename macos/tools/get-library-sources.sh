#!/bin/bash
# Copyright 2026, PSVR2-DriverKit contributors
# SPDX-License-Identifier: BSL-1.0
#
# Gets the sources that macos/tools/build-libraries.sh builds: from their projects, each checked against the SHA-256 below.
# What was downloaded before, and is right, isn't downloaded again.
#
#   macos/tools/get-library-sources.sh
#
# Makes build-macos-deps/downloads and build-macos-deps/src. A source that is unpacked already stays as it is.
# A new version: change it here and in build-libraries.sh, which the app's licence list reads.
set -euo pipefail
deps=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)/build-macos-deps
mkdir -p "$deps/downloads" "$deps/src"
right() { [ -f "$1" ] && [ "$(shasum -a 256 "$1" | cut -d' ' -f1)" = "$2" ]; }
while read -r name sha url; do
	[ ! -d "$deps/src/$name" ] || continue
	file="$deps/downloads/$name.tar.gz"
	case $url in *.bz2) file="$deps/downloads/$name.tar.bz2" ;; esac
	if ! right "$file" "$sha"; then
		curl -q -fsSL --retry 5 --retry-all-errors --connect-timeout 30 -o "$file.part" "$url"
		right "$file.part" "$sha" || { echo "$name: not the file it should be, from $url: $file.part" >&2; exit 1; }
		mv -f "$file.part" "$file"
	fi
	rm -rf "$deps/src/$name.part"
	mkdir "$deps/src/$name.part"
	tar -xf "$file" -C "$deps/src/$name.part" --strip-components 1
	mv "$deps/src/$name.part" "$deps/src/$name"
	echo "$name: ${url##*/}"
done <<'EOF'
ceres-solver 12efacfadbfdc1bbfa203c236e96f4d3c210bed96994288b3ff0c8e7c6f350d4 https://github.com/ceres-solver/ceres-solver/archive/refs/tags/2.2.0.tar.gz
glog 00e4a87e87b7e7612f519a41e491f16623b12423620006f59f5688bfd8d13b08 https://github.com/google/glog/archive/refs/tags/v0.7.1.tar.gz
gflags 1b5e0648d7b94021895086e65479b4eaca7935eecfffd7dd9512eb576181c53d https://github.com/gflags/gflags/archive/refs/tags/v2.3.1.tar.gz
hidapi bc599d295792fe515778f19ce86a49760b0ea5fc114e5258245d470609632bbf https://github.com/libusb/hidapi/archive/refs/tags/hidapi-0.16.0.tar.gz
libusb fea36f34f9156400209595e300840767ab1a385ede1dc7ee893015aea9c6dbaf https://github.com/libusb/libusb/releases/download/v1.0.30/libusb-1.0.30.tar.bz2
jpeg-turbo 6d47c2b56790451c118a7a5d6a905c7a0f0ca51ba7adeaf5321f576d95ed385a https://github.com/libjpeg-turbo/libjpeg-turbo/releases/download/3.2.2/libjpeg-turbo-3.2.2.tar.gz
sdl2-compat 36494b2094f0db24abdc8881c00ac584dc2e2b610d32cb2ffcd6aeac61eea936 https://github.com/libsdl-org/sdl2-compat/releases/download/release-2.32.76/sdl2-compat-2.32.76.tar.gz
sdl3 60311d7eb782ba4db8dcf29c01c25e04071973a464a31dd96016dcdbe3ec9427 https://github.com/libsdl-org/SDL/releases/download/release-3.4.22/SDL3-3.4.22.tar.gz
vulkan-headers e5c30210ffe513138552c12f5e3cc98224c9982df6ed93a4b7c76e7a8524ac1e https://github.com/KhronosGroup/Vulkan-Headers/archive/refs/tags/vulkan-sdk-1.4.370.0.tar.gz
vulkan-loader 9cee8f35624609197e5d9893867bd49b6be2c527099925bf782c916883abaff3 https://github.com/KhronosGroup/Vulkan-Loader/archive/refs/tags/vulkan-sdk-1.4.370.0.tar.gz
opencv 44c106d5bb47efec04e531fd93008b3fcd1d27138985c5baf4eafac0e1ec9e9d https://github.com/opencv/opencv/archive/refs/tags/4.12.0.tar.gz
onnxruntime 8ddca23f532b9d4fbb279ba9b08dab6c0ac94fdc9aec2eb44a1db7049216c043 https://github.com/microsoft/onnxruntime/releases/download/v1.32.0/onnxruntime-osx-arm64-1.32.0.tgz
EOF
