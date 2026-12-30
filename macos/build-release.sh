#!/bin/bash
# Copyright 2026, PSVR2-DriverKit contributors
# SPDX-License-Identifier: BSL-1.0
#
# Everything for the Mac download, from a fresh copy of the project to the zip: the libraries, the driver for the app, for
# monado-service and for Intel programs, and the package. GitHub's release and nightly run this (.github/workflows/build.yml).
#
#   macos/build-release.sh --version 0.7 --out DIR [--jobs N]
#
# Needs what macos/app/check-packages.sh names, and Rust. Downloads the libraries' sources (macos/tools/get-library-sources.sh)
# and the window's Rust libraries. Libraries that were built before from the same sources aren't built again.
# Makes in DIR what macos/package-app.sh says, never with --testing: nothing in it is under the GPL.
set -euo pipefail
here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
root=$(dirname "$here")
brew=${HOMEBREW_PREFIX:-/opt/homebrew} deps="$root/build-macos-deps"
version="" out="" jobs=4
usage() { awk 'NR < 5 { next } /^#/ { sub(/^# ?/, ""); print; next } { exit }' "$0"; }
while [ $# -gt 0 ]; do
	case $1 in
	--version) version=${2:-}; shift ;;
	--out) out=${2:-}; shift ;;
	--jobs) jobs=${2:-}; shift ;;
	-h | --help) usage; exit 0 ;;
	*) echo "Unknown option: $1 (--help explains the options)" >&2; exit 64 ;;
	esac
	shift || { echo "The last option needs a value." >&2; exit 64; }
done
[ -n "$version" ] && [ -n "$out" ] && [ -n "$jobs" ] || { usage >&2; exit 64; }
lock="$here/tools/with-build-lock.sh"
/bin/bash "$here/app/check-packages.sh"

echo "== The libraries"
"$here/tools/get-library-sources.sh"
# Ceres has Eigen compiled into it, and the driver has to have the same one.
from="$(cat "$here/tools/get-library-sources.sh" "$here/tools/build-libraries.sh" | shasum -a 256 | cut -d' ' -f1) eigen $(basename "$(cd "$brew/opt/eigen" && pwd -P)")"
if [ "$(cat "$deps/install/.made-from" 2>/dev/null)" = "$from" ]; then
	echo "built before"
else
	rm -f "$deps/install/.made-from"
	JOBS=$jobs "$lock" "$here/tools/build-libraries.sh"
	echo "$from" > "$deps/install/.made-from"
fi

echo "== The driver for monado-service"
"$lock" "$here/build-macos.sh" --jobs "$jobs" --build-dir "$root/build-macos-service" \
	-- -DBUILD_TESTING=OFF -DXRT_MACOS_METAL_HANDLES=ON -DXRT_MODULE_IPC=ON -DXRT_FEATURE_SERVICE=ON
echo "== The driver without the service"
"$lock" "$here/build-macos.sh" --jobs "$jobs" --build-dir "$root/build-macos-metal" -- -DBUILD_TESTING=OFF -DXRT_MACOS_METAL_HANDLES=ON
echo "== The driver for Windows games, which run as Intel programs"
"$here/build-pcvr-client.sh" --jobs "$jobs"
echo "== The tool that lists the screens"
/bin/sh "$here/tools/displays/build.sh"
"$here/package-app.sh" --version "$version" --out "$out"

echo "== Look at the zip"
box=$(mktemp -d "${TMPDIR:-/tmp}/driverkit-look.XXXXXX")
trap 'rm -rf "$box"' EXIT
ditto -x -k "$out/PSVR2-DriverKit-$version-macOS-arm64.zip" "$box"
app="$box/PSVR2-DriverKit.app" bad=0 programs=0
codesign --verify --deep --strict "$app"
while IFS= read -r -d '' f; do
	file -b "$f" | grep -q Mach-O || continue
	programs=$((programs + 1))
	case $f in */build-pcvr-x86_64/*) arch=x86_64 ;; *) arch=arm64 ;; esac
	[ "$(lipo -archs "$f")" = "$arch" ] || { echo "$f: for $(lipo -archs "$f"), not $arch" >&2; bad=1; }
	! otool -L "$f" | tail -n +2 | grep -vE '^[[:space:]]+(/usr/lib/|/System/|@rpath/|@loader_path/)' >&2 || { echo "$f needs a library that isn't in the app" >&2; bad=1; }
	least=$(otool -l "$f" | awk '$1 == "minos" { print $2; exit }')
	[ -n "$least" ] && [ "${least%%.*}" -le 15 ] || { echo "$f: needs macOS ${least:-?}" >&2; bad=1; }
done < <(find "$app" -type f \( -perm +111 -o -name '*.dylib' \) -print0)
[ "$programs" -ge 20 ] || { echo "only $programs programs and libraries in it" >&2; bad=1; }
[ ! -e "$app/Contents/Resources/DO-NOT-DISTRIBUTE.txt" ] || { echo "it isn't for passing on" >&2; bad=1; }
[ $bad = 0 ] || exit 1
echo "ok: $programs programs and libraries, from macOS 15 on, nothing from outside the app"
