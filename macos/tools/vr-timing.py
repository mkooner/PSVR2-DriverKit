#!/usr/bin/env python3
# Copyright 2026, PSVR2-DriverKit contributors
# SPDX-License-Identifier: BSL-1.0
"""Calculates the display timings in docs/macos-port/audit/vr-modes-on-macos.md, with VESA CVT 1.2 reduced blanking version 2.
Reads and changes nothing on the Mac. Ends with 1 if a timing breaks a limit."""
import math

RATE = 89.91
PORT = 600.0  # MHz, MaxTotalPixelRate of the MacBook Neo
TWO_LANES = 2 * 8.1 * 8 / 10  # Gbit/s, DisplayPort HBR3 without its 8b/10b coding
bad = False
for w, h in ((3200, 1632), (2000, 1020)):
    line_us = (1e6 / RATE - 460) / h  # the blanking has to last at least 460 us
    v_blank = max(int(460 / line_us) + 1, 1 + 8 + 6)
    h_front, h_sync, h_back = 8, 32, 40  # fixed by the formula
    v_front, v_sync, v_back = v_blank - 14, 8, 6
    h_total, v_total = w + h_front + h_sync + h_back, h + v_blank
    exact = math.floor(RATE * h_total * v_total / 1000) / 1000  # MHz, down to 0.001 as the formula says
    clock = round(exact, 2)  # an EDID detailed timing counts in 10 kHz
    rate = clock * 1e6 / h_total / v_total
    gbit = clock * 24 / 1000
    # The 18-byte descriptor: clock 16 bit, sizes and blankings 12 bit, h front and sync 10 bit, v front and sync 6 bit.
    fits = (clock * 100 < 1 << 16 and max(w, h, h_total - w, v_blank) < 1 << 12 and max(h_front, h_sync) < 1 << 10
            and max(v_front, v_sync) < 1 << 6)  # fmt: skip
    print("%dx%d  h: %d %d %d %d = %d  v: %d %d %d %d = %d  formula %.3f MHz, in the EDID %.2f MHz = %.4f Hz"
          % (w, h, w, h_front, h_sync, h_back, h_total, h, v_front, v_sync, v_back, v_total, exact, clock, rate))  # fmt: skip
    print("    %.1f %% of the port's %.0f MHz; %.2f Gbit/s at 24 bit, %.1f %% of two HBR3 lanes (%.2f); fits the EDID descriptor: %s"
          % (100 * clock / PORT, PORT, gbit, 100 * gbit / TWO_LANES, TWO_LANES, "yes" if fits else "NO"))  # fmt: skip
    bad |= not fits or clock >= PORT or gbit >= TWO_LANES or abs(rate - RATE) > 0.01
for name, mhz in (("4000x2040 at 89.91 Hz", 890.11), ("4000x2040 at 60 Hz", 594.0)):
    print("for comparison, %s: %.2f MHz, %.2f Gbit/s" % (name, mhz, mhz * 24 / 1000))
raise SystemExit(1 if bad else 0)
