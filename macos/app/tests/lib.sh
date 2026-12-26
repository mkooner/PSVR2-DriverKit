# Copyright 2026, PSVR2-DriverKit contributors
# SPDX-License-Identifier: BSL-1.0
#
# Shared by the test-*.sh files (sourced). Every test file gets a folder of its own with a copy of the scripts, a home, a
# Homebrew folder and stand-ins for the build and for ioreg. The user's real settings, logs and headset are never touched.
set -u
tests=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
real_root=$(cd "$tests/../../.." && pwd)
T=$(mktemp -d "${TMPDIR:-/tmp}/driverkit tests.XXXXXX") || exit 1
T=$(cd "$T" && pwd -P)
failed=0 passed=0

repo="$T/the repo" home="$T/home folder" bin="$T/bin" brew="$T/brew" build="$T/the repo/build-macos-metal"
app="$repo/macos/app"
mkdir -p "$app" "$repo/macos/tools" "$home" "$bin" "$brew/opt"
cp "$tests"/../*.sh "$app/" 2>/dev/null
cp "$tests"/../*.pl "$app/" 2>/dev/null
cp "$real_root/macos/tools/port-state.sh" "$repo/macos/tools/"

# Stand-ins: what the real ones are called with goes to $T/build-calls.
cat >"$repo/macos/tools/with-build-lock.sh" <<'EOF'
#!/bin/bash
printf 'lock\n' >>"$CALLS"
exec "$@"
EOF
cat >"$repo/macos/build-macos.sh" <<'EOF'
#!/bin/bash
for a in "$@"; do printf '[%s]\n' "$a" >>"$CALLS"; done
exit "${FAKE_BUILD_CODE:-0}"
EOF
cat >"$bin/ioreg" <<'EOF'
#!/bin/bash
# Recorded answers: samples/<state>/{ports,port,usb}.txt; $IOREG_STATE says which.
[ "$IOREG_STATE" != broken ] || exit 1
echo "$*" >>"$IOREG_ASKED"
case " $* " in
*IOPlatformExpertDevice*) cat "$SAMPLES/mac.txt" ;;
*" IOUSB "*) cat "$SAMPLES/$IOREG_STATE/usb.txt" ;;
*" -n "*) cat "$SAMPLES/$IOREG_STATE/port.txt" ;;
*AppleHPMInterfaceType18*) cat "$SAMPLES/$IOREG_STATE/ports.txt" ;;
esac
EOF
chmod +x "$repo/macos/tools/with-build-lock.sh" "$repo/macos/build-macos.sh" "$bin/ioreg"

packages="ceres-solver cmake eigen glslang hidapi jpeg-turbo libusb molten-vk ninja pkgconf sdl2-compat vulkan-headers vulkan-loader vulkan-tools"
have_packages() { mkdir -p "$brew/bin"; printf '#!/bin/sh\necho "$@" >>"%s/brew-was-run"\n' "$T" >"$brew/bin/brew"; chmod +x "$brew/bin/brew"; for p in $packages; do mkdir -p "$brew/opt/$p"; done; }
have_build() {
	mkdir -p "$build"
	: >"$build/runtime.dylib"
	printf '{ "runtime": { "library_path": "%s" } }\n' "$build/runtime.dylib" >"$build/openxr_monado-dev.json"
	echo "XRT_MACOS_METAL_HANDLES:BOOL=ON" >"$build/CMakeCache.txt"
}
fake_app() { mkdir -p "$(dirname "$1")"; cc -o "$1" "$tests/fake-app.c" || exit 1; }

# run <script> [arguments]: its output in $out, its exit code in $rc. A clean environment, nothing of the user's.
IOREG_STATE=absent
extra_env=()
run() {
	local s=$1
	shift
	rc=0
	out=$(cd / && env -i HOME="$home" PATH="$bin:/usr/bin:/bin:/usr/sbin:/sbin" TMPDIR="$T" HOMEBREW_PREFIX="$brew" CALLS="$T/build-calls" \
		SAMPLES="$tests/samples" IOREG_STATE="$IOREG_STATE" IOREG_ASKED="$T/ioreg-asked" FAKE_OUT="$T/fake-out" \
		${extra_env[@]+"${extra_env[@]}"} /bin/bash "$app/$s" "$@" 2>&1) || rc=$?
}

ok() { passed=$((passed + 1)); }
bad() { failed=$((failed + 1)); printf 'FAIL %s: %s\n' "$(basename "$0")" "$1"; printf '%s\n' "${2:-}" | sed 's/^/     | /'; }
is_code() { if [ "$rc" = "$1" ]; then ok; else bad "$2: exit code $rc, wanted $1" "$out"; fi; }
says() { case "$out" in *"$1"*) ok ;; *) bad "$2: doesn't say \"$1\"" "$out" ;; esac; }
says_not() { case "$out" in *"$1"*) bad "$2: says \"$1\"" "$out" ;; *) ok ;; esac; }
file_has() { if grep -qxF -- "$2" "$1" 2>/dev/null; then ok; else bad "$3: no line \"$2\"" "$(cat "$1" 2>&1)"; fi; }
check() { local what=$1; shift; if "$@"; then ok; else bad "$what"; fi; }

started=()
finish() {
	local p
	for p in ${started[@]+"${started[@]}"}; do kill -9 "$p" 2>/dev/null; done
	for p in $(cat "$home/Library/Application Support/PSVR2-DriverKit"/run-*/pid 2>/dev/null); do
		case $(ps -o command= -p "$p" 2>/dev/null) in *"$T"*) kill -9 "$p" ;; esac
	done
	rm -rf "$T"
}
trap finish EXIT
done_testing() { echo "$(basename "$0"): $passed passed, $failed failed"; [ "$failed" = 0 ]; exit; }
