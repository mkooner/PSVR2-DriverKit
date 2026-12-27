#!/usr/bin/env python3
# Copyright 2026, PSVR2-DriverKit contributors
# SPDX-License-Identifier: BSL-1.0
"""Speed of the off-screen compositor: speed.py HZ frames.csv gpu.csv. Leaves out the first 3 seconds."""
import sys

hz, frames, gpu = float(sys.argv[1]), sys.argv[2], sys.argv[3]
begin, wanted, app = [], [], []
for line in open(frames):
    p = line.split(",")
    if p[0] == "W":
        begin.append(int(p[1]))
        wanted.append(int(p[3]))
        app.append((int(p[4]), int(p[5])))
last = max(i for i, a in enumerate(app) if a[0] > 0)  # the app's own last picture; after it the app is closing
keep = [i for i, t in enumerate(begin) if t > begin[0] + 3e9 and i <= last]
begin, wanted, app = [begin[i] for i in keep], [wanted[i] for i in keep], [app[i] for i in keep]
period = 1e9 / hz
skipped = sum(max(0, round((b - a) / period) - 1) for a, b in zip(wanted, wanted[1:]))
old = sum(b[0] == 0 or a[1] == b[1] for a, b in zip(app, app[1:]))
rows = [tuple(map(int, line.split(","))) for line in open(gpu)]
ms = sorted((e - s) / 1e6 for _, s, e in rows if begin[0] < s < begin[-1])
at = lambda q: ms[min(len(ms) - 1, int(q * len(ms)))]
seconds = (begin[-1] - begin[0]) / 1e9
print("%6.2f Hz wanted: %6.2f drawn a second, %d of %d display turns missed, %d without a new picture from the app; lens correction on the GPU: middle %.2f ms, "
      "99 %% under %.2f ms, longest %.2f ms, of %.2f ms there are"
      % (hz, (len(begin) - 1) / seconds, skipped, skipped + len(begin), old, at(0.5), at(0.99), ms[-1], period / 1e6))  # fmt: skip
# Late app pictures are only reported: KI-20, a matter of timing between app and compositor in shared code.
sys.exit(1 if skipped > 0.01 * len(begin) else 0)
