#!/bin/bash
# check-packages.sh and build.sh
. "$(dirname "$0")/lib.sh"

run check-packages.sh; is_code 1 "no Homebrew"; says "Homebrew is not installed" "no Homebrew"
have_packages
run check-packages.sh; is_code 0 "all there"
rmdir "$brew/opt/ninja" "$brew/opt/molten-vk"
run check-packages.sh; is_code 1 "two missing"; says "$brew/bin/brew install molten-vk ninja" "exact command"
run build.sh; is_code 3 "build with packages missing"; says "install molten-vk ninja" "build names them"
check "nothing was built" [ ! -e "$T/build-calls" ]
have_packages
run build.sh --dry-run; is_code 0 "dry run"; says "XRT_MACOS_METAL_HANDLES=ON" "dry run"
check "a dry run builds nothing" [ ! -e "$T/build-calls" ]
run build.sh --jobs 2; is_code 0 "build"
file_has "$T/build-calls" lock "through the build lock"
file_has "$T/build-calls" "[$build]" "the build folder, with its space"
file_has "$T/build-calls" "[-DXRT_MACOS_METAL_HANDLES=ON]" "the configuration that can show a picture"
file_has "$T/build-calls" "[2]" "jobs"
rm "$T/build-calls"
run build.sh --build-dir "other build"; file_has "$T/build-calls" "[/other build]" "a relative folder is made absolute"
extra_env=(FAKE_BUILD_CODE=7)
run build.sh; is_code 5 "a failed build"; says "failed" "a failed build"
extra_env=()
run build.sh --nonsense; is_code 64 "unknown option"
for s in "$app"/*.sh; do
	[ -x "$s" ] || continue; s=$(basename "$s") # the others are only read by these
	run "$s" --help; is_code 0 "$s --help"; says "Exit codes" "$s --help"
done
check "brew was never run" [ ! -e "$T/brew-was-run" ]
check "no logs outside the test home" [ -d "$home/Library/Logs/PSVR2-DriverKit" ]
done_testing
