#!/bin/bash
# Copyright 2026, PSVR2-DriverKit contributors
# SPDX-License-Identifier: BSL-1.0
#
# Builds DriverKit's window for this Mac. It needs Rust 1.92 or newer (brew install rust); the first time it downloads the
# Rust libraries that Cargo.lock names. Nothing is installed.
#
#   macos/driverkit-app/build.sh [--open | --test]
#
#   --open   also open the window
#   --test   run its tests instead
#
# Exit codes: 0 built, 3 Rust is missing, 64 wrong option, else cargo's own.
set -eu
here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
export PATH="${PATH:-/usr/bin:/bin}:${HOMEBREW_PREFIX:-/opt/homebrew}/bin:${HOME:-}/.cargo/bin"
case ${1:-} in
'' | --open | --test) ;;
-h | --help) awk 'NR < 5 { next } /^#/ { sub(/^# ?/, ""); print; next } { exit }' "$0"; exit 0 ;;
*) echo "Unknown option: $1 (--help explains the options)" >&2; exit 64 ;;
esac
command -v cargo >/dev/null || { echo "Rust is missing. Install it with: brew install rust" >&2; exit 3; }
cd "$here"
if [ "${1:-}" = --test ]; then exec cargo test --locked; fi
cargo build --release --locked
# The tool that lists the screens, for the real headset. The window works without it.
tool="$here/../tools/displays"
if [ ! -x "$tool/build/displays" ] || [ -n "$(find "$tool/Sources" -newer "$tool/build/displays")" ]; then
	"$tool/build.sh" >/dev/null || echo "The tool that lists the screens couldn't be built: the PS VR2 can't be chosen in the window." >&2
fi
echo "Built: $here/target/release/PSVR2-DriverKit"
if [ "${1:-}" = --open ]; then "$here/target/release/PSVR2-DriverKit" </dev/null >/dev/null 2>&1 & fi
