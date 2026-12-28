#!/usr/bin/env python3
# Copyright 2026, PSVR2-DriverKit contributors (macOS port)
# SPDX-License-Identifier: BSL-1.0
"""The table of run-tests.sh --speed: speed_table.py DIR. Middle of the rounds, with the lowest and the highest."""
import glob
import re
import sys

print("ms unless said otherwise; the middle one of the rounds (lowest to highest)")
print("%-28s %-22s %-22s %-22s %-22s %-20s %-20s %s" % (
    "copies, way", "release + end, mean", "release + end, 99 %", "wake to end, mean", "frame to frame, mean", "turns missed, %",
    "no new picture, %", "CPU, % of a core"))  # fmt: skip
for load in (1, 10):
    for way in ("metal", "metal-cpu-wait", "vulkan"):
        rows = []
        for d in sorted(glob.glob("%s/speed-%s-%d-[0-9]" % (sys.argv[1], way, load))):
            v = dict(re.findall(r"(\w+)=([\d./]+)", re.search(r"^\d+ frames after.*", open(d + "/app.log").read(), re.M).group(0)))
            t = re.search(r"(\d+) of (\d+) display turns missed, (\d+) without", open(d + "/turns.log").read())
            missed, turns, old = map(int, t.groups())
            h = v["handover"].split("/")
            rows.append([float(x) for x in (h[0], h[2], v["thread"].split("/")[0], v["frame"].split("/")[0])]
                        + [100 * missed / turns, 100 * old / turns, float(v["cpu"])])  # fmt: skip
        cells = ["%.2f (%.2f to %.2f)" % (sorted(c)[len(c) // 2], min(c), max(c)) for c in zip(*rows)]
        print("%-28s %-22s %-22s %-22s %-22s %-20s %-20s %s" % ("%d, %s x%d" % (load, way, len(rows)), *cells))
