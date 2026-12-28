#!/usr/bin/env python3
# Copyright 2026, PSVR2-DriverKit contributors (macOS port)
# SPDX-License-Identifier: BSL-1.0
"""Did the driver ever draw from a picture the app's GPU work wasn't done with? handover.py DIR, after metal_picture slow.

app.csv: for each app frame its display time, the image used for each eye, begin and end of its GPU work. frames.csv: when the
driver began each of its pictures, and from which app frame (its display time). gpu.csv: the driver's own GPU work.
Early: the driver began a picture before the GPU was done with the app frame in it. Reused: the app's GPU work on a later frame
began in the same image while the driver's GPU still read it.
Exit code: 0 nothing early, 1 something was, 2 the files don't fit together. Reused doesn't change it: a matter of shared code.
"""
import os
import sys

read = lambda name: [line.split(",") for line in open(os.path.join(sys.argv[1], name)) if not line.startswith("#")]
app = [tuple(map(int, p)) for p in read("app.csv")]
drawn = [(int(p[2]), int(p[1]), int(p[5])) for p in read("frames.csv") if p[0] == "W" and int(p[4]) > 0]
gpu = {int(p[0]): (int(p[1]), int(p[2])) for p in read("gpu.csv")}

times = {a[0]: i for i, a in enumerate(app)}
if not drawn or any(d[2] not in times for d in drawn):
    print("FAIL: the driver's log doesn't fit the app's")
    sys.exit(2)
later = {}  # frame and eye: when the app's GPU work next begins in the same image
for eye in (0, 1):
    seen = {}
    for i in range(len(app) - 1, -1, -1):
        later[i, eye] = seen.get(app[i][1 + eye])
        seen[app[i][1 + eye]] = app[i][3]
early, reused, margin, gap, shown = 0, 0, [], [], set()
for frame_id, began, at in drawn:
    i = times[at]
    shown.add(i)
    margin.append(began - app[i][4])
    early += margin[-1] < 0
    ends = [later[i, eye] for eye in (0, 1) if later[i, eye] is not None]
    if frame_id in gpu and ends:
        gap.append(min(ends) - gpu[frame_id][1])
        reused += gap[-1] < 0
print("%d pictures by the driver from %d of the app's %d frames: %d begun before the app's GPU work was done (closest %.2f ms after), "
      "%d of %d still being read when the app drew in them again (closest %.2f ms before)"
      % (len(drawn), len(shown), len(app), early, min(margin) / 1e6, reused, len(gap), min(gap) / 1e6))  # fmt: skip
sys.exit(1 if early else 0)
