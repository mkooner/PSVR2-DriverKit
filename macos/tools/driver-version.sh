#!/bin/bash
# Copyright 2026, PSVR2-DriverKit contributors
# SPDX-License-Identifier: BSL-1.0
#
# The driver's version for macos/build-macos.sh and macos/package-app.sh: the last commit that changed monado/, and "-dirty"
# if there are changes since. "unknown-version" without git.
set -euo pipefail
root=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
version=$(git -C "$root" log -1 --abbrev=12 --format=%h -- monado 2>/dev/null) || true
[ -n "$version" ] || { echo unknown-version; exit 0; } # a copy without git's history: it builds all the same
[ -z "$(git -C "$root" status --porcelain -- monado)" ] || version="$version-dirty"
echo "$version"
