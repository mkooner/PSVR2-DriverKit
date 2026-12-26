#!/bin/bash
# Copyright 2026, PSVR2-DriverKit contributors
# SPDX-License-Identifier: BSL-1.0
#
# Checks that this Mac has what is needed to build the driver. It only looks: it never installs anything. If something
# is missing, it prints the command that installs it, for you to run.
#
#   macos/app/check-packages.sh
#
# Exit codes: 0 everything is there, 1 something is missing, 64 wrong option.

. "$(dirname "$(/usr/bin/readlink -f "${BASH_SOURCE[0]}")")/common.sh" || exit 1

case ${1:-} in
'') ;;
-h | --help) usage; exit 0 ;;
*) bad_usage "Unknown option: $1" ;;
esac

# The list of WP-00 in docs/macos-port/WORK_PACKAGES.md.
packages="ceres-solver cmake eigen glslang hidapi jpeg-turbo libusb molten-vk ninja pkgconf sdl2-compat vulkan-headers
vulkan-loader vulkan-tools"

result=0
if ! xcode-select -p >/dev/null 2>&1; then
	echo "Apple's command line tools are not installed. This installs them:"
	echo "  xcode-select --install"
	result=1
fi
if [ ! -x "$brew_prefix/bin/brew" ]; then
	echo "Homebrew is not installed in $brew_prefix. How to get it: https://brew.sh"
	result=1
fi
missing=""
for p in $packages; do
	# Homebrew links every installed package here. Asking brew itself takes seconds and may go online.
	[ -d "$brew_prefix/opt/$p" ] || missing="$missing $p"
done
if [ -n "$missing" ]; then
	echo "Missing packages:$missing"
	echo "This installs them:"
	echo "  $brew_prefix/bin/brew install$missing"
	result=1
fi
[ "$result" != 0 ] || echo "Everything needed to build the driver is installed."
exit "$result"
