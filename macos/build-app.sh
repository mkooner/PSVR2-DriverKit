#!/bin/bash
# Copyright 2026, PSVR2-DriverKit contributors
# SPDX-License-Identifier: BSL-1.0
#
# Builds the DriverKit app (launcher-gui/) for this Mac. It needs Rust 1.92 or newer (brew install rust);
# the first time it downloads the Rust libraries that Cargo.lock names. Nothing is installed.
#
#   macos/build-app.sh [--open | --test]
#
#   --open   also open the window
#   --test   run its tests instead, with a home folder of their own
#
# Exit codes: 0 built, 3 Rust is missing, 64 wrong option, else cargo's own.
set -eu
here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
app=$(dirname "$here")/launcher-gui
export PATH="${PATH:-/usr/bin:/bin}:${HOMEBREW_PREFIX:-/opt/homebrew}/bin:${HOME:-}/.cargo/bin"
case ${1:-} in
'' | --open | --test) ;;
-h | --help) awk 'NR < 5 { next } /^#/ { sub(/^# ?/, ""); print; next } { exit }' "$0"; exit 0 ;;
*) echo "Unknown option: $1 (--help explains the options)" >&2; exit 64 ;;
esac
command -v cargo >/dev/null || { echo "Rust is missing. Install it with: brew install rust" >&2; exit 3; }
cd "$app"
if [ "${1:-}" = --test ]; then
	home=$(mktemp -d "${TMPDIR:-/tmp}/driverkit-test-home.XXXXXX")
	trap 'rm -rf "$home"' EXIT
	export CARGO_HOME="${CARGO_HOME:-$HOME/.cargo}" RUSTUP_HOME="${RUSTUP_HOME:-$HOME/.rustup}"
	HOME=$home XDG_CONFIG_HOME=$home/.config cargo test --locked
	exit
fi
cargo build --release --locked
# The tool that lists the screens, for the real headset. The window works without it.
tool="$here/tools/displays"
if [ ! -x "$tool/build/displays" ] || [ -n "$(find "$tool/Sources" -newer "$tool/build/displays")" ]; then
	"$tool/build.sh" >/dev/null || echo "The tool that lists the screens couldn't be built: the PS VR2 can't be chosen in the window." >&2
fi
echo "Built: $app/target/release/PSVR2-DriverKit"
if [ "${1:-}" = --open ]; then "$app/target/release/PSVR2-DriverKit" </dev/null >/dev/null 2>&1 & fi
