#!/bin/sh
# Copyright 2026, PSVR2-DriverKit contributors
# SPDX-License-Identifier: BSL-1.0
# Builds sense_check. Pair both Sense controllers with the Mac, then: build/sense_check [seconds]
set -eu
cd "$(dirname "$0")"
X=../../../monado/src/xrt
mkdir -p build
clang -std=gnu11 -O2 -g -Wall -Wextra -Werror -isystem /opt/homebrew/include/hidapi -isystem $X/include -isystem $X/auxiliary -isystem $X/drivers/pssense \
	-o build/sense_check sense_check.c -L/opt/homebrew/lib -lhidapi
echo "built build/sense_check"
