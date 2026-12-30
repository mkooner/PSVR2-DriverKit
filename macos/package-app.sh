#!/bin/bash
# Copyright 2026, PSVR2-DriverKit contributors
# SPDX-License-Identifier: BSL-1.0
#
# Makes the app Mac users get, as windows/package.ps1 does for Windows: PSVR2-DriverKit.app with the DriverKit window, the
# driver, monado-service, every library they need (no Homebrew), and the licences. Nothing is uploaded or installed.
#
#   macos/package-app.sh --version 0.6 --out DIR [--testing] [--check]
#
#   --testing   also with libraries whose licence (GPL) doesn't go with ours, for our own Macs only: don't pass that one on
#   --check     only look whether all parts are there
#
# Makes in DIR, and overwrites nothing there:
#   PSVR2-DriverKit.app                             the app; Contents/Resources/package.json lists its files and hashes
#   PSVR2-DriverKit-<version>-macOS-arm64.zip       the same
#   macos-release.json                              version, zip, size, SHA-256
#
# macos/build-release.sh does all of it, from a fresh copy of the project on. This one needs our own libraries (macos/tools/build-libraries.sh) and after them both builds of the driver (macos/app/build.sh, and the one macos/service.sh describes), and macos/build-pcvr-client.sh. The app is signed "ad hoc":
# without an Apple Developer ID macOS warns about it on a Mac that downloaded it.
set -euo pipefail
here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
root=$(dirname "$here")
brew=${HOMEBREW_PREFIX:-/opt/homebrew} deps="$root/build-macos-deps"
version="" out="" testing=0 check=0
usage() { awk 'NR < 5 { next } /^#/ { sub(/^# ?/, ""); print; next } { exit }' "$0"; }
while [ $# -gt 0 ]; do
	case $1 in
	--version) version=${2:-}; shift ;;
	--out) out=${2:-}; shift ;;
	--testing) testing=1 ;;
	--check) check=1 ;;
	-h | --help) usage; exit 0 ;;
	*) echo "Unknown option: $1 (--help explains the options)" >&2; exit 64 ;;
	esac
	shift || { echo "The last option needs a value." >&2; exit 64; }
done
[[ $version =~ ^[0-9]+(\.[0-9]+){1,2}(-[0-9A-Za-z.]+)?$ ]] || { echo "--version takes a version such as 0.6 or 1.0-rc1." >&2; exit 64; }
[ -n "$out" ] || { echo "--out takes the folder to make it in." >&2; exit 64; }

# ---- what has to be there ----
service="$root/build-macos-service" direct="$root/build-macos-metal" intel="$root/build-pcvr-x86_64" targets=src/xrt/targets
models="$root/monado/src/xrt/targets/steamvr_hand_view/resources/rendermodels"
needed=("$service/$targets/service/monado-service" "$service/$targets/openxr/libopenxr_monado.dylib"
	"$service/$targets/steamvr_hand_view/psvr2-xr-models" "$direct/$targets/openxr/libopenxr_monado.dylib"
	"$service/$targets/steamvr_hand_view/psvr2-eye-calibration" "$deps/install/lib/libonnxruntime.1.dylib"
	"$here/pcvr.sh" "$here/pcvr-tools.list" "$intel/$targets/openxr/libopenxr_monado.dylib" "$intel/lib/libvulkan.1.dylib" "$intel/lib/libpcvr_vulkan_features.dylib"
	"$intel/lib/libpcvr_launcher_hook.dylib"
	"$here/get-hand-models.sh" "$root/models/umetrack/backbone.onnx" "$root/models/mediapipe/hand_landmarks_detector.onnx"
	"$models/ATTRIBUTION.md" "$here/tools/displays/build/displays" "$here/service.sh" "$here/tools/port-state.sh"
	"$brew/lib/libMoltenVK.dylib" "$root/launcher-gui/assets/icon/512.png")
missing=0
for f in "${needed[@]}"; do [ -e "$f" ] || { echo "missing: $f" >&2; missing=1; }; done
# A driver and a service of different builds refuse each other: none of the parts may be left from an earlier one.
version_now=$("$here/tools/driver-version.sh")
for f in "${needed[@]}"; do
	case $f in */libopenxr_monado.dylib | */monado-service) ;; *) continue ;; esac
	[ ! -e "$f" ] || LC_ALL=C grep -qaF "$version_now" "$f" || { echo "not of the driver's source as it is now ($version_now), build it again: $f" >&2; missing=1; }
done
[ $missing = 0 ] || { echo "No package was made: the parts above aren't there." >&2; exit 3; }
[ $check = 0 ] || { echo "All parts are there; the window would be built."; exit 0; }

mkdir -p "$out"
out=$(cd "$out" && pwd)
app="$out/PSVR2-DriverKit.app" zip="$out/PSVR2-DriverKit-$version-macOS-arm64.zip"
for f in "$app" "$zip"; do [ ! -e "$f" ] || { echo "$f is there already: take another --out, or remove it yourself." >&2; exit 1; }; done

echo "== The window"
"$here/build-app.sh"
work=$(mktemp -d "${TMPDIR:-/tmp}/driverkit-package.XXXXXX")
trap 'rm -rf "$work"' EXIT

contents="$app/Contents" res="$app/Contents/Resources"
mkdir -p "$contents/MacOS" "$res/macos/app" "$res/macos/tools/displays/build" "$res/licenses"
cp "$root/launcher-gui/target/release/PSVR2-DriverKit" "$contents/MacOS/"

echo "== The scripts and the driver"
for f in collect-logs common headset launch settings-list settings signal status stop; do cp "$here/app/$f.sh" "$res/macos/app/"; done
cp "$here/app/remove-personal-data.pl" "$res/macos/app/"
cp "$here/service.sh" "$here/get-hand-models.sh" "$here/pcvr.sh" "$here/pcvr-tools.list" "$res/macos/"
# For Windows games, which run as Intel programs. The other tools for them are downloaded by the user, in the Driver tab.
mkdir -p "$res/build-pcvr-x86_64/$targets/openxr" "$res/build-pcvr-x86_64/lib"
cp "$intel/$targets/openxr/libopenxr_monado.dylib" "$res/build-pcvr-x86_64/$targets/openxr/"
cp "$intel/lib/libvulkan.1.dylib" "$intel/lib/libpcvr_vulkan_features.dylib" "$intel/lib/libpcvr_launcher_hook.dylib" "$res/build-pcvr-x86_64/lib/"
# Hand tracking's models, without Mercury's two: they have no stated licence, get-hand-models.sh gets them when first used.
mkdir "$res/models"
cp -R "$root/models/umetrack" "$root/models/mediapipe" "$res/models/"
cp "$here/tools/port-state.sh" "$res/macos/tools/"
cp "$here/tools/displays/build/displays" "$res/macos/tools/displays/build/"
for b in service metal; do
	to="$res/build-macos-$b"
	mkdir -p "$to/$targets/openxr" "$to/lib" "$to/vulkan"
	cp "$root/build-macos-$b/$targets/openxr/libopenxr_monado.dylib" "$to/$targets/openxr/"
	# Relative, as OpenXR allows: the app can be moved.
	printf '{\n    "file_format_version": "1.0.0",\n    "runtime": {\n        "name": "Monado",\n        "library_path": "%s"\n    }\n}\n' \
		"./$targets/openxr/libopenxr_monado.dylib" > "$to/openxr_monado-dev.json"
	sed 's|"library_path": *"[^"]*"|"library_path": "../lib/libMoltenVK.dylib"|' "$brew/etc/vulkan/icd.d/MoltenVK_icd.json" > "$to/vulkan/MoltenVK_icd.json"
done
mkdir -p "$res/build-macos-service/$targets/service" "$res/build-macos-service/$targets/steamvr_hand_view" "$res/build-macos-service/resources"
cp "$service/$targets/service/monado-service" "$res/build-macos-service/$targets/service/"
cp "$service/$targets/steamvr_hand_view/psvr2-xr-models" "$service/$targets/steamvr_hand_view/psvr2-eye-calibration" "$res/build-macos-service/$targets/steamvr_hand_view/"
cp -R "$models" "$res/build-macos-service/resources/"

echo "== The libraries"
/usr/bin/python3 -I "$here/tools/package_libraries.py" "$brew" "$deps" "$res/build-macos-service" "$res/build-macos-metal" > "$work/kegs"
sed 's/^/   /' "$work/kegs"
# Checked by hand: under the GPL alone, so a package with them would have to be under the GPL as a whole.
if [ -n "$(find "$res" -name 'libcholmod*' -o -name 'libspqr*')" ]; then
	[ $testing = 1 ] || { rm -rf "$app"; echo "No package was made: Homebrew's Ceres brings CHOLMOD and SPQR, which are under the GPL. A Ceres built without
SuiteSparse doesn't need them, and our driver never uses them. --testing makes one all the same, for our own Macs only." >&2; exit 5; }
	echo "FOR TESTING ON OUR OWN MACS ONLY: has CHOLMOD and SPQR (GPL). Don't pass this one on." > "$res/DO-NOT-DISTRIBUTE.txt"
fi

echo "== The licences"
/usr/bin/python3 -I "$here/tools/package_licences.py" "$root" "$brew" "$deps" "$work/kegs" "$version" "$res/licenses"

echo "== Icon and Info.plist"
set="$work/icon.iconset" icon="$root/launcher-gui/assets/icon"
mkdir "$set"
for s in 16 32 128 256 512; do cp "$icon/$s.png" "$set/icon_${s}x$s.png"; done
cp "$icon/32.png" "$set/icon_16x16@2x.png"; cp "$icon/64.png" "$set/icon_32x32@2x.png"
cp "$icon/256.png" "$set/icon_128x128@2x.png"; cp "$icon/512.png" "$set/icon_256x256@2x.png"
iconutil -c icns -o "$res/PSVR2-DriverKit.icns" "$set"
# The newest macOS that any part was built for: Homebrew's libraries are built for the macOS they are installed on.
oldest=$(find "$app" -type f \( -perm +111 -o -name '*.dylib' \) -exec otool -l {} \; 2>/dev/null | awk '$1 == "minos" { print $2 }' | sort -V | tail -1)
plist="$contents/Info.plist"
plutil -create xml1 "$plist"
while IFS='|' read -r key value; do plutil -insert "$key" -string "$value" "$plist"; done <<EOF
CFBundleName|PSVR2-DriverKit
CFBundleDisplayName|PSVR2-DriverKit
CFBundleIdentifier|org.psvr2-driverkit.app
CFBundleExecutable|PSVR2-DriverKit
CFBundleIconFile|PSVR2-DriverKit
CFBundlePackageType|APPL
CFBundleShortVersionString|$version
CFBundleVersion|${version%%-*}
LSMinimumSystemVersion|$oldest
LSApplicationCategoryType|public.app-category.utilities
NSHumanReadableCopyright|Copyright 2026, PSVR2-DriverKit contributors. Boost Software License 1.0
EOF
plutil -insert NSHighResolutionCapable -bool true "$plist"

echo "== The builder's folders"
/usr/bin/python3 -I "$here/tools/package_paths.py" "$app" "$HOME" "$root"

echo "== Signing (ad hoc)"
find "$app" -type f \( -name '*.dylib' -o -perm +111 \) ! -name '*.sh' ! -path "$contents/MacOS/*" -print0 | while IFS= read -r -d '' f; do
	if file -b "$f" | grep -q Mach-O; then codesign --force --sign - "$f" 2> "$work/sign" || { cat "$work/sign" >&2; exit 1; }; fi
done
/usr/bin/python3 -I "$here/tools/package_list.py" "$res" "$version" "$(git -C "$root" rev-parse HEAD)" "$(git -C "$root" log -1 --format=%cI)"
codesign --force --sign - "$app" 2> "$work/sign" || { cat "$work/sign" >&2; exit 1; }
codesign --verify --deep --strict "$app"

echo "== Zip"
ditto -c -k --keepParent "$app" "$zip"
printf '{\n  "version": "%s",\n  "file": "%s",\n  "size": %s,\n  "sha256": "%s"\n}\n' "$version" "$(basename "$zip")" \
	"$(stat -f %z "$zip")" "$(shasum -a 256 "$zip" | cut -d' ' -f1)" > "$out/macos-release.json"
echo "== Done: $app ($(du -sh "$app" | cut -f1 | tr -d ' ')), zip $(du -h "$zip" | cut -f1 | tr -d ' '); needs macOS $oldest or newer"
[ $testing = 0 ] || [ ! -e "$res/DO-NOT-DISTRIBUTE.txt" ] || echo "   for our own Macs only: it has GPL libraries"
