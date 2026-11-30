#!/usr/bin/env bash
# Copyright 2026, Mehrab Kooner
# SPDX-License-Identifier: BSL-1.0
# Build finger_score from the trial tree's detector.
set -e
cd "$(dirname "$0")"
g++ -std=c++20 -O2 -Wall -I"${MONADO_SRC:-$PWD/../../trial}/src/xrt/state_trackers/steamvr_psvr2" finger_score.cpp -o "${1:-finger_score}"
