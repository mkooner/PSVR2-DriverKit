#!/usr/bin/env python3
# Copyright 2026, Mehrab Kooner
# SPDX-License-Identifier: BSL-1.0
"""Summarise a hand tracking diagnostics capture (PSVR2_HT_DIAG=1, t_hand_diag.h) per hand.

Usage: ht_diag_summary.py hand-diag-....csv [more.csv ...]

Numbers (per hand):
  found        share of Mercury frames with the hand found; losses and how long it stayed lost (recovery)
  jitter       wrist / index tip deviation from a centred 9-result average, only where the hand is still (the
               average moves less than 5 cm/s): shake, not movement
  jumps        wrist steps > 3 cm between consecutive results < 100 ms apart; turns > 15 deg
  length       spread of the wrist-to-index-knuckle distance, a rigid segment (bone-length consistency; the
               wrist-to-tip distance changes as the finger curls)
  age          result age when published (ms); frame processing time (ms)
  gate/older   results the filter's 11 ms gate swallowed; results older than the stored one
  rejects      MediaPipe views rejected as not on the track's hand
  capture      transfers dropped (worker busy); USB arrival jitter against the headset's exposure stamps
  drawn pose   twitches in what SteamVR draws (SHOWN records): kinks/reversals, with what happened within 50 ms
               (the last 12 listed with their times; a request file ends at the moment it was touched, t = 0)
"""
import csv
import math
import statistics
import sys


def pct(v, p):
    if not v:
        return float("nan")
    v = sorted(v)
    return v[min(len(v) - 1, int(p / 100.0 * (len(v) - 1) + 0.5))]


def load(path):
    rows = []
    with open(path) as f:
        lines = [l for l in f if not l.startswith("#")]
    for r in csv.DictReader(lines):
        try:
            for k in ("t_ms", "frame_ms", "aux", "ax", "ay", "az", "bx", "by", "bz", "cx", "cy", "cz", "qx", "qy", "qz", "qw",
                      "f0", "f1", "f2", "f3"):
                r[k] = float(r[k])
            r["hand"] = int(r["hand"])
            r["flags"] = int(r["flags"])
        except (ValueError, KeyError):
            continue
        rows.append(r)
    return rows


def dist(a, b):
    return math.sqrt(sum((x - y) ** 2 for x, y in zip(a, b)))


def turn(q1, q2):
    d = abs(sum(x * y for x, y in zip(q1, q2)))
    return 2 * math.degrees(math.acos(min(1.0, d)))


def shown(rows, h, frames):
    """Twitches in what SteamVR draws (SHOWN, ~90/s): a detour A->B->C longer than A->C by > 3 mm (wrist or index
    tip) or > 4 deg (wrist turn), i.e. a kink or reversal, not smooth motion. Each is checked against the camera frames
    within 50 ms: a skipped frame (Mercury result gap > 25 ms) or a change in the number of cameras with marks."""
    sh = [r for r in rows if r["kind"] == "shown" and r["hand"] == h and not (r["flags"] & 4)]
    if len(sh) < 3:
        return
    found = [r for r in frames if r["flags"] & 1]
    res = sorted({r["frame_ms"] for r in rows if r["kind"] == "result" and r["hand"] == h and not (r["flags"] & 6)})
    tw = []
    for a, b, c in zip(sh, sh[1:], sh[2:]):
        if not (0 < c["t_ms"] - a["t_ms"] < 40):
            continue
        det = []
        for k in ("a", "b"):
            pa, pb, pc = [(r[k + "x"], r[k + "y"], r[k + "z"]) for r in (a, b, c)]
            d = dist(pa, pb) + dist(pb, pc) - dist(pa, pc)
            if d > 0.003:
                det.append(f"{'wrist' if k == 'a' else 'tip'} {1000 * d:.1f} mm")
        qa, qb, qc = [(r["qx"], r["qy"], r["qz"], r["qw"]) for r in (a, b, c)]
        dr = turn(qa, qb) + turn(qb, qc) - turn(qa, qc)
        if dr > 4:
            det.append(f"turn {dr:.1f} deg")
        if det:
            t = b["t_ms"]
            near = [f for f in found if abs(f["t_ms"] - t) < 50]
            views = {f["flags"] >> 1 for f in near}
            gaps = [y - x for x, y in zip(res, res[1:]) if t - 60 < y < t + 10 and y - x > 25]
            why = []
            if gaps:
                why.append(f"skipped frame ({max(gaps):.0f} ms gap)")
            if len(views) > 1:
                why.append("camera count changed")
            tw.append((t, det, why))
    secs = (sh[-1]["t_ms"] - sh[0]["t_ms"]) / 1000.0
    n_skip = sum(1 for t in tw if any("skipped" in w for w in t[2]))
    n_view = sum(1 for t in tw if any("camera" in w for w in t[2]))
    print(f"    drawn pose ({len(sh)} samples, {len(sh) / secs if secs else 0:.0f}/s): twitches {len(tw)} "
          f"({60 * len(tw) / secs if secs else 0:.0f}/min); near a skipped frame {n_skip}, near a camera-count change {n_view}")
    for t, det, why in tw[-12:]:
        print(f"      t={t / 1000:8.3f} s  {', '.join(det)}  {'; '.join(why) if why else '(neither)'}")


def summarise(path):
    rows = load(path)
    print(f"== {path}: {len(rows)} records")
    caps = [r for r in rows if r["kind"] == "capture"]
    if caps:
        dropped = sum(1 for r in caps if not (r["flags"] & 1))
        # Arrival minus exposure (unwrapped 32-bit us stamps), relative to its median: USB / host delivery jitter.
        offs, base, prev, wrap = [], None, None, 0
        for r in caps:
            us = r["aux"] / 1000.0
            if prev is not None and us + wrap * 2**32 < prev - 2**31:
                wrap += 1
            us_full = us + wrap * 2**32
            prev = us_full
            if base is None:
                base = (r["frame_ms"] * 1000.0, us_full)
            offs.append((r["frame_ms"] * 1000.0 - base[0]) - (us_full - base[1]))
        med = statistics.median(offs)
        dev = [abs(o - med) / 1000.0 for o in offs]
        gaps = [(b["frame_ms"] - a["frame_ms"]) for a, b in zip(caps, caps[1:])]
        print(f"  capture: {len(caps)} transfers, {dropped} dropped (worker busy); arrival interval median "
              f"{pct(gaps, 50):.2f} p95 {pct(gaps, 95):.2f} ms; arrival vs exposure jitter p50 {pct(dev, 50):.2f} "
              f"p95 {pct(dev, 95):.2f} max {max(dev):.2f} ms")
    for h, name in ((0, "left"), (1, "right")):
        fr = [r for r in rows if r["kind"] == "frame" and r["hand"] == h]
        # Held hands and ignored older results (flags 4 / 2) carry no new pose.
        rs = [r for r in rows if r["kind"] == "result" and r["hand"] == h and not (r["flags"] & 6)]
        older = sum(1 for r in rows if r["kind"] == "result" and r["hand"] == h and (r["flags"] & 2))
        held = sum(1 for r in rows if r["kind"] == "result" and r["hand"] == h and (r["flags"] & 4))
        ev = [r for r in rows if r["kind"] == "event" and r["hand"] == h]
        if not fr and not rs:
            continue
        print(f"  {name}:")
        if fr:
            found = [bool(r["flags"] & 1) for r in fr]
            runs, cur = [], 0
            losses = 0
            for i, f in enumerate(found):
                if not f:
                    cur += 1
                else:
                    if cur and i - cur > 0:
                        runs.append(cur)
                        losses += 1
                    cur = 0
            frame_dt = statistics.median([b["frame_ms"] - a["frame_ms"] for a, b in zip(fr, fr[1:])] or [16.7])
            rec = [n * frame_dt for n in runs]
            proc = [r["f3"] for r in fr]
            reproj = [r["f2"] for r in fr if r["f2"] >= 0]
            both = sum(1 for r in fr if (r["flags"] & 1) and (r["flags"] & 6) == 6)
            nfound = max(1, sum(found))
            print(f"    found {100.0 * sum(found) / len(found):.1f}% of {len(found)} frames; {losses} losses, "
                  f"recovery median {pct(rec, 50):.0f} max {max(rec) if rec else 0:.0f} ms; both cameras "
                  f"{100.0 * both / nfound:.0f}% of found")
            print(f"    frame time median {pct(proc, 50):.2f} p95 {pct(proc, 95):.2f} max {max(proc):.2f} ms; "
                  f"reprojection median {pct(reproj, 50):.2f} p95 {pct(reproj, 95):.2f}")
            lens = [dist((r["ax"], r["ay"], r["az"]), (r["cx"], r["cy"], r["cz"])) for r in fr if r["flags"] & 1]
            if len(lens) > 2:
                print(f"    wrist-to-index-knuckle (rigid) length, raw fit: median {1000 * statistics.median(lens):.1f} mm, "
                      f"spread (p95-p5) {1000 * (pct(lens, 95) - pct(lens, 5)):.1f} mm")
        if rs:
            ages = [r["f0"] for r in rs]
            gated = sum(1 for r in rs if r["flags"] & 1)
            wr = [(r["ax"], r["ay"], r["az"]) for r in rs]
            tp = [(r["bx"], r["by"], r["bz"]) for r in rs]
            jumps = turns = 0
            for a, b in zip(rs, rs[1:]):
                if 0 < b["frame_ms"] - a["frame_ms"] < 100:
                    if dist((a["ax"], a["ay"], a["az"]), (b["ax"], b["ay"], b["az"])) > 0.03:
                        jumps += 1
                    if turn((a["qx"], a["qy"], a["qz"], a["qw"]), (b["qx"], b["qy"], b["qz"], b["qw"])) > 15:
                        turns += 1
            jw, jt = [], []
            k = 4
            for i in range(k, len(rs) - k):
                span = rs[i + k]["frame_ms"] - rs[i - k]["frame_ms"]
                if span <= 0 or span > 300:
                    continue
                mw = [sum(p[c] for p in wr[i - k:i + k + 1]) / (2 * k + 1) for c in range(3)]
                mt = [sum(p[c] for p in tp[i - k:i + k + 1]) / (2 * k + 1) for c in range(3)]
                speed = dist(wr[i + k], wr[i - k]) / (span / 1000.0)
                if speed < 0.05:
                    jw.append(dist(wr[i], mw))
                    jt.append(dist(tp[i], mt))
            secs = (rs[-1]["frame_ms"] - rs[0]["frame_ms"]) / 1000.0 if len(rs) > 1 else 0
            print(f"    results {len(rs)} ({len(rs) / secs if secs > 0 else 0:.1f}/s), held starts {held}; age median "
                  f"{pct(ages, 50):.1f} p95 {pct(ages, 95):.1f} max {max(ages):.1f} ms")
            print(f"    gate swallowed {gated} ({100.0 * gated / len(rs):.1f}%), older than stored {older}")
            print(f"    still: {len(jw)} results; jitter wrist rms {1000 * math.sqrt(statistics.fmean([x * x for x in jw])) if jw else float('nan'):.2f} mm, "
                  f"index tip rms {1000 * math.sqrt(statistics.fmean([x * x for x in jt])) if jt else float('nan'):.2f} mm")
            print(f"    jumps > 3 cm: {jumps}, turns > 15 deg: {turns} (per minute {60 * jumps / secs if secs else 0:.1f} / "
                  f"{60 * turns / secs if secs else 0:.1f})")
        rej = sum(1 for r in ev if r["code"] == "1")
        print(f"    MediaPipe views rejected (not on the track's hand): {rej}")
        shown(rows, h, fr)


if __name__ == "__main__":
    if len(sys.argv) < 2:
        print(__doc__)
        sys.exit(1)
    for p in sys.argv[1:]:
        summarise(p)
