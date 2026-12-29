#!/bin/bash
# Copyright 2026, PSVR2-DriverKit contributors
# SPDX-License-Identifier: BSL-1.0
#
# Sets up the PCVR §8b step-2 Wine environment outside the repo: a COPY of Wine with the
# threshold-wine-xr bridge and DXMT installed in the release's supported layout, a fresh prefix, and
# the x86_64 client staged for the bridge — so a Windows OpenXR program can reach our client and the
# arm64 service through the bridge. What this proves, and why each piece is placed where it is:
# docs/macos-port/reports/PCVR-S8B-WINE.md.
#
#   macos/setup-pcvr-wine.sh [--wine-app DIR] [--work DIR] [--client-dylib FILE]
#
# The two releases (owner-approved 2026-12-29, LGPL-2.1-or-later) are downloaded from GitHub and
# checked against the checksums below; files already in --work/downloads are verified, not re-fetched.
# Nothing is written into this repository. The source Wine (--wine-app, default
# ~/wine-test/Wine Stable.app) is only ever read from. No binaries go into the repo.
#
# After this runs, start the service (macos/service.sh start XRT_MACOS_WINDOWED=1 SIMULATED_ENABLE=1)
# and a Windows program through the bridge's launcher, as in the report §4.2.
set -euo pipefail

wine_app="$HOME/wine-test/Wine Stable.app"
work="$HOME/pcvr-wine"
client_dylib="/Users/mehrab/Documents/Code/PSVR2-DriverKit/.claude/worktrees/pcvr-build/build-pcvr-x86_64/src/xrt/targets/openxr/libopenxr_monado.dylib"

while [[ $# -gt 0 ]]; do
	case "$1" in
	--wine-app) wine_app="$2"; shift 2 ;;
	--work) work="$2"; shift 2 ;;
	--client-dylib) client_dylib="$2"; shift 2 ;;
	*) echo "unknown argument: $1" >&2; exit 2 ;;
	esac
done

bridge_tag="threshold-ci-70a69b111fee"
dxmt_tag="threshold-ci-bbe69aeb1a8d"
bridge_base="https://github.com/NikNakk/threshold-wine-xr/releases/download/$bridge_tag"
dxmt_base="https://github.com/NikNakk/dxmt/releases/download/$dxmt_tag"

# The files this setup uses, with the checksums verified on 2026-12-29 (bridge: the release's own
# SHA256SUMS; DXMT: the per-artifact sha256 in its threshold-release.json — that release ships no
# SHA256SUMS file). bash 3.2 has no associative arrays, hence the case.
checksum_of() {
	case "$1" in
	threshold-wine-xr-ci-70a69b111fee-macos-x86_64.tar.xz) echo 89a6e233d05fe49dfc76ca44d7827c75036f9c219b62bfaf29eca2ce7ccd1624 ;;
	threshold-wine-xr-ci-70a69b111fee-windows-x86_64.tar.xz) echo 7cb06968aeb0fd2761541f86d42cedb5a79ebd023a30378046fec03d940c9946 ;;
	threshold-wine-xr-ci-70a69b111fee-source.tar.gz) echo e03428166ae6a7cbd3658d36fcaa6f68595fe00cb37c82b8c7f2e4495ffd5e89 ;;
	threshold-release.json) echo 52accf8f114364a6ef57cc3a539c2c0b7f83808ab1dd671e81e51b7bd9c94637 ;;
	dxmt-ci-bbe69aeb1a8d-macos-x86_64.tar.xz) echo c64d4f3f086a462f4c3900cd51ba6c90be9a1d4da224c5345bb11de3e6ac2270 ;;
	dxmt-ci-bbe69aeb1a8d-windows-x86_64.tar.xz) echo a2e9e2944f0c2738db528056eb6ad606cd0c6c2e9b1a13a9b35df35c2db31df2 ;;
	*) return 1 ;;
	esac
}

fetch_and_verify() { # <url> <filename>
	local url="$1" name="$2" want
	want=$(checksum_of "$name") || { echo "no checksum for $name" >&2; return 2; }
	if [[ ! -f "$work/downloads/$name" ]]; then
		echo "fetching $name"
		curl -sfL -o "$work/downloads/$name.part" "$url" && mv "$work/downloads/$name.part" "$work/downloads/$name"
	fi
	echo "$want  $work/downloads/$name" | (cd "$work/downloads" && shasum -a 256 -c -) >/dev/null \
		|| { echo "CHECKSUM MISMATCH: $name" >&2; return 1; }
	echo "verified  $name"
}

mkdir -p "$work/downloads" "$work/extract" "$work/runtime" "$work/logs"

fetch_and_verify "$bridge_base/threshold-wine-xr-ci-70a69b111fee-macos-x86_64.tar.xz" threshold-wine-xr-ci-70a69b111fee-macos-x86_64.tar.xz
fetch_and_verify "$bridge_base/threshold-wine-xr-ci-70a69b111fee-windows-x86_64.tar.xz" threshold-wine-xr-ci-70a69b111fee-windows-x86_64.tar.xz
fetch_and_verify "$bridge_base/threshold-wine-xr-ci-70a69b111fee-source.tar.gz" threshold-wine-xr-ci-70a69b111fee-source.tar.gz
fetch_and_verify "$bridge_base/threshold-release.json" threshold-release.json
fetch_and_verify "$dxmt_base/dxmt-ci-bbe69aeb1a8d-macos-x86_64.tar.xz" dxmt-ci-bbe69aeb1a8d-macos-x86_64.tar.xz
fetch_and_verify "$dxmt_base/dxmt-ci-bbe69aeb1a8d-windows-x86_64.tar.xz" dxmt-ci-bbe69aeb1a8d-windows-x86_64.tar.xz

# 1. Wine: a copy of the owner's, de-quarantined on the copy only.
[[ -x "$wine_app/Contents/Resources/wine/bin/wine" ]] || { echo "no wine at: $wine_app" >&2; exit 2; }
if [[ ! -d "$work/Wine Stable.app" ]]; then
	cp -cR "$wine_app" "$work/Wine Stable.app"
fi
xattr -dr com.apple.quarantine "$work/Wine Stable.app" 2>/dev/null || true
wine="$work/Wine Stable.app/Contents/Resources/wine"

# 2. A fresh prefix, separate from every other Wine on the machine.
prefix="$work/prefix"
if [[ ! -f "$prefix/system.reg" ]]; then
	WINEPREFIX="$prefix" WINEARCH=win64 WINEDEBUG=-all "$wine/bin/wineboot" --init >/dev/null
	echo "prefix initialised: $prefix"
fi

# 3. Bridge + DXMT in the layout the release documents (docs/releases.md: "<wine>/bridge", composed
# the way tools/prepare_runtime.py composes it; report §3.2 for the reasoning).
tar -xJf "$work/downloads/threshold-wine-xr-ci-70a69b111fee-macos-x86_64.tar.xz" -C "$work/extract/mac"
tar -xJf "$work/downloads/threshold-wine-xr-ci-70a69b111fee-windows-x86_64.tar.xz" -C "$work/extract/win"
tar -xzf "$work/downloads/threshold-wine-xr-ci-70a69b111fee-source.tar.gz" -C "$work/src" 2>/dev/null \
	|| { mkdir -p "$work/src"; tar -xzf "$work/downloads/threshold-wine-xr-ci-70a69b111fee-source.tar.gz" -C "$work/src"; }
mac="$work/extract/mac/threshold-wine-xr"
win="$work/extract/win/threshold-wine-xr"
if [[ ! -d "$wine/bridge" ]]; then
	cp -cR "$mac" "$wine/bridge"
	cp -cR "$win/x86_64-windows" "$win/i386-windows" "$win/uevr" "$win/game-fixes" "$wine/bridge/"
	cp -c "$win/openxr_loader.dll" "$win/offscreen_unity_window.exe" "$wine/bridge/"
fi
# Unix modules where the rpaths and wine look for them. The bridge .so links @rpath/libopenxr_loader
# (-> bridge/lib, packaged) and @rpath/ntdll.so (-> the wine runtime's unix dir).
cp -c "$wine/bridge/x86_64-unix/wineopenxr.so" "$wine/lib/wine/x86_64-unix/wineopenxr.so"
mkdir -p "$wine/lib/wine/lib"
cp -c "$wine/bridge/lib/libopenxr_loader.dylib" "$wine/lib/wine/lib/libopenxr_loader.dylib"

# 4. DXMT: the .so beside ntdll, the PE DLLs in the runtime's built-in dir AND in the prefix's
# system32. The system32 copies are required on wine-11.0: its prefix built-in list has no
# winemetal.dll, so the import chain wineopenxr.dll -> dxgi.dll -> winemetal.dll fails ("not found",
# LoadLibrary error 126) unless the files resolve from system32 — report §3.3.
tar -xJf "$work/downloads/dxmt-ci-bbe69aeb1a8d-macos-x86_64.tar.xz" -C "$work/extract/dxmt-mac"
tar -xJf "$work/downloads/dxmt-ci-bbe69aeb1a8d-windows-x86_64.tar.xz" -C "$work/extract/dxmt-win"
cp -c "$work/extract/dxmt-mac/dxmt/x86_64-unix/winemetal.so" "$wine/lib/wine/x86_64-unix/"
cp -c "$work/extract/dxmt-mac/dxmt/x86_64-unix/libthreshold_foveation.1.dylib" "$wine/lib/wine/x86_64-unix/"
for f in d3d10core.dll d3d11.dll dxgi.dll winemetal.dll; do
	cp -c "$work/extract/dxmt-win/dxmt/x86_64-windows/$f" "$wine/lib/wine/x86_64-windows/$f"
	cp -c "$work/extract/dxmt-win/dxmt/x86_64-windows/$f" "$prefix/drive_c/windows/system32/$f"
done

# 5. The x86_64 client the bridge's native side loads (MWXR_NATIVE_RUNTIME_JSON), staged so the
# setup does not depend on any build worktree surviving. Version-lock note: this dylib and the
# service must carry the same GIT_DESC (one commit, two builds — PLAN_PCVR §3.6).
[[ -f "$client_dylib" ]] || { echo "no x86_64 client dylib at: $client_dylib (build it with macos/build-pcvr-client.sh)" >&2; exit 2; }
cp -c "$client_dylib" "$work/runtime/libopenxr_monado.dylib"
cat > "$work/runtime/openxr_monado-dev.json" <<JSON
{
    "file_format_version": "1.0.0",
    "runtime": {
        "name": "Monado",
        "library_path": "$work/runtime/libopenxr_monado.dylib"
    }
}
JSON

echo
echo "Setup complete."
echo "  wine root:   $wine"
echo "  prefix:      $prefix"
echo "  bridge log:  $work/logs/bridge.log (set MWXR_LOG_FILE there)"
echo "Next, with the service running (macos/service.sh start XRT_MACOS_WINDOWED=1 SIMULATED_ENABLE=1):"
echo "  MWXR_IN_PROCESS_WINE=\"$wine\" \\"
echo "  MWXR_IN_PROCESS_BUILD=\"$wine/bridge\" \\"
echo "  MWXR_IN_PROCESS_PREFIX=\"$prefix\" \\"
echo "  MWXR_NATIVE_RUNTIME_JSON=\"$work/runtime/openxr_monado-dev.json\" \\"
echo "  MWXR_LOG_FILE=\"$work/logs/bridge.log\" \\"
echo "  $work/src/threshold-wine-xr/scripts/run-in-process-openxr.zsh <your-program.exe>"