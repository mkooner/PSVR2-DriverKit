#!/bin/bash
# Copyright 2026, PSVR2-DriverKit contributors
# SPDX-License-Identifier: BSL-1.0
#
# The real PS VR2 driver against a fake USB headset (WP-15), all cases, in under three minutes. SIMULATED: no USB device is used,
# not even when a headset is plugged in (fake_libusb.c says why), no display's mode is changed, and nothing here says anything about a real headset.
#
#   macos/tests/fake_headset/run-tests.sh [--build-dir DIR] [--hello-xr PATH] [--no-window] [--list] [CASE ...]
#
# Needs a Monado build with -DXRT_MACOS_METAL_HANDLES=ON (default: build-macos-metal; it is not built here) and, for the cases
# with a window (at most 20 s each), hello_xr from macos/tools/build-hello-xr.sh. Logs: build/logs/<case>/ beside this file.
# Lines that begin with "fault" show a fault the driver has on every system; they fail when that fault is gone.
# Exit code: 0 all as expected, 1 a case failed, 2 it couldn't be built.
set -euo pipefail

here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
root=$(cd "$here/../../.." && pwd)
out="$here/build"
brew=${HOMEBREW_PREFIX:-/opt/homebrew}
[ "$(uname -s)" = Darwin ] || { echo "these tests are for macOS" >&2; exit 2; }

mkdir -p "$out/lib"
flags=(-std=gnu11 -O1 -g -Wall -Wextra -Werror -arch arm64)
xr="$root/monado/src/external/openxr_includes"
sense=(-isystem "$root/monado/src/xrt/drivers" -isystem "$root/monado/src/xrt/auxiliary" -isystem "$root/monado/src/xrt/include") # fake_sense.h
build() { clang "${flags[@]}" "$@" || exit 2; }
build -dynamiclib -install_name "$brew/opt/libusb/lib/libusb-1.0.0.dylib" -compatibility_version 7 -current_version 7 \
	-isystem "$brew/include/libusb-1.0" -isystem "$root/monado/src/xrt/include" -isystem "$root/monado/src/xrt/drivers/psvr2" \
	"${sense[@]}" "$here/fake_libusb.c" -o "$out/lib/libusb-1.0.0.dylib"
build -dynamiclib -install_name "$brew/opt/hidapi/lib/libhidapi.0.dylib" \
	-isystem "$brew/include/hidapi" "${sense[@]}" "$here/fake_hidapi.c" -o "$out/lib/libhidapi.0.dylib"
build -dynamiclib -fvisibility=hidden -isystem "$xr" "$here/view_layer.c" -o "$out/view_layer.dylib"
build -isystem "$xr" "$here/fake_app.c" -o "$out/fake_app"
build -Wno-unused-parameter -isystem "$brew/include/libusb-1.0" -isystem "$root/monado/src/xrt/include" -isystem "$root/monado/src/xrt/auxiliary" \
	-I "$root/monado/src/xrt/drivers/psvr2" "$here/clock_test.c" -o "$out/clock_test"

exec python3 "$here/run_tests.py" "$@"
