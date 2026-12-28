#!/bin/sh
# Copyright 2026, PSVR2-DriverKit contributors
# SPDX-License-Identifier: BSL-1.0
# Builds headset-mode and runs its tests (they touch no screen).
set -eu
cd "$(dirname "$0")"
mkdir -p build
clang -Wall -Wextra -Werror -fsanitize=address,undefined -o build/test_edid tests/test_edid.c
build/test_edid
clang -Wall -Wextra -Werror -O2 -framework IOKit -framework CoreFoundation -o build/headset-mode main.c
echo "built build/headset-mode"
