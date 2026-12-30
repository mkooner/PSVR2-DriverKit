#!/bin/bash
# Copyright 2026, PSVR2-DriverKit contributors
# SPDX-License-Identifier: BSL-1.0
#
# The x86_64 OpenXR client library for PCVR (PLAN_PCVR §3.4, Route A2): the same Monado tree as the
# service build, client-only and Vulkan-free, for x86_64 apps — hello_xr, the Wine bridge's native
# module, a Windows game under Wine — to reach the arm64 monado-service over the IPC socket.
#
#   macos/build-pcvr-client.sh [--clean] [--configure-only] [--jobs N] [--build-dir DIR]
#   --build-dir defaults to <checkout>/build-pcvr-x86_64. The runtime manifest it produces is
#   <build-dir>/openxr_monado-dev.json; apps use it with XR_RUNTIME_JSON.
#
# Runs alone behind the build lock (this Mac has 8 GB). The version lock (macos/tools/driver-version.sh)
# makes a client and a service of different monado/ commits refuse each other: build both from one commit.
set -euo pipefail

usage() { sed -n '5,14s/^# \{0,1\}//p' "$here/build-pcvr-client.sh"; }

here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
root=$(cd "$here/.." && pwd)
build="$root/build-pcvr-x86_64"
jobs=4
clean=0
configure_only=0

while [ $# -gt 0 ]; do
	case "$1" in
	--clean) clean=1 ;;
	--configure-only) configure_only=1 ;;
	--jobs | --build-dir)
		[ $# -ge 2 ] || { echo "$1 needs a value" >&2; exit 64; }
		if [ "$1" = --jobs ]; then jobs=$2; else build=$2; fi
		shift
		;;
	-h | --help) usage; exit 0 ;;
	*) echo "unknown option: $1" >&2; usage >&2; exit 64 ;;
	esac
	shift
done

# Keep --build-dir absolute, as build-macos.sh does: a relative value is stored relative in the CMake
# cache, where the manifest generator's Python step then breaks (WP-08's relative-build-dir trap).
[[ "$build" = /* || -z "$build" ]] || build="$PWD/$build"

[ "$(uname -s)" = Darwin ] || { echo "this script is for macOS" >&2; exit 1; }

# The client's version: the last commit that changed monado/, the same string a service build carries.
# A client and a service of different ones refuse each other (PLAN_PCVR §3.6), so the pair is only
# accepted when both were built from one commit.
echo "client version (GIT_DESC): $("$root/macos/tools/driver-version.sh")"

# The Route A2 command of PLAN_PCVR §3.4, the one WP-31 proved end to end
# (docs/macos-port/reports/PCVR-X86-64.md §1), with the build lock this Mac needs. build-macos.sh holds
# the --build-dir guards (never the source, never a folder of someone else's) and the option order that
# lets the flags below win over its own defaults.
args=(--build-dir "$build" --jobs "$jobs")
if [ "$clean" = 1 ]; then args+=(--clean); fi
if [ "$configure_only" = 1 ]; then args+=(--configure-only); fi

# The flags, why each:
#   x86_64: the whole point; build-macos.sh defaults to arm64.
#   FEATURE_SERVICE=OFF + FEATURE_CLIENT_WITHOUT_SERVICE=ON: the client-only shape (PLAN_PCVR §3.1).
#   MODULE_IPC=ON: the socket client that reaches the service.
#   MACOS_METAL_HANDLES=ON: required for the Metal path and for IPC on macOS; the build fails without.
#   BUILD_DRIVER_PSVR2=OFF: the client links no drivers; compiling them only wastes this Mac's time.
#   HAVE_VULKAN=OFF: Route A2 — no Vulkan loader at all; the client's link set stays system frameworks.
#   MODULE_MONADO_CLI=OFF: its link closure drags in arm64-only Homebrew dylibs (WP-31 finding 4).
#   FEATURE_CLIENT_DEBUG_GUI=OFF, MODULE_MONADO_GUI=OFF: each would link Homebrew's arm64-only SDL2
#     into an x86_64 target — a link that cannot succeed (WP-31's report, §1).
#   BUILD_TESTING=OFF: as the service build's own command; the ladder and the bridge need no test binaries.
"$root/macos/tools/with-build-lock.sh" "$root/macos/build-macos.sh" "${args[@]}" -- \
	-DCMAKE_OSX_ARCHITECTURES=x86_64 \
	-DXRT_FEATURE_SERVICE=OFF -DXRT_FEATURE_CLIENT_WITHOUT_SERVICE=ON \
	-DXRT_MODULE_IPC=ON -DXRT_MACOS_METAL_HANDLES=ON -DXRT_BUILD_DRIVER_PSVR2=OFF \
	-DXRT_HAVE_VULKAN=OFF -DXRT_MODULE_MONADO_CLI=OFF \
	-DXRT_FEATURE_CLIENT_DEBUG_GUI=OFF -DXRT_MODULE_MONADO_GUI=OFF -DBUILD_TESTING=OFF

# Windows Vulkan games need the loader too; macos/pcvr.sh takes both from this folder.
[ "$configure_only" = 1 ] || "$root/macos/tools/with-build-lock.sh" "$root/macos/tools/build-pcvr-loader.sh" "$build"

manifest="$build/openxr_monado-dev.json"
if [ -f "$manifest" ]; then
	echo "runtime manifest: $manifest"
else
	echo "warning: no runtime manifest at $manifest" >&2
fi