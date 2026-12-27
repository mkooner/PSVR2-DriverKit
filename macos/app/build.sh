#!/bin/bash
# Copyright 2026, PSVR2-DriverKit contributors
# SPDX-License-Identifier: BSL-1.0
#
# Builds the driver for this Mac, in the configuration that can show a picture. The first build takes one to a few minutes and
# most of an 8 GB Mac's memory; if another build of this project runs, it waits for it. Nothing is installed.
#
#   macos/app/build.sh [--build-dir FOLDER] [--jobs N] [--clean] [--dry-run]
#
#   --build-dir   where to build (default: build-macos-metal in this project, or $DRIVERKIT_BUILD_DIR)
#   --jobs        how many files to compile at the same time (default: 4)
#   --clean       delete the old build folder first
#   --dry-run     only show the command
#
# What it prints is also kept in ~/Library/Logs/PSVR2-DriverKit/build-<time>.log.
#
# To stop a build, press Ctrl+C, or send SIGTERM to its process group. The next one goes on where it was. SIGKILL would leave
# compilers running for a while.
#
# Exit codes: 0 built, 3 packages are missing, 4 a program that uses the driver still runs, 5 the build failed,
# 6 there is no source to build here (the scripts were copied without it), 64 wrong option.

. "$(dirname "$(/usr/bin/readlink -f "${BASH_SOURCE[0]}")")/common.sh" || exit 1

build=$(default_build_dir)
options=()
dry_run=0
while [ $# -gt 0 ]; do
	case $1 in
	--build-dir | --jobs)
		[ $# -ge 2 ] && [ -n "$2" ] || bad_usage "$1 needs a value"
		if [ "$1" = --build-dir ]; then build=$2; else options+=(--jobs "$2"); fi
		shift
		;;
	--clean) options+=(--clean) ;;
	--dry-run) dry_run=1 ;;
	-h | --help) usage; exit 0 ;;
	*) bad_usage "Unknown option: $1" ;;
	esac
	shift
done
build=$(absolute "$build")
have_source || die 6 "There is no source to build here: $root has only the scripts. Use macos/app/build.sh in a copy of the
whole PSVR2-DriverKit project, then set DRIVERKIT_BUILD_DIR to the folder it built into."

command=("$root/macos/tools/with-build-lock.sh" "$root/macos/build-macos.sh" --build-dir "$build" ${options[@]+"${options[@]}"}
	-- -DBUILD_TESTING=OFF -DXRT_MACOS_METAL_HANDLES=ON)
if [ "$dry_run" = 1 ]; then
	printf '%q ' "${command[@]}"
	echo
	exit 0
fi

/bin/bash "$app_dir/check-packages.sh" || die 3 "Not built: install what is missing first."
if find_run && look_up && [ "$state" = running ]; then
	die 4 "Not built: $(value program) is running with the driver. Stop it first: macos/app/stop.sh"
fi

mkdir -p "$log_dir"
log="$log_dir/build-$(date +%Y%m%d-%H%M%S).log"
echo "Building into $build"
"${command[@]}" 2>&1 | tee "$log"
code=${PIPESTATUS[0]}
[ "$code" = 0 ] || die 5 "The build failed (code $code). The messages are in $log"
echo "Built. Start a program with: macos/app/launch.sh PROGRAM"
