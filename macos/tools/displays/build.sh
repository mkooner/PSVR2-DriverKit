#!/bin/sh
# build.sh — build the `displays` tool with the Command Line Tools only.
#
# WP-05 of the macOS port. No Xcode needed: swiftc from the CLT plus the
# macOS SDK is enough (CoreGraphics is part of the SDK).
#
# Output: macos/tools/displays/build/displays
set -eu
cd "$(dirname "$0")"
mkdir -p build
# For macOS 15 on, as the rest of the app; else it would need the macOS it is built on.
/usr/bin/swiftc -O -target arm64-apple-macos15.0 -o build/displays Sources/ModeSelect.swift Sources/main.swift
echo "built build/displays"
