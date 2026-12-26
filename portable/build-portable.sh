#!/usr/bin/env bash
# Copyright 2026, Mehrab Kooner
# SPDX-License-Identifier: BSL-1.0
#
# Builds the Linux download that needs no compiling: the driver, monado-service, the DriverKit app, the models and every library
# they need that a desktop doesn't have. Meant for a fresh ubuntu:22.04 container (.github/workflows/nightly.yml), so that it runs
# on every distribution from then on:
#
#   docker run --rm -v "$PWD:/src" -v "<empty folder>:/work" -w /src ubuntu:22.04 portable/build-portable.sh 0.6-test
#
#   -> /work/out/PSVR2-DriverKit-<version>-Linux-Portable-x64.tar.gz
#
# In it are the same folders as Compile Driver makes (build/, kit/), so the app and the scripts need not know the difference.
# Compile Driver (build-driver.sh) doesn't use anything in this folder. Not in it: Sony's controller models and Mercury's two models,
# which we may not pass on (start.sh gets them on the user's PC, as Compile Driver does), and recolor.
set -euo pipefail

VERSION="${1:?usage: build-portable.sh <version>}"
[[ "$VERSION" =~ ^[0-9]+(\.[0-9]+){1,2}(-[0-9A-Za-z.]+)?$ ]] || { echo "a version such as 0.6 or 0.6-nightly.20261226, not '$VERSION'" >&2; exit 2; }
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/.." && pwd)"
WORK="${WORK:-/work}"
NAME="PSVR2-DriverKit-$VERSION-Linux-Portable-x64"
PKG="$WORK/package/$NAME"
BUILD="$WORK/build"
TRIPLET=x64-linux-portable
LIBS="$WORK/libs/$TRIPLET"
OPENVR=v2.15.6 # the version of monado/src/external/openvr_includes
OPENVR_SHA=cb68c5788b0ddab32c0402e58820956a489ef6cb99ecf2e1fa997533ead54475
# Only their headers, newer than Ubuntu 22.04's, for flat games in SteamVR's theater: PipeWire 1.2.7 and Linux 6.1.
PIPEWIRE=1.2.7
PIPEWIRE_COMMIT=cc7439187f61dd73b81ca69f5dbccbb52ce970b2
DMA_BUF_SHA=f9e4cff5ae3a9e5d9b0db9a22cb98720d4d9d656544e0088d80c17a436c5b8f2
[ ! -e "$PKG" ] || { echo "$PKG is there already" >&2; exit 1; }
mkdir -p "$WORK/out" "$WORK/vcpkg-cache"

step() { echo; echo "== $*"; }
fetch() { # <url> <sha256> <file>
	curl -fsSL --retry 5 --retry-all-errors -o "$3" "$1"
	echo "$2  $3" | sha256sum -c --quiet
}

step "Packages"
export DEBIAN_FRONTEND=noninteractive
apt-get update -q
apt-get install -qy --no-install-recommends build-essential gcc-12 g++-12 git cmake ninja-build python3 pkg-config patchelf curl ca-certificates \
	zip unzip tar xz-utils nasm autoconf autoconf-archive automake libtool bison flex \
	libudev-dev libdbus-1-dev libx11-dev libx11-xcb-dev libxcb-randr0-dev libxcb-dri3-dev libxcb-damage0-dev \
	libxrandr-dev libxext-dev libwayland-dev wayland-protocols libdrm-dev libgl-dev libglx-dev libopengl-dev libegl-dev libgles-dev libxkbcommon-dev >"$WORK/apt.log" 2>&1 ||
	{ tail -20 "$WORK/apt.log"; exit 1; }
export CC=gcc-12 CXX=g++-12
git config --global --add safe.directory "$ROOT"
COMMIT="$(git -C "$ROOT" rev-parse HEAD)"
DATE="$(git -C "$ROOT" log -1 --format=%cI)"
command -v cargo >/dev/null || {
	curl --proto '=https' --tlsv1.2 -fsSL --retry 5 https://sh.rustup.rs | sh -s -- -qy --profile minimal
	. "${CARGO_HOME:-$HOME/.cargo}/env"
}

step "Libraries"
BASELINE="$(python3 -c 'import json, sys; print(json.load(open(sys.argv[1]))["builtin-baseline"])' "$ROOT/monado/vcpkg.json")" # as on Windows
if [ ! -x "$WORK/vcpkg/vcpkg" ]; then
	git init -q "$WORK/vcpkg"
	git -C "$WORK/vcpkg" fetch -q --depth 1 https://github.com/microsoft/vcpkg.git "$BASELINE"
	git -C "$WORK/vcpkg" checkout -q FETCH_HEAD
	"$WORK/vcpkg/bootstrap-vcpkg.sh" -disableMetrics >"$WORK/bootstrap.log" 2>&1 || { tail -20 "$WORK/bootstrap.log"; exit 1; }
fi
export VCPKG_BINARY_SOURCES="clear;files,$WORK/vcpkg-cache,readwrite"
"$WORK/vcpkg/vcpkg" install --vcpkg-root="$WORK/vcpkg" --x-manifest-root="$HERE" --x-install-root="$WORK/libs" --overlay-triplets="$HERE/triplets" \
	--triplet="$TRIPLET" --host-triplet="$TRIPLET" --clean-after-build
# ONNX Runtime: Microsoft's package, the one install-recolor.sh names.
eval "$(grep -E '^ORT_(VERSION|URL|SHA)=' "$ROOT/install-recolor.sh")"
mkdir -p "$WORK/ort" "$WORK/openvr"
fetch "$ORT_URL" "$ORT_SHA" "$WORK/ort.tgz"
tar -xzf "$WORK/ort.tgz" -C "$WORK/ort" --strip-components=1
fetch "https://raw.githubusercontent.com/ValveSoftware/openvr/$OPENVR/bin/linux64/libopenvr_api.so" "$OPENVR_SHA" "$WORK/openvr/libopenvr_api.so"
H="$WORK/headers"
git init -q "$WORK/pipewire"
git -C "$WORK/pipewire" fetch -q --depth 1 https://github.com/PipeWire/pipewire.git "$PIPEWIRE_COMMIT"
git -C "$WORK/pipewire" checkout -q FETCH_HEAD
mkdir -p "$H/include/linux" "$H/pkgconfig"
cp -r "$WORK/pipewire/spa/include/spa" "$H/include/"
(cd "$WORK/pipewire/src" && find pipewire -name '*.h' -exec cp --parents -t "$H/include" {} +)
IFS=. read -r major minor micro <<<"$PIPEWIRE"
sed -e "s/@PIPEWIRE_VERSION_MAJOR@/$major/g; s/@PIPEWIRE_VERSION_MINOR@/$minor/g; s/@PIPEWIRE_VERSION_MICRO@/$micro/g" \
	-e 's/@PIPEWIRE_API_VERSION@/"0.3"/' "$WORK/pipewire/src/pipewire/version.h.in" >"$H/include/pipewire/version.h"
fetch https://raw.githubusercontent.com/torvalds/linux/v6.1/include/uapi/linux/dma-buf.h "$DMA_BUF_SHA" "$H/include/linux/dma-buf.h"
printf 'Name: libpipewire-0.3\nDescription: its headers\nVersion: %s\nCflags: -I%s/include\n' "$PIPEWIRE" "$H" >"$H/pkgconfig/libpipewire-0.3.pc"
export PKG_CONFIG_PATH="$H/pkgconfig"

step "Driver"
# The options are build-driver.sh's.
export PATH="$LIBS/tools/glslang:$PATH"
export CFLAGS="-ffile-prefix-map=$ROOT/= -ffile-prefix-map=$WORK/=" CXXFLAGS="-ffile-prefix-map=$ROOT/= -ffile-prefix-map=$WORK/="
cmake -S "$ROOT/monado" -B "$BUILD" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo \
	-DCMAKE_C_FLAGS_RELWITHDEBINFO="-O2 -DNDEBUG" -DCMAKE_CXX_FLAGS_RELWITHDEBINFO="-O2 -DNDEBUG" \
	-DCMAKE_TOOLCHAIN_FILE="$WORK/vcpkg/scripts/buildsystems/vcpkg.cmake" -DVCPKG_MANIFEST_MODE=OFF -DVCPKG_INSTALLED_DIR="$WORK/libs" \
	-DVCPKG_TARGET_TRIPLET="$TRIPLET" -DVCPKG_HOST_TRIPLET="$TRIPLET" -DVCPKG_OVERLAY_TRIPLETS="$HERE/triplets" \
	-DONNXRuntime_ROOT_DIR="$WORK/ort" -DBUILD_TESTING=OFF \
	-DXRT_FEATURE_STEAMVR_PLUGIN=ON -DXRT_FEATURE_SERVICE=ON -DXRT_FEATURE_OPENXR=ON \
	-DXRT_BUILD_DRIVER_PSVR2=ON -DXRT_BUILD_DRIVER_PSSENSE=ON -DXRT_BUILD_DRIVER_SIMULATED=ON -DXRT_BUILD_DRIVER_HANDTRACKING=ON \
	-DXRT_HAVE_GST=OFF -DXRT_HAVE_SDL2=OFF -DXRT_OPENCV_HIGHGUI=OFF -DXRT_FEATURE_DEBUG_GUI=OFF -DXRT_FEATURE_SLAM=OFF \
	-DXRT_FEATURE_RENDERDOC=OFF -DXRT_HAVE_BLUETOOTH=OFF -DXRT_HAVE_HIDAPI=OFF -DXRT_HAVE_REALSENSE=OFF -DXRT_BUILD_DRIVER_EUROC=OFF \
	-DXRT_FEATURE_RECOLOR_CAMERA=OFF -DXRT_HAVE_SYSTEM_CJSON=OFF -DXRT_HAVE_OPENCV=ON -DXRT_HAVE_ONNXRUNTIME=ON \
	-DGIT_DESC="DriverKit-${COMMIT:0:9}" -DOVRN_BUNDLE_LIBS=OFF
for on in XRT_BUILD_DRIVER_HANDTRACKING XRT_HAVE_WAYLAND_DIRECT XRT_HAVE_XRANDR XRT_HAVE_OPENGL XRT_HAVE_EGL; do
	grep -q "^$on:BOOL=ON" "$BUILD/CMakeCache.txt" || { echo "$on is off: a library is missing" >&2; exit 1; }
done
ninja -C "$BUILD"

step "App"
APP_FLAGS="--remap-path-prefix=$ROOT=/build"$'\x1f'"--remap-path-prefix=${CARGO_HOME:-$HOME/.cargo}=/cargo"
(cd "$ROOT/launcher-gui" && env -u CFLAGS -u CXXFLAGS CARGO_ENCODED_RUSTFLAGS="$APP_FLAGS" CARGO_TARGET_DIR="$WORK/cargo" cargo build --release --locked)

step "Package"
T=src/xrt/targets
mkdir -p "$PKG/build/lib" "$PKG/build/$T" "$PKG/kit/tools" "$PKG/kit/analysis" "$PKG/share/icons" "$PKG/models"
cp -r "$BUILD/steamvr-monado-psvr2" "$BUILD/proton-vr-setup" "$PKG/build/"
for f in service/monado-service ctl/monado-ctl openxr/libopenxr_monado.so steamvr_hand_view/psvr2-hand-view steamvr_hand_view/psvr2-xr-models \
	steamvr_hand_view/psvr2-eye-calibration; do
	install -D -m 755 "$BUILD/$T/$f" "$PKG/build/$T/$f"
done
mkdir -p "$PKG/build/$T/libmonado"
cp -a "$BUILD/$T"/libmonado/libmonado.so* "$PKG/build/$T/libmonado/"
sed -E 's#("(library_path|MND_libmonado_path)": *")[^"]*/build/#\1@FOLDER@/build/#' "$BUILD/openxr_monado-dev.json" >"$PKG/build/openxr_monado-dev.json.in"
grep -q '"@FOLDER@/build/src/xrt/targets/openxr/libopenxr_monado.so"' "$PKG/build/openxr_monado-dev.json.in"

# strip before patchelf: a file that patchelf changed may not survive it. The search paths are this container's; the two programs
# that need one get theirs below.
find "$PKG/build" -type f | while IFS= read -r f; do
	if head -c4 "$f" | grep -q $'^\x7fELF'; then
		strip --strip-unneeded "$f"
		patchelf --remove-rpath "$f"
	fi
done

PLUGIN="$PKG/build/steamvr-monado-psvr2/bin/linux64"
for to in "$PKG/build/lib" "$PLUGIN"; do
	cp -L "$LIBS/lib/libusb-1.0.so.0" "$to/"
	cp -L "$WORK/ort/lib/libonnxruntime.so.1" "$to/"
done
# RPATH, not RUNPATH: it also counts for the libraries that are opened later.
patchelf --force-rpath --set-rpath '$ORIGIN/../../../../lib' "$PKG/build/$T/service/monado-service"
patchelf --force-rpath --set-rpath '$ORIGIN' "$PLUGIN/driver_monado_psvr2.so"

for f in launch-steamvr.sh launch-openxr.sh summarize.sh build-driver.sh install-deps.sh install-recolor.sh README.md ROOM.md; do cp "$ROOT/$f" "$PKG/kit/"; done
install -D -m 644 "$ROOT/udev/70-xrhardware.rules" "$PKG/kit/udev/70-xrhardware.rules"
for f in steamvr_frame_shift.py steamvr_probe.py steamvr_timeline.py; do cp "$ROOT/analysis/$f" "$PKG/kit/analysis/"; done
for f in openvr_paths.py stop-steamvr.sh cpusample.py gesture_prompts.py; do cp "$ROOT/tools/$f" "$PKG/kit/tools/"; done
mkdir -p "$PKG/kit/tools/xr_layer"
gcc-12 -O2 -s -fPIC -shared -o "$PKG/kit/tools/xr_layer/libxr_layer.so" "$ROOT/tools/xr_layer/xr_layer.c" -I"$ROOT/monado/src/external/openxr_includes" -lpthread
for t in vrlaunch vrprobe vrframetiming vrposelog vrhandlog vrposeprobe vrdisplaydump; do
	g++-12 -O2 -s -o "$PKG/kit/tools/$t" "$ROOT/tools/$t.cpp" -I"$ROOT/monado/src/external/openvr_includes" -L"$WORK/openvr" -lopenvr_api \
		-Wl,--disable-new-dtags,-rpath,'$ORIGIN' -lpthread
done
install -m 755 "$WORK/openvr/libopenvr_api.so" "$PKG/kit/tools/"
install -m 755 "$WORK/cargo/release/PSVR2-DriverKit" "$PKG/kit/PSVR2-DriverKit"
strip "$PKG/kit/PSVR2-DriverKit"

cp -r "$ROOT/models/mediapipe" "$ROOT/models/umetrack" "$PKG/models/"
cp "$ROOT"/launcher-gui/assets/icon/[0-9]*.png "$PKG/share/icons/"
cp "$ROOT/appimage/PSVR2-DriverKit.desktop" "$PKG/share/"
install -m 755 "$HERE/start.sh" "$PKG/PSVR2-DriverKit"
printf 'DRIVERKIT_VERSION="%s"\nSOURCE_COMMIT="%s"\nSOURCE_DATE="%s"\n' "$VERSION" "$COMMIT" "$DATE" >"$PKG/version.env"

step "Licences"
python3 -I "$HERE/licenses.py" "$ROOT" "$PKG" "$LIBS/share" "$WORK/ort" "$VERSION" "${CARGO_HOME:-$HOME/.cargo}" "$WORK/pipewire/COPYING"

step "Checks"
# What our programs may take from the system: what every desktop with a graphics driver has, and Steam's own runtime too.
# libwayland-client stays the system's: the graphics driver uses the same one, and may need a newer one than ours would be.
MAY='^(linux-vdso|ld-linux-x86-64|libc|libm|libdl|libpthread|librt|libstdc\+\+|libgcc_s|libudev|libdbus-1|libdrm|libvulkan|libGLX|libOpenGL|libGL|libEGL|libz|libX11|libX11-xcb|libxcb|libxcb-randr|libwayland-client)\.so'
bad=0
while IFS= read -r f; do
	head -c4 "$f" | grep -q $'^\x7fELF' || continue
	for need in $(readelf -dW "$f" | sed -nE 's/.*\(NEEDED\).*\[(.*)\]/\1/p'); do
		[[ "$need" =~ $MAY ]] || [ -n "$(find "$(dirname "$f")" "$PKG/build/lib" -maxdepth 1 -name "$need" 2>/dev/null)" ] ||
			{ echo "${f#"$PKG"/} needs $need, which isn't in the package" >&2; bad=1; }
	done
	if readelf -dW "$f" | grep -E 'R(UN)?PATH' | grep -vE '\[\$ORIGIN[^:]*\]'; then echo "${f#"$PKG"/} looks for libraries outside the package" >&2; bad=1; fi
	glibc="$(objdump -T "$f" 2>/dev/null | grep -oE 'GLIBC_[0-9.]+' | sort -Vu | tail -1)"
	[ "$(printf '%s\nGLIBC_2.35\n' "${glibc:-GLIBC_2.0}" | sort -V | tail -1)" = GLIBC_2.35 ] || { echo "${f#"$PKG"/} needs $glibc" >&2; bad=1; }
done < <(find "$PKG" -type f)
if grep -rlaE "$ROOT/(monado|launcher-gui)|$WORK/(build|libs|vcpkg)/" "$PKG" --include='*' | grep -v '/licenses/'; then echo "   (above: files that name the folders they were built in)"; fi
# Opened when it's needed, never linked: a function that isn't looked up by name would stop SteamVR's compositor.
if nm -D --undefined-only "$PLUGIN/libVkLayer_psvr2_display_mode_order.so" | grep -E ' (pw|dbus|xcb)_'; then
	echo "the SteamVR layer calls these without looking them up" >&2
	bad=1
fi
[ "$bad" = 0 ]

step "Pack"
OUT="$WORK/out/$NAME.tar.gz"
tar -C "$WORK/package" --owner=0 --group=0 --numeric-owner --sort=name -czf "$OUT" "$NAME"
echo "$OUT: $(du -h "$OUT" | cut -f1), unpacked $(du -sh "$PKG" | cut -f1)"
