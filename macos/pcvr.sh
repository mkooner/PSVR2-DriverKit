#!/bin/bash
# Copyright 2026, PSVR2-DriverKit contributors
# SPDX-License-Identifier: BSL-1.0
#
# The tools for Windows VR games: downloads them, keeps several versions side by side, and puts the chosen ones together so
# that macos/app/launch.sh can start a Windows program (.exe) that reaches monado-service.
#
#   macos/pcvr.sh list                      what there is, one line for each version (see "list" below)
#   macos/pcvr.sh get TOOL VERSION          download it; checked against the SHA-256 in pcvr-tools.list
#   macos/pcvr.sh get-chosen                download those of the chosen versions that aren't here yet
#   macos/pcvr.sh use TOOL VERSION          choose it for the next start. At first the tested version of each tool is chosen
#   macos/pcvr.sh take TOOL VERSION         both: download it if it isn't here, then choose it
#   macos/pcvr.sh cancel                    stop a download that is going on
#   macos/pcvr.sh use-tested                choose the tested version of every tool again
#   macos/pcvr.sh remove TOOL VERSION       delete the download. Games and saves stay
#   macos/pcvr.sh ready [--graphics directx|vulkan] [--xrizer]
#                                           put the chosen ones together, if that isn't done yet
#   macos/pcvr.sh run [--graphics directx|vulkan] [--xrizer] PROGRAM [ARGUMENT...]
#                                           start a Windows program and stay until all Windows programs have ended. launch.sh
#                                           does it for the app; for another graphics layer: VK_ADD_LAYER_PATH, VK_INSTANCE_LAYERS
#   macos/pcvr.sh xrizer                    where the chosen Xrizer is
#   macos/pcvr.sh for-launchers             the folder that brings VR games in another program's Wine to our driver (launch.sh)
#   macos/pcvr.sh xrizer-for-launchers      the same as a folder that games in another program's Wine can use (launch.sh)
#   macos/pcvr.sh close PROGRAM             ask it to close, as its window's close button does
#   macos/pcvr.sh quit                      end every Windows program that was started with these tools
#
# TOOL: wine (runs Windows programs), bridge (their OpenXR to ours), dxmt (DirectX 10 and 11), vulkan (MoltenVK; Wine brings one
# too, "with-wine"), xrizer (SteamVR games).
# --graphics: what the game draws with. Only that is asked for and turned on; without it both are, as far as they are here.
# --xrizer: SteamVR games run on our driver through Xrizer. Only with this; without it Xrizer isn't used.
#
# All of it is in ~/Library/Application Support/PSVR2-DriverKit/pcvr:
#   tools/TOOL/VERSION   the downloads, unpacked        windows    the Windows drive C: with games and saves; never deleted here
#   chosen               TOOL=VERSION for each          runtime    the chosen versions put together; made again when they change
#
# Exit codes: 0 done, 1 it didn't work, 2 something isn't there yet, 3 Windows programs are still running, 64 wrong use.
set -uo pipefail
export PATH="${PATH:-/usr/bin}:/usr/bin:/bin:/usr/sbin:/sbin"
here=$(cd "$(dirname "$(/usr/bin/readlink -f "${BASH_SOURCE[0]}")")" && pwd)
list_file=${DRIVERKIT_PCVR_LIST:-$here/pcvr-tools.list} # DRIVERKIT_PCVR_...: tests, and builds that lie elsewhere
base=${DRIVERKIT_PCVR_DIR:-$HOME/Library/Application Support/PSVR2-DriverKit/pcvr}
driver=${DRIVERKIT_PCVR_BUILD:-$here/../build-pcvr-x86_64}
tools="wine bridge dxmt vulkan xrizer"
graphics="" xrizer=0
runtime="$base/runtime" windows="$base/windows"
die() { echo "$2" >&2; exit "$1"; }
usage() { awk 'NR < 5 { next } /^#/ { sub(/^# ?/, ""); print; next } { exit }' "$0"; }

lines() { grep -v '^#' "$list_file" | awk -F'|' -v t="$1" -v v="${2:-}" '$1 == t && (v == "" || $2 == v)'; } # TOOL [VERSION]
known() { [ -n "${1:-}" ] && [ -n "${2:-}" ] && [ -n "$(lines "$1" "$2")" ] || die 64 "There is no ${1:-tool} ${2:-} in the list."; }
name_of() { case $1 in wine) echo Wine ;; bridge) echo "The OpenXR bridge" ;; dxmt) echo DXMT ;; vulkan) echo MoltenVK ;; *) echo "$1" ;; esac; }
folder() { printf '%s' "$base/tools/$1/$2"; }
with_wine() { [ -z "$(lines "$1" "$2" | cut -d'|' -f8)" ]; }
here_now() { [ -f "$(folder "$1" "$2")/.complete" ] || with_wine "$1" "$2"; }
chosen() { # TOOL: the chosen version if it is still in the list, else the tested one
	local v
	v=$(sed -n "s/^$1=//p" "$base/chosen" 2>/dev/null | tail -n 1)
	[ -n "$v" ] && [ -n "$(lines "$1" "$v")" ] || v=$(lines "$1" | awk -F'|' '$3 == "tested" { print $2; exit }')
	printf '%s' "$v"
}
choose() { # TOOL VERSION
	mkdir -p "$base"
	{ grep -v "^$1=" "$base/chosen" 2>/dev/null; echo "$1=$2"; } > "$base/chosen.$$" && mv "$base/chosen.$$" "$base/chosen"
}
macos_now() { printf '%s' "${DRIVERKIT_PCVR_MACOS:-$(sw_vers -productVersion)}" | cut -d. -f1; }
needs() { # TOOL VERSION: the oldest macOS, from the list or, once it is here, from the files themselves
	local n
	n=$(cat "$(folder "$1" "$2")/.macos" 2>/dev/null)
	[ -n "$n" ] || n=$(lines "$1" "$2" | cut -d'|' -f4 | head -n 1)
	printf '%s' "$n"
}
fits() { local n; n=$(needs "$1" "$2"); [ -z "$n" ] || [ "$n" -le "$(macos_now)" ]; }
running() { pgrep -f "^$runtime/wine/.*bin/wineserver" > /dev/null 2>&1; } # it stays as long as any Windows program does
not_while_running() { # Wine needs a few seconds after the last one was closed
	local n=0
	while running; do
		[ "$n" -lt 40 ] || die 3 "Windows programs are still running. Close them first (Steam too), then try again."
		n=$((n + 1))
		sleep 0.25
	done
}

list() {
	# tool|version|state|chosen or empty|tested or empty|oldest macOS or empty|fits or no|date|bytes to download
	# state: here, no, or the per cent that is downloaded. The last line: rosetta|yes or no
	local tool version state size part now
	for tool in $tools; do
		now=$(chosen "$tool")
		while read -r version; do
			state=no
			size=$(lines "$tool" "$version" | awk -F'|' '{ n += $6 } END { print n }')
			if here_now "$tool" "$version"; then
				state=here
			else
				part=$(cat "$base/tools/$tool/.$version".*/bytes 2>/dev/null | awk '{ n += $1 } END { print n + 0 }')
				part=$((part + $(stat -f %z "$base/tools/$tool/.$version".*/new 2>/dev/null | awk '{ n += $1 } END { print n + 0 }')))
				[ "$part" = 0 ] || state=$((part * 100 / size))
			fi
			printf '%s|%s|%s|%s|%s|%s|%s|%s|%s\n' "$tool" "$version" "$state" "$([ "$version" != "$now" ] || echo chosen)" \
				"$(lines "$tool" "$version" | cut -d'|' -f3 | head -n 1)" "$(needs "$tool" "$version")" \
				"$(fits "$tool" "$version" && echo fits || echo no)" "$(lines "$tool" "$version" | cut -d'|' -f5 | head -n 1)" "$size"
		done < <(lines "$tool" | cut -d'|' -f2 | uniq)
	done
	echo "rosetta|$(rosetta && echo yes || echo no)"
}
rosetta() { [ "${DRIVERKIT_PCVR_ROSETTA:-}" != no ] && /usr/bin/arch -x86_64 /usr/bin/true 2>/dev/null; }

work=""
trap '[ -z "$work" ] || rm -rf "$work"' EXIT
trap 'exit 130' INT
trap 'exit 143' TERM HUP

get() { # TOOL VERSION
	local tool=$1 version=$2 to size free bytes sum url n=0 macos
	to=$(folder "$tool" "$version")
	! here_now "$tool" "$version" || { echo "$(name_of "$tool") $version is here already."; return 0; }
	fits "$tool" "$version" || die 1 "$(name_of "$tool") $version needs macOS $(needs "$tool" "$version") or newer; this Mac has macOS $(macos_now)."
	size=$(lines "$tool" "$version" | awk -F'|' '{ n += $6 } END { print n }')
	mkdir -p "$base/tools/$tool" || die 1 "Can't write into $base."
	free=$(($(df -k "$base" | awk 'END { print $4 }') / 1024))
	[ "$free" -gt $((size / 1000000 * 6 + 200)) ] || die 1 "Not enough room on the disk for $(name_of "$tool") $version: $free MB are free."
	rm -rf "$to" "$base/tools/$tool/.$version".* # what an interrupted download left
	work="$base/tools/$tool/.$version.$$"
	mkdir -p "$work/out" "$work/files"
	while IFS='|' read -r _ _ _ _ _ bytes sum url; do
		n=$((n + 1))
		if ! /usr/bin/curl -q --fail --location --silent --show-error --proto '=https,file' --proto-redir '=https' --connect-timeout 20 \
			--speed-time 60 --speed-limit 1000 --max-filesize "$bytes" --output "$work/new" "$url" 2> "$work/said"; then
			die 1 "$(name_of "$tool") $version couldn't be downloaded. Is this Mac online? $(tail -n 1 "$work/said")"
		fi
		[ "$(shasum -a 256 "$work/new" | cut -d' ' -f1)" = "$sum" ] ||
			die 1 "The download of $(name_of "$tool") $version isn't the file it should be, so it was thrown away. Try again."
		mv "$work/new" "$work/files/$n"
		echo "$bytes" >> "$work/bytes"
	done < <(lines "$tool" "$version")
	for file in "$work"/files/*; do
		tar -xf "$file" -C "$work/out" || die 1 "$(name_of "$tool") $version couldn't be unpacked."
	done
	is_right "$tool" "$work/out" || die 1 "$(name_of "$tool") $version isn't laid out as this app expects, so it can't be used."
	# DXMT has Metal code in it that only starts from the macOS it was made for on. The newest that is named in it counts.
	if [ "$tool" = dxmt ]; then
		macos=$(LC_ALL=C grep -aohE 'macosx[0-9]+\.' "$work"/out/*/x86_64-windows/*.dll | tr -dc '0-9\n' | sort -n | tail -n 1)
		[ -z "$macos" ] || echo "$macos" > "$work/out/.macos"
	fi
	touch "$work/out/.complete"
	mv "$work/out" "$to" || die 1 "Can't write into $base."
	rm -rf "$work"
	work=""
	echo "Got $(name_of "$tool") $version."
	fits "$tool" "$version" || echo "But it needs macOS $(needs "$tool" "$version") or newer, so it can't be used on this Mac."
}

# Where the parts are in what was unpacked. Looked for, not assumed: the folders' names differ from version to version.
wine_in() { find "$1" -maxdepth 9 -type f -path '*/bin/wine' 2>/dev/null | head -n 1 | sed 's|/bin/wine$||'; }
part_in() { find "$1" -maxdepth 9 -path "*/$2" 2>/dev/null | head -n 1; } # FOLDER END-OF-PATH
is_right() { # TOOL FOLDER
	local end
	case $1 in
	wine) [ -n "$(wine_in "$2")" ] && [ -n "$(part_in "$2" lib/wine/x86_64-unix/ntdll.so)" ] ;;
	bridge) for end in x86_64-unix/wineopenxr.so x86_64-windows/wineopenxr.dll lib/libopenxr_loader.dylib; do [ -n "$(part_in "$2" "$end")" ] || return 1; done ;;
	dxmt) for end in x86_64-unix/winemetal.so x86_64-windows/d3d11.dll x86_64-windows/dxgi.dll x86_64-windows/winemetal.dll; do [ -n "$(part_in "$2" "$end")" ] || return 1; done ;;
	vulkan) [ -n "$(part_in "$2" macOS/libMoltenVK.dylib)" ] ;;
	xrizer) [ -n "$(part_in "$2" bin/vrclient_x64.dll)" ] ;;
	esac
}

put() { # FILE... FOLDER: copies, on the same disk without using room
	cp -cR "$@" 2>/dev/null || cp -R "$@" || die 1 "The tools couldn't be put together: no room on the disk?"
}

features_layer() { # what the Vulkan loader reads about macos/pcvr-vulkan-features.c
	printf '{\n    "file_format_version": "1.2.0",\n    "layer": {\n        "name": "VK_LAYER_PSVR2_features",\n        "type": "GLOBAL",\n        "library_path": "./libpcvr_vulkan_features.dylib",\n        "api_version": "1.4.0",\n        "implementation_version": "1",\n        "description": "Reports shaderStorageImageMultisample"\n    }\n}\n'
}

# The chosen versions in one Wine of its own, so that any of them goes with any other.
put_together() {
	local stamp new w unix t v from file dxmt="" vulkan=with-wine
	stamp="4"
	for t in wine bridge dxmt vulkan; do
		v=$(chosen "$t")
		# What this game doesn't draw with isn't asked for. If it is here it goes in all the same: nothing to change for the next game.
		case $t.$graphics in dxmt.directx | vulkan.vulkan | wine.* | bridge.*) ;; *)
			if ! here_now "$t" "$v" || ! fits "$t" "$v"; then
				stamp="$stamp $t=none"
				[ "$t" != dxmt ] || dxmt=""
				[ "$t" != vulkan ] || vulkan=with-wine
				continue
			fi
			;;
		esac
		[ "$t" != dxmt ] || dxmt=$v
		[ "$t" != vulkan ] || vulkan=$v
		here_now "$t" "$v" || die 2 "$(name_of "$t") $v isn't downloaded yet: Driver tab, Windows PCVR Tools."
		fits "$t" "$v" || die 2 "$(name_of "$t") $v needs macOS $(needs "$t" "$v") or newer. Choose another version: Driver tab, Windows PCVR Tools."
		stamp="$stamp $t=$v"
	done
	for file in src/xrt/targets/openxr/libopenxr_monado.dylib lib/libvulkan.1.dylib lib/libpcvr_vulkan_features.dylib; do
		[ -f "$driver/$file" ] || die 2 "The part of our driver for Windows games isn't here ($(basename "$file")). In the project: macos/build-pcvr-client.sh"
		stamp="$stamp $(stat -f %m.%z "$driver/$file")"
	done
	[ "$(cat "$runtime/stamp" 2>/dev/null)" != "$stamp" ] || return 0
	not_while_running
	new="$base/.runtime.$$"
	work=$new
	rm -rf "$base"/.runtime.*
	mkdir -p "$new/driver" "$new/vulkan" || die 1 "Can't write into $base."
	put "$(wine_in "$(folder wine "$(chosen wine)")")" "$new/wine"
	w="$new/wine" unix="$new/wine/lib/wine/x86_64-unix"
	put "$(dirname "$(dirname "$(part_in "$(folder bridge "$(chosen bridge)")" x86_64-unix/wineopenxr.so)")")" "$w/bridge"
	put "$w/bridge/x86_64-unix/wineopenxr.so" "$unix/"
	mkdir -p "$w/lib/wine/lib"
	put "$w/bridge/lib/libopenxr_loader.dylib" "$w/lib/wine/lib/"
	mkdir "$new/dlls" "$new/dlls32"
	from=$(folder dxmt "$dxmt")
	if [ -n "$dxmt" ]; then
		put "$(dirname "$(part_in "$from" x86_64-unix/winemetal.so)")"/* "$unix/"
		put "$(dirname "$(part_in "$from" x86_64-windows/d3d11.dll)")"/*.dll "$new/dlls/"
		put "$new"/dlls/*.dll "$w/lib/wine/x86_64-windows/"
	else
		for file in d3d11 d3d10core dxgi; do # Wine's own again, where DXMT's may be from before
			[ ! -f "$w/lib/wine/x86_64-windows/$file.dll" ] || put "$w/lib/wine/x86_64-windows/$file.dll" "$new/dlls/"
			[ ! -f "$w/lib/wine/i386-windows/$file.dll" ] || put "$w/lib/wine/i386-windows/$file.dll" "$new/dlls32/"
		done
	fi
	put "$w/bridge/x86_64-windows/wineopenxr.dll" "$new/dlls/"
	[ ! -f "$w/bridge/openxr_loader.dll" ] || put "$w/bridge/openxr_loader.dll" "$new/dlls/"
	file=""
	[ -z "$dxmt" ] || file=$(part_in "$from" i386-windows/d3d11.dll)
	if [ -n "$file" ] && [ -d "$w/lib/wine/i386-windows" ]; then
		put "$(dirname "$file")"/*.dll "$new/dlls32/"
		put "$new"/dlls32/*.dll "$w/lib/wine/i386-windows/"
	fi
	[ ! -d "$w/bridge/i386-windows" ] || put "$w"/bridge/i386-windows/*.dll "$new/dlls32/"
	# Our side: outside the app, where every program may read it.
	put "$driver/src/xrt/targets/openxr/libopenxr_monado.dylib" "$new/driver/"
	printf '{\n    "file_format_version": "1.0.0",\n    "runtime": {\n        "name": "Monado",\n        "library_path": "./libopenxr_monado.dylib"\n    }\n}\n' > "$new/driver/openxr_monado.json"
	[ "$vulkan" = with-wine ] || put "$(part_in "$(folder vulkan "$vulkan")" macOS/libMoltenVK.dylib)" "$w/lib/libMoltenVK.dylib"
	# Vulkan: Wine loads "libMoltenVK.dylib", first from this folder. The loader takes that place and leads on to Wine's own
	# MoltenVK, with the bridge's layer in between. A version without either still has DirectX.
	if [ -f "$w/lib/libMoltenVK.dylib" ] && [ -f "$w/bridge/vulkan-layer/VkLayer_txr_metal_interop.json" ]; then
		put "$driver/lib/libvulkan.1.dylib" "$unix/libMoltenVK.dylib"
		printf '{\n    "file_format_version": "1.0.0",\n    "ICD": {\n        "library_path": "../wine/lib/libMoltenVK.dylib",\n        "api_version": "1.4.0"\n    }\n}\n' > "$new/vulkan/moltenvk.json"
		# For programs that ask for a feature that MoltenVK doesn't have and that they don't use (macos/pcvr-vulkan-features.c).
		put "$driver/lib/libpcvr_vulkan_features.dylib" "$new/vulkan/"
		features_layer > "$new/vulkan/features_layer.json"
	fi
	echo "$stamp" > "$new/stamp"
	rm -rf "$runtime"
	mv "$new" "$runtime" || die 1 "Can't write into $base."
	work=""
}

wine_run() { # the environment of the Wine that was put together
	env -u XR_RUNTIME_JSON -u DYLD_INSERT_LIBRARIES WINEPREFIX="$windows" WINEARCH=win64 WINEDEBUG="${WINEDEBUG:--all}" WINEDLLPATH="$runtime/wine/bridge" \
		WINESERVER="$runtime/wine/bin/wineserver" WINEDLLOVERRIDES="mscoree=;mshtml=" \
		DYLD_FALLBACK_LIBRARY_PATH="$runtime/wine/lib/wine/x86_64-unix:$runtime/wine/lib" "$runtime/wine/bin/$1" "${@:2}"
}

# The Windows drive: made at the first start, and given the files of the tools that are chosen now.
windows_ready() {
	local c="$windows/drive_c" xr stamp
	if [ ! -f "$windows/system.reg" ]; then
		mkdir -p "$windows"
		wine_run wine wineboot --init > /dev/null 2>&1
		wine_run wineserver -w
		[ -f "$windows/system.reg" ] || die 1 "Wine couldn't make its Windows drive. Try the recommended version of Wine."
	fi
	xr=$(chosen xrizer)
	here_now xrizer "$xr" || xr=""
	stamp="$(cat "$runtime/stamp") xrizer=$xr"
	[ "$(cat "$windows/.driverkit" 2>/dev/null)" != "$stamp" ] || return 0
	not_while_running
	put "$runtime"/dlls/*.dll "$c/windows/system32/"
	[ -z "$(ls "$runtime/dlls32")" ] || [ ! -d "$c/windows/syswow64" ] || put "$runtime"/dlls32/*.dll "$c/windows/syswow64/"
	mkdir -p "$c/openxr"
	# Not removed from an earlier version: xrizer has its own folder that is made again each time.
	rm -rf "$c/openxr/xrizer"
	printf '{"file_format_version":"1.0.0","runtime":{"library_path":"C:\\\\windows\\\\system32\\\\wineopenxr.dll"}}\n' > "$c/openxr/wineopenxr64.json"
	printf '{"file_format_version":"1.0.0","runtime":{"library_path":"C:\\\\windows\\\\syswow64\\\\wineopenxr.dll"}}\n' > "$c/openxr/wineopenxr32.json"
	wine_run wine reg add 'HKLM\Software\Khronos\OpenXR\1' /v ActiveRuntime /t REG_SZ /d 'C:\openxr\wineopenxr64.json' /f /reg:64 > /dev/null 2>&1 ||
		die 1 "Our driver couldn't be registered in Wine. Try the recommended version of Wine."
	wine_run wine reg add 'HKLM\Software\Khronos\OpenXR\1' /v ActiveRuntime /t REG_SZ /d 'C:\openxr\wineopenxr32.json' /f /reg:32 > /dev/null 2>&1
	if [ -n "$xr" ]; then
		put "$(dirname "$(dirname "$(part_in "$(folder xrizer "$xr")" bin/vrclient_x64.dll)")")" "$c/openxr/xrizer"
	fi
	wine_run wineserver -w
	echo "$stamp" > "$windows/.driverkit"
}

# SteamVR games ask this file where SteamVR is. It says Xrizer only while Xrizer is wanted; one that was there before comes back.
openvr_file() {
	local user file
	for user in "$windows"/drive_c/users/*; do
		[ -d "$user" ] && [ "$(basename "$user")" != Public ] || continue
		file="$user/AppData/Local/openvr/openvrpaths.vrpath"
		if [ "$xrizer" = 1 ]; then
			mkdir -p "$(dirname "$file")"
			[ ! -f "$file" ] || grep -qF 'C:\\openxr\\xrizer' "$file" || mv "$file" "$file.before"
			printf '{"jsonid":"vrpathreg","runtime":["C:\\\\openxr\\\\xrizer"],"version":1}\n' > "$file"
		elif [ -f "$file" ] && grep -qF 'C:\\openxr\\xrizer' "$file"; then
			rm "$file"
			[ ! -f "$file.before" ] || mv "$file.before" "$file"
		fi
	done
}
xrizer_here() {
	local v
	v=$(chosen xrizer)
	here_now xrizer "$v" || die 2 "Xrizer isn't downloaded yet: Driver tab, Windows PCVR Tools."
	xrizer_folder=$(dirname "$(dirname "$(part_in "$(folder xrizer "$v")" bin/vrclient_x64.dll)")")
}
# For games that another launcher (Alloy, CrossOver) opens in a Wine of its own, which isn't touched: Xrizer with the OpenXR
# loader that it asks for, in one folder.
xrizer_for_launchers() {
	local to="$base/xrizer-for-launchers" loader
	xrizer_here
	rm -rf "$to.$$"
	put "$xrizer_folder" "$to.$$"
	loader=$(part_in "$(folder bridge "$(chosen bridge)")" openxr_loader.dll | grep -v i386 | head -n 1)
	loader=${loader:-$(find "$(folder bridge "$(chosen bridge)")" -name openxr_loader.dll ! -path '*i386*' 2>/dev/null | head -n 1)}
	[ -z "$loader" ] || put "$loader" "$to.$$/"
	rm -rf "$to"
	mv "$to.$$" "$to" || die 1 "Can't write into $base."
	echo "$to"
}

# For the VR games that Alloy opens in its own Wine: our parts in a folder of ours, which macos/pcvr-launcher-hook.c hands to
# that Wine in memory. Nothing of the launcher, its games or their Windows drives is changed.
for_launchers() {
	local to="$base/for-launchers" new stamp t bridge dxmt vulkan="" file hook="$driver/lib/libpcvr_launcher_hook.dylib" client="$driver/src/xrt/targets/openxr/libopenxr_monado.dylib"
	for t in bridge dxmt; do
		here_now "$t" "$(chosen "$t")" || die 2 "$(name_of "$t") isn't downloaded yet: Driver tab, Windows PCVR Tools."
		fits "$t" "$(chosen "$t")" || die 2 "$(name_of "$t") $(chosen "$t") needs a newer macOS. Choose another version: Driver tab, Windows PCVR Tools."
	done
	[ -f "$hook" ] && [ -f "$client" ] || die 2 "The part of our driver for Windows games isn't here."
	# Vulkan games need more: the loader, the bridge's layer and a MoltenVK. Without one of them there is still DirectX.
	if [ -z "$(lines vulkan "$(chosen vulkan)" | cut -d'|' -f8)" ]; then
		[ ! -d "$(folder wine "$(chosen wine)")" ] || vulkan=$(part_in "$(folder wine "$(chosen wine)")" lib/libMoltenVK.dylib)
	elif here_now vulkan "$(chosen vulkan)" && fits vulkan "$(chosen vulkan)"; then
		vulkan=$(part_in "$(folder vulkan "$(chosen vulkan)")" macOS/libMoltenVK.dylib)
	fi
	[ -f "$(part_in "$(folder bridge "$(chosen bridge)")" vulkan-layer/VkLayer_txr_metal_interop.json)" ] || vulkan=""
	for file in libvulkan.1.dylib libpcvr_vulkan_features.dylib; do [ -f "$driver/lib/$file" ] || vulkan=""; done
	stamp="2 $(chosen bridge) $(chosen dxmt) $(stat -f %m.%z "$hook") $(stat -f %m.%z "$client")"
	[ -z "$vulkan" ] || stamp="$stamp vulkan=$vulkan $(stat -f %m.%z "$driver/lib/libvulkan.1.dylib") $(stat -f %m.%z "$driver/lib/libpcvr_vulkan_features.dylib")"
	if [ "$(cat "$to/stamp" 2>/dev/null)" != "$stamp" ]; then
		bridge=$(dirname "$(dirname "$(part_in "$(folder bridge "$(chosen bridge)")" x86_64-unix/wineopenxr.so)")") dxmt=$(folder dxmt "$(chosen dxmt)")
		new="$base/.for-launchers.$$" work="$base/.for-launchers.$$"
		mkdir -p "$new/x86_64-unix" "$new/x86_64-windows" "$new/lib" "$new/driver" || die 1 "Can't write into $base."
		put "$(dirname "$(part_in "$dxmt" x86_64-unix/winemetal.so)")"/* "$bridge/x86_64-unix/wineopenxr.so" "$new/x86_64-unix/"
		put "$(dirname "$(part_in "$dxmt" x86_64-windows/d3d11.dll)")"/*.dll "$bridge/x86_64-windows/wineopenxr.dll" "$new/x86_64-windows/"
		put "$bridge/lib/libopenxr_loader.dylib" "$new/lib/"
		put "$hook" "$new/"
		put "$client" "$new/driver/"
		printf '{\n    "file_format_version": "1.0.0",\n    "runtime": {\n        "name": "Monado",\n        "library_path": "./libopenxr_monado.dylib"\n    }\n}\n' > "$new/driver/openxr_monado.json"
		# For the game's OpenXR loader. There "Z:" is this Mac's disk; "\" is written twice in such a file.
		printf '{"file_format_version":"1.0.0","runtime":{"library_path":"Z:%s"}}\n' "$(printf '%s' "$to/x86_64-windows/wineopenxr.dll" | sed 's|/|\\\\|g')" > "$new/wineopenxr64.json"
		if [ -n "$vulkan" ]; then
			mkdir "$new/vulkan"
			put "$vulkan" "$driver/lib/libvulkan.1.dylib" "$driver/lib/libpcvr_vulkan_features.dylib" "$bridge/vulkan-layer"/* "$new/vulkan/"
			printf '{\n    "file_format_version": "1.0.0",\n    "ICD": {\n        "library_path": "./libMoltenVK.dylib",\n        "api_version": "1.4.0"\n    }\n}\n' > "$new/vulkan/moltenvk.json"
			features_layer > "$new/vulkan/features_layer.json"
		fi
		echo "$stamp" > "$new/stamp"
		rm -rf "$to"
		mv "$new" "$to" || die 1 "Can't write into $base."
		work=""
	fi
	echo "$to"
}

ready() {
	[ "$xrizer" = 0 ] || xrizer_here
	rosetta || die 2 "Windows games need Rosetta, Apple's add-on for Intel programs. Get it in Terminal: softwareupdate --install-rosetta"
	put_together
	[ "$graphics" != vulkan ] || [ -f "$runtime/vulkan/moltenvk.json" ] || die 2 "These versions of Wine and the OpenXR bridge don't have what Vulkan games need. Choose others: Driver tab, Windows PCVR Tools."
	windows_ready
	openvr_file
}
options=0
take_options() { # [--graphics directx|vulkan] [--xrizer] ...: how many words they were, in $options
	while :; do
		case ${1:-} in
		--graphics)
			case ${2:-} in directx | vulkan) graphics=$2 ;; *) die 64 "--graphics is directx or vulkan." ;; esac
			shift 2
			options=$((options + 2))
			;;
		--xrizer)
			xrizer=1
			shift
			options=$((options + 1))
			;;
		*) return 0 ;;
		esac
	done
}

# Stays until the last Windows program has ended, also what this one started (Steam goes on by itself): only then can another
# be started without losing Wine's own processes.
run_program() { # PROGRAM [ARGUMENT...]
	local code
	export WINEPREFIX="$windows" WINEARCH=win64 WINEDEBUG="${WINEDEBUG:--all}" WINEDLLPATH="$runtime/wine/bridge" WINESERVER="$runtime/wine/bin/wineserver"
	export DYLD_FALLBACK_LIBRARY_PATH="$runtime/wine/lib/wine/x86_64-unix:$runtime/wine/lib" MWXR_NATIVE_RUNTIME_JSON="$runtime/driver/openxr_monado.json"
	# Those are for the Mac's own programs.
	unset XR_RUNTIME_JSON VK_DRIVER_FILES DYLD_INSERT_LIBRARIES WINEDLLOVERRIDES
	if [ "$graphics" != directx ] && [ -f "$runtime/vulkan/moltenvk.json" ]; then
		export VK_DRIVER_FILES="$runtime/vulkan/moltenvk.json"
		export VK_ADD_LAYER_PATH="$runtime/vulkan:$runtime/wine/bridge/vulkan-layer${VK_ADD_LAYER_PATH:+:$VK_ADD_LAYER_PATH}"
		export VK_INSTANCE_LAYERS="${VK_INSTANCE_LAYERS:+$VK_INSTANCE_LAYERS:}VK_LAYER_PSVR2_features:VK_LAYER_TXR_metal_interop"
	fi
	unset VR_OVERRIDE
	[ "$xrizer" = 0 ] || export VR_OVERRIDE='C:\openxr\xrizer'
	"$runtime/wine/bin/wine" "$@"
	code=$?
	"$WINESERVER" -w
	exit "$code"
}

[ -f "$list_file" ] || die 1 "The list of the tools isn't here: $list_file"
case ${1:-} in
list) list ;;
get) known "${2:-}" "${3:-}"; get "$2" "$3" ;;
get-chosen)
	for tool in $tools; do get "$tool" "$(chosen "$tool")"; done
	;;
use | take)
	known "${2:-}" "${3:-}"
	[ "$1" = use ] || get "$2" "$3"
	here_now "$2" "$3" || die 2 "$(name_of "$2") $3 isn't downloaded yet."
	fits "$2" "$3" || die 1 "$(name_of "$2") $3 needs macOS $(needs "$2" "$3") or newer; this Mac has macOS $(macos_now)."
	choose "$2" "$3"
	echo "$(name_of "$2") $3 is used from the next start on. That first start takes about 20 seconds longer."
	;;
cancel)
	for part in "$base"/tools/*/.*.[0-9]*; do
		pid=${part##*.}
		case $(ps -ww -o command= -p "$pid" 2> /dev/null) in *pcvr.sh*) ;; *) continue ;; esac
		kill "$pid" 2> /dev/null # it cleans up, once what it waits for has ended
		pkill -P "$pid" 2> /dev/null
		echo "The download was stopped."
	done
	;;
use-tested)
	rm -f "$base/chosen"
	echo "The recommended versions are chosen again."
	;;
remove)
	known "${2:-}" "${3:-}"
	! with_wine "$2" "$3" || die 1 "This one is a part of Wine."
	not_while_running
	[ ! -f "$runtime/stamp" ] || ! grep -q " $2=$3 " "$runtime/stamp" || rm -rf "$runtime" # it has a copy in it
	rm -rf "$(folder "$2" "$3")"
	echo "Removed $(name_of "$2") $3. Games and saves stay."
	;;
ready)
	shift
	take_options "$@"
	ready
	;;
run)
	shift
	take_options "$@"
	shift "$options"
	[ $# -gt 0 ] || die 64 "Which program?"
	ready
	run_program "$@"
	;;
xrizer)
	xrizer_here
	echo "$xrizer_folder"
	;;
xrizer-for-launchers) xrizer_for_launchers ;;
for-launchers) for_launchers ;;
close)
	[ -n "${2:-}" ] || die 64 "Which program?"
	! running || wine_run wine taskkill /im "$(basename "$2")" > /dev/null 2>&1 || true
	;;
quit)
	running || exit 0
	wine_run wineserver -k
	wine_run wineserver -w
	echo "The Windows programs were ended."
	;;
-h | --help | "") usage ;;
*) die 64 "Unknown: $1 (--help explains the options)" ;;
esac
