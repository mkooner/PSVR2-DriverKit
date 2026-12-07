#!/usr/bin/env python3
# Copyright 2026, Mehrab Kooner
# SPDX-License-Identifier: BSL-1.0
"""
Report for sched_sampler.py: per process and per thread (grouped by thread name), CPU (% of one core), time runnable
but waiting for a CPU (ms per second), forced / voluntary switches and migrations per second, over a time window.

  python3 sched_report.py sched.csv [--from S] [--to S] [--proc vrserver] [--top 25]
"""
import sys, collections

def main():
    fn = sys.argv[1]
    a = sys.argv[2:]
    opt = lambda k, d: type(d)(a[a.index(k) + 1]) if k in a else d
    t_from, t_to, proc_f, top = opt('--from', -1.0), opt('--to', 1e18), opt('--proc', ''), opt('--top', 25)
    rows = collections.defaultdict(list)  # (proc, tid) -> [(t, name, cpu, delay, invol, vol, migr, nice)]
    cores = collections.defaultdict(list)
    t0 = None
    for line in open(fn):
        f = line.rstrip('\n').split(',')
        if f[0] == 't':
            continue
        t = float(f[0])
        t0 = t if t0 is None else t0
        rel = t - t0
        if not (t_from <= rel <= t_to):
            continue
        if f[1] == 'T':
            rows[(f[3], f[4])].append((t, f[5], float(f[6]), float(f[7]), int(f[10]), int(f[9]), int(f[11]), int(f[12])))
        else:
            cores[f[4]].append((t, float(f[6])))
    per_proc = collections.defaultdict(lambda: collections.defaultdict(lambda: [0.0, 0.0, 0, 0, 0, 0, set()]))
    span = {}
    for (p, tid), v in rows.items():
        if proc_f and proc_f not in p:
            continue
        if len(v) < 2:
            continue
        dt = v[-1][0] - v[0][0]
        span[p] = max(span.get(p, 0), dt)
        g = per_proc[p][v[-1][1]]
        g[0] += v[-1][2] - v[0][2]
        g[1] += v[-1][3] - v[0][3]
        g[2] += v[-1][4] - v[0][4]
        g[3] += v[-1][5] - v[0][5]
        g[4] += v[-1][6] - v[0][6]
        g[5] = v[-1][7]
        g[6].add(tid)
    for p, groups in sorted(per_proc.items(), key=lambda kv: -sum(g[0] for g in kv[1].values())):
        s = span[p] or 1
        tot = sum(g[0] for g in groups.values())
        print(f'== {p}: {100 * tot / s:.0f}% of one core over {s:.0f} s, waiting for a CPU {1000 * sum(g[1] for g in groups.values()) / s:.1f} ms/s')
        print(f'   {"thread":24s} {"thr":>3s} {"cpu%":>6s} {"wait ms/s":>9s} {"forced/s":>8s} {"vol/s":>7s} {"migr/s":>6s} nice')
        for name, g in sorted(groups.items(), key=lambda kv: -kv[1][0])[:top]:
            print(f'   {name[:24]:24s} {len(g[6]):3d} {100 * g[0] / s:6.1f} {1000 * g[1] / s:9.2f} {g[2] / s:8.1f} {g[3] / s:7.1f} {g[4] / s:6.1f} {g[5]:4d}')
    if cores:
        busy = []
        for c, v in cores.items():
            if len(v) > 1:
                busy.append(100 * (v[-1][1] - v[0][1]) / max(1e-9, v[-1][0] - v[0][0]))
        print(f'cores: {len(busy)}, mean busy {sum(busy) / len(busy):.0f}%, busiest {max(busy):.0f}%')

if __name__ == '__main__':
    main()
