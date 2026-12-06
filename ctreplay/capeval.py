import sys, csv, math
# capeval.py ref.fixes test.fixes t0 device [on off]
ref, test, t0, dev = sys.argv[1], sys.argv[2], int(sys.argv[3]), int(sys.argv[4])
on = float(sys.argv[5]) if len(sys.argv) > 5 else 1.5
off = float(sys.argv[6]) if len(sys.argv) > 6 else 1.5
def load(p):
    d = {}
    for r in csv.DictReader(open(p)):
        if int(r['device']) != dev: continue
        t = int(r['t_ns'])
        if t not in d: d[t] = (float(r['x']), float(r['y']), float(r['z']))
    return d
R, T = load(ref), load(test)
def capped(t):
    x = (t - t0) / 1e9 - 3.0
    return x >= 0 and math.fmod(x, on + off) < on
rc = [t for t in R if capped(t)]
tc = [t for t in T if capped(t)]
errs = sorted(1000 * math.dist(T[t], R[t]) for t in tc if t in R)
extra = [t for t in tc if t not in R]
def pct(a, q): return a[min(len(a) - 1, int(q * len(a)))] if a else float('nan')
print(f"capped windows: reference {len(rc)} frames with a fix, test {len(tc)} ({100*len(tc)/max(1,len(rc)):.0f}%); "
      f"position vs reference median {pct(errs,.5):.1f} mm, p95 {pct(errs,.95):.1f}, max {errs[-1] if errs else float('nan'):.1f} mm "
      f"({len(errs)} shared, {len(extra)} not in the reference)")
