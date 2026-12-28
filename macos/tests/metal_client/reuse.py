#!/usr/bin/env python3
# Copyright 2026, PSVR2-DriverKit contributors (macOS port)
# SPDX-License-Identifier: BSL-1.0
"""Did the app get a picture back while the driver still read it? reuse.py DIR, after speed_app ... reuse (KI-22).

reuse.csv: for each round the display times of the two frames with the picture, when the app got it back, when it sent a newer
frame. frames.csv and gpu.csv: which app frame each of the driver's pictures was drawn from, and the driver's own GPU work.
Exit code: 0 never, 1 it did, 2 the files don't fit together.
"""
import os
import sys

read = lambda name: [line.split(",") for line in open(os.path.join(sys.argv[1], name)) if not line.startswith("#")]
gpu = {int(p[0]): int(p[2]) for p in read("gpu.csv")}
ends = {}
for p in read("frames.csv"):
    if p[0] == "W" and int(p[2]) in gpu:
        ends.setdefault(int(p[5]), []).append(gpu[int(p[2])])
rounds = [tuple(map(int, p)) for p in read("reuse.csv")]
early, read_after, waited, repeats = 0, 0, [], []
for first, second, got, sent in rounds:
    reads = ends.get(first, []) + ends.get(second, [])
    after = sum(e > got for e in reads)
    early += after > 0
    read_after += after
    repeats.append(len(reads))
    waited.append((got - max(reads)) / 1e6 if reads else 0)
if not rounds or min(repeats) < 5:
    print("FAIL: the driver didn't show the picture again and again")
    sys.exit(2)
print("%d rounds, each picture read %d to %d times by the driver: %d handed back while it was still read (%d reads after that); "
      "handed back %.1f to %.1f ms after the last read ended"
      % (len(rounds), min(repeats), max(repeats), early, read_after, min(waited), max(waited)))  # fmt: skip
sys.exit(1 if early else 0)
