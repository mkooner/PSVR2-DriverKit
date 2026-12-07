#!/usr/bin/env python3
# Copyright 2026, Mehrab Kooner
# SPDX-License-Identifier: BSL-1.0
"""
Per-thread CPU and scheduling sampler for a VR session, no root needed: every second, for every thread of the
processes whose name matches (default: vrserver, vrcompositor, the game), the CPU time, the time runnable but waiting
for a CPU (/proc/<pid>/task/<tid>/schedstat run_delay), forced and voluntary switches, migrations, nice and the
current core; plus each core's busy time. Waits for the processes to appear; never starts anything.

  python3 sched_sampler.py out.csv [--match vrserver,vrcompositor,wwhd] [--seconds 600]

Analyse with sched_report.py.
"""
import os, sys, time

def read(path):
    try:
        with open(path) as f:
            return f.read()
    except OSError:
        return None

def main():
    out = sys.argv[1]
    match = ['vrserver', 'vrcompositor', 'wwhd']
    seconds = 600.0
    a = sys.argv[2:]
    for i, x in enumerate(a):
        if x == '--match':
            match = a[i + 1].split(',')
        if x == '--seconds':
            seconds = float(a[i + 1])
    hz = os.sysconf('SC_CLK_TCK')
    f = open(out, 'w')
    f.write('t,kind,pid,proc,tid,thread,cpu_s,delay_s,slices,vol,invol,migr,nice,core\n')
    start = None
    while True:
        now = time.monotonic()
        pids = []
        for p in os.listdir('/proc'):
            if not p.isdigit():
                continue
            comm = (read(f'/proc/{p}/comm') or '').strip()
            if any(m in comm for m in match):
                pids.append((p, comm))
        if pids and start is None:
            start = now
            print(f'sampling {", ".join(c for _, c in pids)}', flush=True)
        if start is not None:
            if now - start > seconds:
                break
            for p, comm in pids:
                try:
                    tids = os.listdir(f'/proc/{p}/task')
                except OSError:
                    continue
                for t in tids:
                    base = f'/proc/{p}/task/{t}'
                    st = read(base + '/stat')
                    ss = read(base + '/schedstat')
                    sc = read(base + '/sched')
                    if not st or not ss:
                        continue
                    name = st[st.index('(') + 1:st.rindex(')')].replace(',', ' ')
                    fl = st[st.rindex(')') + 2:].split()
                    cpu = (int(fl[11]) + int(fl[12])) / hz
                    nice = int(fl[16])
                    core = int(fl[36])
                    run, delay, slices = ss.split()[:3]
                    vol = invol = migr = 0
                    for line in (sc or '').splitlines():
                        if line.startswith('nr_voluntary_switches'):
                            vol = int(line.split(':')[1])
                        elif line.startswith('nr_involuntary_switches'):
                            invol = int(line.split(':')[1])
                        elif line.startswith('se.nr_migrations'):
                            migr = int(line.split(':')[1])
                    f.write(f'{now:.3f},T,{p},{comm},{t},{name},{int(run) / 1e9:.6f},{int(delay) / 1e9:.6f},{slices},'
                            f'{vol},{invol},{migr},{nice},{core}\n')
            for line in (read('/proc/stat') or '').splitlines():
                if line.startswith('cpu') and line[3:4].isdigit():
                    v = line.split()
                    busy = sum(int(x) for x in v[1:8]) - int(v[4]) - int(v[5])
                    f.write(f'{now:.3f},C,,,{v[0][3:]},,{busy / hz:.3f},,,,,,,\n')
            f.flush()
        time.sleep(1.0 - (time.monotonic() - now) % 1.0)
    f.close()

if __name__ == '__main__':
    main()
