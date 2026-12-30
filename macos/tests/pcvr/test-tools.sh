#!/bin/bash
# Copyright 2026, PSVR2-DriverKit contributors
# SPDX-License-Identifier: BSL-1.0
#
# macos/pcvr.sh with small stand-ins for the tools: downloading, choosing, putting together, swapping and removing. Nothing is
# downloaded, no Wine runs, and only a temporary folder is written to. A few seconds.
set -uo pipefail
root=$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)
T=$(cd "$(mktemp -d "${TMPDIR:-/tmp}/pcvr-tools-test.XXXXXX")" && pwd -P)
trap 'rm -rf "$T"' EXIT
failed=0 count=0
export DRIVERKIT_PCVR_DIR="$T/my files/pcvr" DRIVERKIT_PCVR_LIST="$T/list" DRIVERKIT_PCVR_BUILD="$T/build" DRIVERKIT_PCVR_MACOS=26.5
dir=$DRIVERKIT_PCVR_DIR
check() { count=$((count + 1)); local what=$1; shift; "$@" || { echo "FAIL: $what${out:+ ($out)}"; failed=1; }; }
run() { out=$(/bin/bash "$root/macos/pcvr.sh" "$@" 2>&1); code=$?; }
is() { check "$2: code $code, not $1" [ "$code" = "$1" ]; }
says() { check "says \"$1\"" grep -qF -- "$1" <<<"$out"; }
has() { check "$1 has $2" grep -qF -- "$2" "$1"; }
file() { mkdir -p "$(dirname "$1")"; printf '%s\n' "$2" > "$1"; }

make() { # TOOL VERSION: the archives and their lines in the list
	local s="$T/make/$1-$2" half extra=${3:-} macos=${4:-}
	case $1 in
	wine)
		w="$s/all/Wine $2.app/Contents/Resources/wine"
		file "$w/lib/wine/x86_64-unix/ntdll.so" "wine $2"; file "$w/lib/wine/x86_64-windows/d3d11.dll" "wine's own"; file "$w/lib/wine/i386-windows/d3d11.dll" "wine's own"
		file "$w/lib/libMoltenVK.dylib" "moltenvk $2"
		file "$w/bin/wineserver" "#!/bin/bash"
		mkdir -p "$w/bin"
		cat > "$w/bin/wine" <<'W'
#!/bin/bash
case $1 in
wineboot) mkdir -p "$WINEPREFIX/drive_c/windows/system32" "$WINEPREFIX/drive_c/windows/syswow64" "$WINEPREFIX/drive_c/users/me" && touch "$WINEPREFIX/system.reg" ;;
reg) echo "$@" >> "$WINEPREFIX/registry" ;;
*) env > "$WINEPREFIX/started"; printf 'arg[%s]\n' "$@" >> "$WINEPREFIX/started"; exit 7 ;;
esac
W
		chmod +x "$w"/bin/* ;;
	bridge)
		b="$s/mac/threshold-wine-xr"
		file "$b/x86_64-unix/wineopenxr.so" "bridge $2"; file "$b/lib/libopenxr_loader.dylib" "loader $2"; file "$b/vulkan-layer/VkLayer_txr_metal_interop.json" "{}"
		b="$s/win/threshold-wine-xr"
		file "$b/x86_64-windows/wineopenxr.dll" "bridge $2"; file "$b/i386-windows/wineopenxr.dll" "bridge32 $2"; file "$b/openxr_loader.dll" "loader $2" ;;
	dxmt)
		file "$s/mac/dxmt/x86_64-unix/winemetal.so" "dxmt $2"
		for half in d3d11 d3d10core dxgi winemetal; do file "$s/win/dxmt/x86_64-windows/$half.dll" "dxmt $2 $extra"; file "$s/win/dxmt/i386-windows/$half.dll" "dxmt32 $2"; done ;;
	vulkan) file "$s/all/MoltenVK/MoltenVK/dynamic/dylib/macOS/libMoltenVK.dylib" "molten $2" ;;
	xrizer) file "$s/win/xrizer/bin/vrclient_x64.dll" "xrizer $2" ;;
	odd) file "$s/all/readme" "nothing of use" ;;
	esac
	for half in "$s"/*; do
		tar -cJf "$half.tar.xz" -C "$half" .
		echo "${5:-$1}|$2|$([ "$2" != 1 ] || echo tested)|$macos|2026-01-01|$(stat -f %z "$half.tar.xz")|$(shasum -a 256 "$half.tar.xz" | cut -d' ' -f1)|file://$half.tar.xz" >> "$T/list"
	done
}
for tool in wine bridge dxmt xrizer; do make $tool 1; make $tool 2; done
echo "vulkan|with-wine|tested||2026-01-01|0||" >> "$T/list"
make vulkan 5
make dxmt 3 macosx27.0.0      # says in its files that it needs macOS 27
make dxmt 4 "" 27             # the list says so
make odd 9 "" "" bridge       # isn't laid out as a bridge
file "$T/bad.tar.xz" "changed on the way"
echo "xrizer|8||||$(stat -f %z "$T/bad.tar.xz")|0000|file://$T/bad.tar.xz" >> "$T/list"
echo "xrizer|7||||10|0000|file://$T/isnt-there" >> "$T/list"
file "$DRIVERKIT_PCVR_BUILD/src/xrt/targets/openxr/libopenxr_monado.dylib" client
file "$DRIVERKIT_PCVR_BUILD/lib/libvulkan.1.dylib" "vulkan loader"
file "$DRIVERKIT_PCVR_BUILD/lib/libpcvr_vulkan_features.dylib" "features layer"
file "$DRIVERKIT_PCVR_BUILD/lib/libpcvr_launcher_hook.dylib" "launcher hook"

# Nothing here yet: the tested ones are chosen
run list; is 0 "list"; says "wine|1|no|chosen|tested"; says "dxmt|4|no|||27|no|"; says "wine|2|no|||"; says "rosetta|"
run ready; is 2 "nothing downloaded"; says "Wine 1 isn't downloaded yet"
run for-launchers; is 2 "for Alloy, nothing downloaded"; says "The OpenXR bridge isn't downloaded yet"
run get wine 99; is 64 "a version that isn't in the list"
run get "../x" 1; is 64 "a tool that isn't in the list"
run use wine 2; is 2 "choosing what isn't here"

# Downloads that go wrong leave nothing
run get xrizer 8; is 1 "another file than it should be"; says "isn't the file it should be"
run get xrizer 7; is 1 "no such file"; says "couldn't be downloaded"
run get bridge 9; is 1 "a wrong layout"; says "isn't laid out"
run get dxmt 4; is 1 "too new for this macOS"; says "needs macOS 27"
check "nothing is left of them" [ -z "$(find "$dir/tools" -type f)" ]

run get-chosen; is 0 "the tested ones"; for tool in wine bridge dxmt xrizer; do run list; says "$tool|1|here|chosen|tested"; done
run get wine 1; is 0 "again"; says "is here already"

# Put together and started
run run "C game.exe" "two words" ""; is 7 "the program's own exit code"
r="$dir/runtime" c="$dir/windows/drive_c"
has "$r/wine/lib/wine/x86_64-windows/d3d11.dll" "dxmt 1"; has "$r/wine/lib/wine/i386-windows/d3d11.dll" "dxmt32 1"; has "$r/wine/lib/wine/x86_64-unix/wineopenxr.so" "bridge 1"
has "$r/wine/lib/wine/x86_64-unix/libMoltenVK.dylib" "vulkan loader"; has "$r/wine/lib/libMoltenVK.dylib" "moltenvk 1"
has "$c/windows/system32/d3d11.dll" "dxmt 1"; has "$c/windows/system32/wineopenxr.dll" "bridge 1"; has "$c/windows/syswow64/wineopenxr.dll" "bridge32 1"; has "$c/windows/system32/openxr_loader.dll" "loader 1"
v="$c/users/me/AppData/Local/openvr/openvrpaths.vrpath"
check "Xrizer isn't used by itself" [ ! -e "$v" ]; check "no VR_OVERRIDE by itself" [ -z "$(grep ^VR_OVERRIDE "$dir/windows/started")" ]
has "$dir/windows/started" "arg[C game.exe]"; has "$dir/windows/started" "arg[two words]"; has "$dir/windows/started" "arg[]"
has "$dir/windows/started" "MWXR_NATIVE_RUNTIME_JSON=$r/driver/openxr_monado.json"; has "$dir/windows/started" "WINEPREFIX=$dir/windows"
check "the downloaded Wine stays as it was" grep -q "wine's own" "$dir/tools/wine/1/Wine 1.app/Contents/Resources/wine/lib/wine/x86_64-windows/d3d11.dll"
file "$c/users/me/save.dat" "a saved game"

# Xrizer only when it is asked for; the list that a game had before comes back
file "$v" "a list of its own"
run run --graphics directx --xrizer game.exe; is 7 "with Xrizer"; has "$dir/windows/started" 'VR_OVERRIDE=C:\openxr\xrizer'; has "$dir/windows/started" "arg[game.exe]"
has "$c/openxr/xrizer/bin/vrclient_x64.dll" "xrizer 1"; has "$v" 'C:\\openxr\\xrizer'
run ready --xrizer; run run game.exe; is 7 "Xrizer off again"; has "$v" "a list of its own"; check "VR_OVERRIDE is gone" [ -z "$(grep ^VR_OVERRIDE "$dir/windows/started")" ]
run xrizer; is 0 "where Xrizer is"; says "$dir/tools/xrizer/1"
run xrizer-for-launchers; is 0 "for other launchers"; says "$dir/xrizer-for-launchers"; has "$dir/xrizer-for-launchers/bin/vrclient_x64.dll" "xrizer 1"; has "$dir/xrizer-for-launchers/openxr_loader.dll" "loader 1"
fl="$dir/for-launchers"
run for-launchers; is 0 "for Alloy's VR games"; says "$fl"; has "$fl/x86_64-windows/d3d11.dll" "dxmt 1"; has "$fl/libpcvr_launcher_hook.dylib" "launcher hook"; has "$fl/driver/libopenxr_monado.dylib" client
check "its runtime file can be read" plutil -convert xml1 -o /dev/null "$fl/wineopenxr64.json"; has "$fl/wineopenxr64.json" '\\for-launchers\\x86_64-windows\\wineopenxr.dll'
if [ -f "$fl/vulkan/moltenvk.json" ]; then
	for part in libvulkan.1.dylib libMoltenVK.dylib libpcvr_vulkan_features.dylib VkLayer_txr_metal_interop.json; do check "for Alloy's Vulkan games: $part" [ -f "$fl/vulkan/$part" ]; done
	for part in moltenvk features_layer; do check "$part.json can be read" plutil -convert xml1 -o /dev/null "$fl/vulkan/$part.json"; done
else
	check "Vulkan for Alloy's games" false
fi
before=$(stat -f %i "$fl"); run for-launchers; check "not made again when nothing changed" [ "$before" = "$(stat -f %i "$fl")" ]

# Each one swapped by itself, then all: the others and the saved game stay
for tool in wine bridge dxmt xrizer; do run get $tool 2; is 0 "$tool 2"; done
run use dxmt 2; is 0 "dxmt 2"; run ready; is 0 "dxmt swapped"
has "$c/windows/system32/d3d11.dll" "dxmt 2"; has "$r/wine/lib/wine/x86_64-unix/winemetal.so" "dxmt 2"; has "$c/windows/system32/wineopenxr.dll" "bridge 1"
run use bridge 2; run ready; is 0 "bridge swapped"; has "$c/windows/system32/wineopenxr.dll" "bridge 2"; has "$c/windows/system32/openxr_loader.dll" "loader 2"
run use xrizer 2; run ready; is 0 "xrizer swapped"; has "$c/openxr/xrizer/bin/vrclient_x64.dll" "xrizer 2"
run use wine 2; run ready; is 0 "wine swapped"; has "$r/wine/lib/wine/x86_64-unix/ntdll.so" "wine 2"; has "$c/users/me/save.dat" "a saved game"
run list; says "wine|2|here|chosen|"; says "wine|1|here||tested"
run use-tested; is 0 "back to the tested ones"; run ready; has "$c/windows/system32/d3d11.dll" "dxmt 1"; has "$r/wine/lib/wine/x86_64-unix/ntdll.so" "wine 1"

# Vulkan: Wine's own is there without a download; another one takes its place
run list; says "vulkan|with-wine|here|chosen|tested"; run remove vulkan with-wine; is 1 "a part of Wine can't be removed"
run take vulkan 5; is 0 "another MoltenVK"; run ready; is 0 "vulkan swapped"; has "$r/wine/lib/libMoltenVK.dylib" "molten 5"; has "$r/wine/lib/wine/x86_64-unix/libMoltenVK.dylib" "vulkan loader"
run use vulkan with-wine; run ready; has "$r/wine/lib/libMoltenVK.dylib" "moltenvk 1"

# What the game draws with: only that is on, and only that has to be here
run run --graphics directx game.exe; is 7 "directx"; check "no Vulkan for a DirectX game" [ -z "$(grep ^VK_ "$dir/windows/started")" ]
run run --graphics vulkan game.exe; is 7 "vulkan"; has "$dir/windows/started" "VK_DRIVER_FILES=$r/vulkan/moltenvk.json"; has "$dir/windows/started" "VK_INSTANCE_LAYERS=VK_LAYER_PSVR2_features:VK_LAYER_TXR_metal_interop"; has "$dir/windows/started" "VK_ADD_LAYER_PATH=$r/vulkan:$r/wine/bridge/vulkan-layer"; has "$r/vulkan/libpcvr_vulkan_features.dylib" "features layer"; has "$r/vulkan/features_layer.json" "./libpcvr_vulkan_features.dylib"; check "its description can be read" plutil -convert xml1 -o /dev/null "$r/vulkan/features_layer.json"; has "$dir/windows/started" "arg[game.exe]"
run run --graphics opengl game.exe; is 64 "neither"
run remove dxmt 1; run ready --graphics directx; is 2 "directx without DXMT"; says "DXMT 1 isn't downloaded yet"
run ready --graphics vulkan; is 0 "vulkan without DXMT"; has "$c/windows/system32/d3d11.dll" "wine's own"
run get dxmt 1; run ready --graphics directx; is 0 "DXMT is back"; has "$c/windows/system32/d3d11.dll" "dxmt 1"

# A version whose files need a newer macOS than its line says
run get dxmt 3; is 0 "macOS 27, only its files say so"; says "can't be used on this Mac"
run use dxmt 3; is 1 "choosing it"; run list; says "dxmt|3|here|||27|no|"
DRIVERKIT_PCVR_MACOS=27.0 run use dxmt 3; is 0 "on macOS 27"; run ready --graphics directx; is 2 "back on macOS 26"; says "Choose another version"
run use-tested

# Removed: the chosen one is missed, games stay. Without xrizer everything else goes on
run remove xrizer 1; is 0 "remove xrizer"; run ready; is 0 "without xrizer"; check "no xrizer in the Windows drive" [ ! -e "$c/openxr/xrizer" ]
for how in "ready --xrizer" xrizer xrizer-for-launchers; do run $how; is 2 "$how without Xrizer"; says "Xrizer isn't downloaded yet"; done
run remove wine 1; is 0 "remove wine"; check "wine is gone" [ ! -e "$dir/tools/wine/1" ]; run ready; is 2 "the chosen one is missing"
has "$c/users/me/save.dat" "a saved game"
file "$dir/chosen" "wine=0.1-gone-from-the-list"; run list; says "wine|1|no|chosen|tested"
DRIVERKIT_PCVR_ROSETTA=no run ready; is 2 "no Rosetta"; says "softwareupdate --install-rosetta"
echo "$count checks, $([ $failed = 0 ] && echo "all passed" || echo "some FAILED")"
exit $failed
