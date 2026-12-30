#!/usr/bin/env bash
# Copyright 2026, Mehrab Kooner
# SPDX-License-Identifier: BSL-1.0
#
# Builds the AppImage: the DriverKit app (it carries build-driver.sh, so it can compile and install
# the driver, Monado and a local DriverKit by itself) with AppRun, which starts the player's locally compiled DriverKit
# once there is one (see AppRun).
#
#   appimage/build-appimage.sh [VERSION]   -> dist/PSVR2-DriverKit-x86_64-vVERSION.AppImage
#
# Without a version: dist/PSVR2-DriverKit-x86_64.AppImage. The release and nightly recipes pass their version, so
# the file carries it the way the Linux portable, Windows and Mac files do.
#
# The app is linked with zig against an old glibc (GLIBC below), so it starts on distributions older than the one it is
# built on, and the paths of the PC it is built on are kept out of it. Both are checked before packing.
#
# Needs: cargo, zig, objdump (binutils). appimagetool is downloaded once into appimage/.tools (official release, github.com/AppImage/appimagetool).
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/.." && pwd)"
TOOLS="$HERE/.tools"
OUT="$ROOT/dist"
APPDIR="$(mktemp -d)/PSVR2-DriverKit.AppDir"
trap 'rm -rf "$(dirname "$APPDIR")"' EXIT
GLIBC=2.31
version=${1:-}
name="PSVR2-DriverKit-x86_64.AppImage"
[ -z "$version" ] || name="PSVR2-DriverKit-x86_64-v$version.AppImage"

for tool in cargo zig objdump; do
	command -v "$tool" >/dev/null || { echo "$tool is missing" >&2; exit 1; }
done

echo "== Building DriverKit"
TARGET="$ROOT/launcher-gui/target/appimage"
LINKER="$(dirname "$APPDIR")/zig-cc"
cat >"$LINKER" <<EOF
#!/usr/bin/env bash
# zig has its own names for these
args=()
for a in "\$@"; do
	case "\$a" in
	-m64 | --target=* | -Wl,--no-undefined-version) ;;
	*) args+=("\$a") ;;
	esac
done
exec zig cc -target x86_64-linux-gnu.$GLIBC "\${args[@]}"
EOF
chmod +x "$LINKER"
# The last matching prefix wins
US=$'\x1f'
FLAGS="-Clinker=$LINKER${US}-Clinker-flavor=gcc${US}--remap-path-prefix=$HOME=/home/user${US}--remap-path-prefix=$ROOT=/build"
FLAGS+="${US}--remap-path-prefix=${CARGO_HOME:-$HOME/.cargo}=/cargo"
(cd "$ROOT/launcher-gui" && CARGO_ENCODED_RUSTFLAGS="$FLAGS" CARGO_TARGET_DIR="$TARGET" cargo build --release --locked)
BIN="$TARGET/release/PSVR2-DriverKit"

echo "== Checking"
NEEDS="$(objdump -T "$BIN" | grep -oE 'GLIBC_[0-9.]+' | sed 's/GLIBC_//' | sort -Vu | tail -1)"
if [ -z "$NEEDS" ] || [ "$(printf '%s\n' "$NEEDS" "$GLIBC" | sort -V | tail -1)" != "$GLIBC" ]; then
	echo "The app needs glibc ${NEEDS:-(unknown)}, not $GLIBC or older" >&2
	exit 1
fi
for path in "$HOME" "$ROOT"; do
	if grep -aqF "$path/" "$BIN"; then
		echo "The app contains paths of this PC ($path/)" >&2
		exit 1
	fi
done
echo "   glibc $NEEDS or newer, no paths of this PC"

echo "== Assembling the AppDir"
mkdir -p "$APPDIR/usr/bin" "$APPDIR/usr/share/applications"
install -m 755 "$BIN" "$APPDIR/usr/bin/PSVR2-DriverKit"
install -m 755 "$HERE/AppRun" "$APPDIR/AppRun"
install -m 644 "$HERE/PSVR2-DriverKit.desktop" "$APPDIR/PSVR2-DriverKit.desktop"
install -m 644 "$HERE/PSVR2-DriverKit.desktop" "$APPDIR/usr/share/applications/PSVR2-DriverKit.desktop"
install -m 644 "$ROOT/launcher-gui/assets/icon/256.png" "$APPDIR/psvr2-driverkit.png"
for n in 16 22 24 32 48 64 128 256 512; do
	install -D -m 644 "$ROOT/launcher-gui/assets/icon/$n.png" "$APPDIR/usr/share/icons/hicolor/${n}x$n/apps/psvr2-driverkit.png"
done
# The device pictures inside the app are other people's.
mkdir -p "$APPDIR/usr/share/licenses/psvr2-driverkit"
install -m 644 "$ROOT"/launcher-gui/assets/*.png.license "$APPDIR/usr/share/licenses/psvr2-driverkit/"

TOOL="$TOOLS/appimagetool-x86_64.AppImage"
if [ ! -x "$TOOL" ]; then
	echo "== Downloading appimagetool"
	mkdir -p "$TOOLS"
	curl -fL -o "$TOOL.part" "https://github.com/AppImage/appimagetool/releases/download/continuous/appimagetool-x86_64.AppImage"
	chmod +x "$TOOL.part" && mv "$TOOL.part" "$TOOL"
fi

echo "== Packing"
mkdir -p "$OUT"
# APPIMAGE_EXTRACT_AND_RUN: appimagetool runs without FUSE
ARCH=x86_64 APPIMAGE_EXTRACT_AND_RUN=1 "$TOOL" --no-appstream "$APPDIR" "$OUT/$name"
echo "== $OUT/$name"
