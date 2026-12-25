# Copyright 2026, Mehrab Kooner
# SPDX-License-Identifier: BSL-1.0
"""Runs the kit's analysis scripts on this PC with made-up recordings, and checks that they find what was put in: a head
turning back and forth, 1000 poses and 90 frames a second, frames drawn exactly 20 ms after their pose's moment.

check_analysis.py <analysis folder> <scratch folder>    one line each: "ok ..." or "FAILED ..."
"""
import math
import os
import re
import subprocess
import sys

folder, tmp = sys.argv[1:3]
SECONDS, HZ = 12, 90
START = 5_000_000_000_000  # ns: beyond 32 bits, as the clock is


def quat(t):
    """Turning left and right around the vertical axis, up to 100 deg/s."""
    a = 0.6 * math.sin(t * 2.9) / 2
    return 0.0, math.sin(a), 0.0, math.cos(a)


def mat(q):
    x, y, z, w = q
    return ((1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)), (2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)),
            (2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)))


def put(name, lines):
    path = os.path.join(tmp, name)
    with open(path, "w", encoding="utf-8", newline="\r\n") as f:  # as a Windows program writes it
        f.write("\n".join(lines) + "\n")
    return path


def csv(*v):
    return ",".join(f"{x:.9f}" if isinstance(x, float) else str(x) for x in v)


poses = put("a-poses.csv", ["submit_ns,qx,qy,qz,qw,px,py,pz,get_pose_us,valid"] + [
    csv(START + i * 1_000_000, *quat(i / 1000), 0.0, 1.5, 0.0, 3.0, 1) for i in range(SECONDS * 1000)])
base, period = START / 1e9, 1 / HZ
rows = []
for i in range(SECONDS * HZ):
    t = i * period
    m = mat(quat(t + 0.020))
    rows.append(csv(i, base + t, base + t, 0, 0, 0, 5.0, 1, *(v for r, p in zip(m, (0.0, 1.5, 0.0)) for v in (*r, p))))
frames = put("a-frames.csv", ["frame,t_s,mono_s,dropped,mispresented,reproj_flags,app_gpu_ms,pose_valid," + ",".join(f"m{r}{c}" for r in range(3) for c in range(4))] + rows)
probe = put("a-probe.csv", ["mono_ns,pred_s,valid,qx,qy,qz,qw"] + [csv(START + i * 4_000_000, 0.011, 1, *quat(i * 0.004 + 0.011)) for i in range(SECONDS * 240)])
poselog = put("a-vrposelog.csv", ["t_s,pred_s," + ",".join(f"{k}_{c}" for k in "NP" for c in ("valid", "qx", "qy", "qz", "qw", "px", "py", "pz"))] + [
    csv(i * period, 0.03, 1, *quat(i * period), 0.0, 1.5, 0.0, 1, *quat(i * period + 0.03), 0.0, 1.5, 0.0) for i in range(SECONDS * HZ)])
# The game's frame timing layer: every frame one refresh after the last, and SteamVR direct mode's frame log in step with it.
ns, step = START, round(1e9 / HZ)
xr, log = ["kind,t0,t1,a,b,n"], []
for i in range(SECONDS * HZ):
    t, shown = ns + i * step, ns + i * step + 3 * step
    q = quat(i * period)
    log.append(csv("U", t, shown, 0.0, 1.5, 0.0, *q))
    xr += [csv("W", t + 1000, t + 2000, t + 2000, step, i), csv("L", t + 3000, i, t + 2000), csv("V", t + 5000, t + 2000, 0, 0, 0, 0, 0, 0, 0, 0.0, 1.5, 0.0, *q), csv("E", t + 5000, t + 2000, t + 2000, i)]
    log += [csv("L", t + 6000, 0, shown, shown, 1), csv("P", t + 7000, i), csv("F", 0, shown, shown, 0, i, 0, 0, 1, 0, 0, 0)]
xrframes, dmframes = put("a-xr.csv", xr), put("a-dm.csv", log)

for script, args, want in (
    ("steamvr_timeline.py", [poses, frames], r"\u00b0"),
    ("steamvr_frame_shift.py", [poses, frames], r"20\.\d"),
    ("steamvr_probe.py", [poses, probe], r"11\.\d"),
    ("sync_check.py", [dmframes, xrframes, "--skip", "1"], r"in sync 100\.0%"),
    ("xr_frame_log.py", [xrframes], r"1 refresh 100\.0%"),
    ("jitter/logjitter.py", [poselog], r"missed \(> 1\.5 frames\) 0; prediction median 30\.0 ms"),
):
    p = subprocess.run([sys.executable, "-I", "-X", "utf8", os.path.join(folder, *script.split("/")), *args], capture_output=True)
    out = p.stdout.decode("utf-8", "replace")
    if p.returncode == 0 and re.search(want, out):
        print(f"ok {script}: finds {want!a}")
    else:
        print(f"FAILED {script} (exit {p.returncode}): {(out + p.stderr.decode('utf-8', 'replace'))[-700:]!a}")
