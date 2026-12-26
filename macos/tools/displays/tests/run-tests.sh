#!/bin/sh
# run-tests.sh — unit tests for the mode-selection logic (WP-05).
#
# Builds Sources/ModeSelect.swift together with tests/test_mode_select.swift
# and runs the result. Needs only the Command Line Tools (swiftc); no display,
# no Xcode, no network.
#
# Exit code: 0 all checks passed, 1 a check failed, 2 the build failed.
set -eu
cd "$(dirname "$0")/.."
mkdir -p build

# swiftc only allows top-level code in a file named main.swift when building
# several files, so give the test file that name for this build.
cp tests/test_mode_select.swift build/main.swift
/usr/bin/swiftc -o build/test_mode_select Sources/ModeSelect.swift build/main.swift
build/test_mode_select
