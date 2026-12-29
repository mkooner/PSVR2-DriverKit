#!/usr/bin/env python3
# Copyright 2026, PSVR2-DriverKit contributors
# SPDX-License-Identifier: BSL-1.0
"""The cases of the fake-headset tests (WP-15). Start it through run-tests.sh, which builds what it needs. SIMULATED."""

import argparse
import bisect
import collections
import concurrent.futures
import json
import math
import os
import re
import shutil
import signal
import subprocess
import sys
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(os.path.dirname(HERE)))
BUILD = os.path.join(HERE, "build")
LOGS = os.path.join(BUILD, "logs")
DRIVER = os.path.join(ROOT, "monado/src/xrt/drivers/psvr2")

# ---------------------------------------------------------------------------------------------------------------------
# Everything the driver may send, as recorded: (bmRequestType, bRequest, wValue, report, subcommand, payload). The table in
# docs/macos-port/reports/WP-15.md explains each. Anything else fails every case, and report 0x80 never may be added.

ALLOWED_REQUESTS = [
    (0xC2, 0x01, 0x81, 0x81, 1, ""),  # firmware and serial number
    (0xC2, 0x01, 0x8F, 0x8F, 1, ""),  # lens calibration
    (0x42, 0x09, 0x12, 0x12, 1, "1f"),  # brightness, the full 31
    (0x42, 0x09, 0x00, 0x14, 1, "55000000f40100000100802400000000"),  # LED detector, as Sony's driver
    (0x42, 0x09, 0x00, 0x09, 1, "fe000000fe000000b4204020803cb4040a20020200000000"),  # the same
    (0x42, 0x09, 0x0B, 0x0B, 1, "010000000a000000"),  # cameras on, mode 0xa
    # WP-30: the room's mode, the bottom pair at full size (0x10). The same request as mode 0xa above -- the
    # setting the Linux and Windows drivers already send for passthrough (rule 5: no new request, no GET scan).
    (0x42, 0x09, 0x0B, 0x0B, 1, "0100000010000000"),  # cameras on, mode 0x10
    (0x42, 0x09, 0x0B, 0x0B, 1, "0100000000000000"),  # cameras off
    (0x42, 0x09, 0x0C, 0x0C, 2, ""),  # eye tracking off
    (0x42, 0x09, 0x00, 0x0A, 4, "01000000" + "00" * 28),  # RelocPre pictures on
    (0x42, 0x09, 0x00, 0x0A, 1, r"[0-9a-f]{8}00000000ffffffff" + "00" * 20),  # its answer: not relocalised
]
ALLOWED_STREAMS = {  # endpoint: (length, libusb type)
    0x83: (1024, 2), 0x85: (32768, 2), 0x87: (1040640, 2), 0x88: (1024, 3), 0x89: (36944, 2), 0x8A: (821120, 2),
    0x8B: (32768, 2),
}  # fmt: skip
# On USB 2 (WP-22) only the head positions are read, one record at a time, and nothing is switched on.
USB2_STREAMS = {0x83: (512, 2)}
USB2_REPORTS = (0x81, 0x8F, 0x12, 0x0C, 0x0B)
INTERFACES = [7, 3, 5, 6, 8, 9, 10]  # in the order the driver takes them; 7 has alternate setting 1 while running

# Every place in the driver's source that talks to the headset over a control or a waiting interrupt transfer.
ALLOWED_SOURCE = {
    "get_psvr2_control(hmd, 0x81, 0x1": 1,
    "get_psvr2_control(hmd, 0x8f, 1": 2,
    "send_psvr2_control(hmd, PSVR2_REPORT_ID_SET_GAZE_STREAM, PSVR2_GAZE_STREAM_SUBCMD_DISABLE": 1,
    "send_psvr2_control(hmd, PSVR2_REPORT_ID_SET_GAZE_STREAM, subcmd": 1,
    "send_psvr2_control(hmd, PSVR2_REPORT_ID_SET_CAMERA_MODE, 0x1": 1,
    "send_psvr2_control(hmd, PSVR2_REPORT_ID_SET_BRIGHTNESS, 1": 1,
    "send_psvr2_control_value(hmd, 0x14, 1": 1,
    "send_psvr2_control_value(hmd, 0x09, 1": 1,
    "send_psvr2_control_value(hmd, PSVR2_REPORT_ID_SET_RELOC_PRE, PSVR2_RELOC_SUBCMD_OUTPUT": 1,
    "send_psvr2_control_value(hmd, PSVR2_REPORT_ID_SET_RELOC_PRE, PSVR2_RELOC_SUBCMD_RESULT": 1,
    "libusb_control_transfer(hmd->dev, LIBUSB_REQUEST_TYPE_VENDOR | LIBUSB_RECIPIENT_ENDPOINT | 0x80": 1,
    "libusb_control_transfer(hmd->dev, LIBUSB_REQUEST_TYPE_VENDOR | LIBUSB_RECIPIENT_ENDPOINT, 0x9": 2,
}


LOCK = threading.Lock()


class Failed(Exception):
    pass


def need(ok, text):
    if not ok:
        raise Failed(text)


def fields(text):
    return dict(f.split("=", 1) for f in text.split() if "=" in f)


class Recording:
    """What the fake headset wrote down."""

    def __init__(self, path):
        self.calls = []  # (ns, thread, kind, details)
        self.truth = []  # (ns, position, orientation)
        with open(path) as f:
            for line in f:
                ns, thread, kind, *rest = line.rstrip("\n").split("\t")
                text = rest[0] if rest else ""
                if kind == "truth":
                    n = text.split()
                    v = [float(x) for x in n[1:]]
                    self.truth.append((int(n[0]), v[:3], v[3:]))
                else:
                    self.calls.append((int(ns), thread, kind, text))

    def of(self, kind):
        return [fields(c[3]) for c in self.calls if c[2] == kind]

    def end(self):
        need(self.calls and self.calls[-1][2] == "end", "the process didn't end by itself: no last line in the recording")
        return {k: int(v) for k, v in fields(self.calls[-1][3]).items()}

    def check_requests(self, usb2=False):
        """Nothing was sent but what is on the list."""
        for ns, thread, kind, text in self.calls:
            f = fields(text)
            if kind == "control":
                got = [int(f[k], 16) for k in ("type", "request", "value", "report")] + [int(f["sub"])]
                need(got[3] != 0x80 and got[2] != 0x80, "REPORT 0x80 WAS REQUESTED: " + text)
                ok = any(got == list(a[:5]) and re.fullmatch(a[5], f["data"]) for a in ALLOWED_REQUESTS)
                need(ok and f["index"] == "0000", "a request that is not on the list: " + text)
                need(not usb2 or got[3] in USB2_REPORTS and f["data"] != "010000000a000000", "not to be sent on USB 2: " + text)
            elif kind == "submit":
                want = (USB2_STREAMS if usb2 else ALLOWED_STREAMS).get(int(f["ep"], 16))
                need(want == (int(f["length"]), int(f["type"])), "a stream that is not on the list: " + text)
            elif kind == "alt setting":
                no, alt = int(f["interface"]), int(f["alt"])
                need(no in INTERFACES and (alt == 0 or (no == 7 and alt == 1 and not usb2)), "not on the list: " + text)
            elif kind in ("string descriptor", "auto detach", "wrong"):
                raise Failed("%s: %s" % (kind, text))


def rotate(q, v):
    x, y, z, w = q
    tx, ty, tz = 2 * (y * v[2] - z * v[1]), 2 * (z * v[0] - x * v[2]), 2 * (x * v[1] - y * v[0])
    return [v[0] + w * tx + y * tz - z * ty, v[1] + w * ty + z * tx - x * tz, v[2] + w * tz + x * ty - y * tx]


def angle_between(a, b):
    return math.degrees(2 * math.acos(min(1.0, abs(sum(x * y for x, y in zip(a, b))))))


class Views:
    """What the app was given by xrLocateViews."""

    HEAD_IN_IMU = [0.000247, -0.000273, 0.104826]  # psvr2.c's T_imu_head: the eyes are this far from what is tracked

    def __init__(self, path):
        self.all = []
        if os.path.exists(path):
            with open(path) as f:
                for line in f:
                    v = line.split()
                    if len(v) == 17:
                        n = [float(x) for x in v[3:]]
                        mid = [(a + b) / 2 for a, b in zip(n[0:3], n[7:10])]
                        self.all.append((int(v[0]), int(v[1]), int(v[2]), mid, n[3:7]))

    def valid(self):
        return [v for v in self.all if v[2] & 3 == 3]

    def sane(self):
        for v in self.valid():
            need(all(math.isfinite(x) and abs(x) < 100 for x in v[3] + v[4]), "a view with broken numbers: %r" % (v,))
            need(abs(sum(x * x for x in v[4]) - 1) < 0.01, "a view whose rotation isn't one: %r" % (v,))

    def compare(self, truth, begin=0.0, end=1e9, position=True):
        """Largest errors against the true motion between begin and end (s after the first), at the best fitting delay."""
        times = [t[0] for t in truth]
        t0 = times[0]
        rest = None

        def at(ns):
            i = bisect.bisect(times, ns)
            if i == 0 or i == len(times) or times[i] - times[i - 1] > 40e6:
                return None
            (a, pa, qa), (b, pb, qb) = truth[i - 1], truth[i]
            f = (ns - a) / (b - a)
            s = 1 if sum(x * y for x, y in zip(qa, qb)) >= 0 else -1
            q = [x + (s * y - x) * f for x, y in zip(qa, qb)]
            n = math.sqrt(sum(x * x for x in q))
            return [x + (y - x) * f for x, y in zip(pa, pb)], [x / n for x in q]

        views = [v for v in self.valid() if begin <= (v[0] - t0) / 1e9 <= end]
        need(len(views) > 30, "only %d views to compare with the fake head" % len(views))
        rest = [a - b for a, b in zip(self.valid()[0][3], self.HEAD_IN_IMU)] if position else None
        best = None
        for delay in range(-60, 121, 5):  # how far ahead of the moment it asked the app's frame is shown
            worst_q = worst_p = total = 0.0
            n = 0
            for ns, _, _, p, q in views:
                want = at(ns + delay * 1000000)
                if want is None:
                    continue
                n += 1
                worst_q = max(worst_q, angle_between(q, want[1]))
                total += angle_between(q, want[1])
                if position:
                    eye = [a + b + c for a, b, c in zip(want[0], rotate(want[1], self.HEAD_IN_IMU), rest)]
                    worst_p = max(worst_p, math.dist(eye, p))
                    total += 100 * math.dist(eye, p)
            if n > 30 and (best is None or total / n < best[0]):
                best = (total / n, delay, worst_q, worst_p, n)
        need(best is not None, "no view matches the fake head in time")
        return best[1:]

    def turns(self):
        """The most the app's view was turned: left, up, tilted to the left (degrees), and moved right (m)."""
        yaw = pitch = roll = 0.0
        right = 0.0
        x0 = self.valid()[0][3][0]
        for _, _, _, p, q in self.valid():
            x, y, z, w = q
            yaw = max(yaw, math.degrees(2 * math.atan2(y, w)) if abs(y) > max(abs(x), abs(z)) else 0)
            pitch = max(pitch, math.degrees(2 * math.atan2(x, w)) if abs(x) > max(abs(y), abs(z)) else 0)
            roll = max(roll, math.degrees(2 * math.atan2(z, w)) if abs(z) > max(abs(x), abs(y)) else 0)
            right = max(right, p[0] - x0 if abs(w) > 0.99999 else 0)
        return yaw, pitch, roll, right


def follows(run, end=1e9):
    """The view turns as the fake headset turns: same way, same amount, close in time."""
    left, up, tilt, right = run.views.turns()
    delay, deg, metres, n = run.views.compare(run.usb.truth, end=end)
    said = "%d views: turned %.1f left, %.1f up, %.1f tilted, moved %.2f m right; at most %.2f deg and %.1f mm off, %d ms ahead" % (
        n, left, up, tilt, right, deg, metres * 1000, delay)  # fmt: skip
    need(abs(left - 40) < 2 and abs(up - 20) < 2 and abs(tilt - 15) < 2 and abs(right - 0.2) < 0.02, said)
    need(deg < 2.5 and metres < 0.015 and 0 <= delay <= 60, said)
    return said


def multiply(a, b):
    x, y, z, w = a
    X, Y, Z, W = b
    return [w * X + x * W + y * Z - z * Y, w * Y - x * Z + y * W + z * X, w * Z + x * Y - y * X + z * W, w * W - x * X - y * Y - z * Z]


class Hands:
    """Where the app was told the controllers are (fake_app.c), and where fake_sense.h had them."""

    # The grip pose in the axes of the driver's LED model, as the driver gives it (pssense_get_tracked_pose), mirrored but for its
    # sensors' places. The same whether the controller is still, moves or turns: that is what is tested.
    GRIP = {"L": ([0.0194, -0.0098, -0.0062], [0.506, -0.002, 0.005, 0.8625]), "R": ([-0.0179, -0.0097, -0.0058], [0.5035, 0.003, -0.006, 0.864])}

    def __init__(self, path, usb_log, start):
        """start: the head's origin at the start, where fake_sense.h begins, as the app's space has it."""
        self.start = start
        self.seen, self.true = {"L": [], "R": []}, {"L": [], "R": []}
        with open(path) as f:
            for line in f:
                w = line.split()
                n = [float(x) for x in w[4:]]
                self.seen[w[2]].append((int(w[1]), int(w[0]), int(w[3]), n[0:3], n[3:7], n[7]))
        with open(usb_log) as f:
            for line in f:
                c = line.rstrip("\n").split("\t")
                if len(c) > 3 and c[2] == "sense":
                    w = c[3].split()
                    n = [float(x) for x in w[2:9]]
                    self.true[w[1]].append((int(w[0]), n[0:3], n[3:7]))

    def check(self, side, found_by=8.0, trigger=1.0, settle=1.0):
        """From settle seconds after it is first seen to the end: how much of that it is tracked, and how far off it is then."""
        true, seen = self.true[side], self.seen[side]
        need(len(true) > 600 and len(seen) > 400, "%s: only %d lights and %d answers" % (side, len(true), len(seen)))
        times = [t[0] for t in true]
        begin = next((s[1] for s in seen if s[2] == 15), None)
        need(begin is not None, side + ": never tracked by the cameras")
        found = (begin - times[0]) / 1e9
        need(found < found_by, "%s: first tracked after %.1f s" % (side, found))
        after = [s for s in seen if s[1] > begin + settle * 1e9]
        tracked = [s for s in after if s[2] == 15]
        share = len(tracked) / len(after)
        at, turn = self.GRIP[side]
        best = None
        for delay in range(-20, 61, 5):  # as Views.compare
            off = []
            for s in tracked:
                i = bisect.bisect(times, s[1] + delay * 1000000)
                if i == len(times):
                    continue
                _, p, q = true[i]
                want = [a + b + c for a, b, c in zip(p, rotate(q, at), self.start)]
                off.append((math.dist(want, s[3]), angle_between(multiply(q, turn), s[4])))
            middle = sorted(o[0] for o in off)[len(off) // 2], sorted(o[0] for o in off)[len(off) * 95 // 100]
            if best is None or sum(middle) < sum(best[1:3]):
                best = delay, middle[0], middle[1], sorted(o[1] for o in off)[len(off) * 95 // 100]
        said = "%s: found after %.1f s, tracked %.0f %%, %.1f mm off (95 %%: %.1f mm, %.1f deg), %d ms ahead" % (
            side, found, share * 100, best[1] * 1000, best[2] * 1000, best[3], best[0])  # fmt: skip
        need(share > 0.8 and best[1] < 0.005 and best[2] < 0.03 and best[3] < 5, said)
        need(abs(tracked[-1][5] - trigger) < 0.02, "%s: the trigger is at %.2f, not %.2f" % (side, tracked[-1][5], trigger))
        return said


class Run:
    """One process with the fake headset in place of libusb."""

    def __init__(self, name, fake="", env=None):
        self.name = name
        self.dir = os.path.join(LOGS, name)
        shutil.rmtree(self.dir, ignore_errors=True)
        os.makedirs(self.dir)
        # Nothing of the caller's environment, and no file of the user's: the driver saves the headset's calibration.
        self.home = os.path.join(self.dir, "home")
        os.makedirs(self.home)
        self.env = {
            "PATH": "/opt/homebrew/bin:/usr/bin:/bin:/usr/sbin:/sbin",
            "HOME": self.home,
            "XDG_CONFIG_HOME": self.home,
            "XDG_CACHE_HOME": self.home,
            "PSVR2_LOG": "info",
            "PROBER_LOG": "info",
        }
        self.fake = {
            "DYLD_LIBRARY_PATH": os.path.join(BUILD, "lib"),
            "PSVR2_FAKE_HEADSET_TEST": "1",
            "PSVR2_FAKE_HEADSET": fake,
            "PSVR2_FAKE_HEADSET_LOG": os.path.join(self.dir, "usb.log"),
            "PSVR2_VIEW_LOG": os.path.join(self.dir, "views.log"),
        }
        self.env.update(env or {})
        self.log = ""
        self.code = None

    def start(self, argv, fake=True, **kw):
        self.out = open(os.path.join(self.dir, "app.log"), "w")
        env = dict(self.env, **(self.fake if fake else {}))
        self.process = subprocess.Popen(argv, env=env, stdout=self.out, stderr=subprocess.STDOUT, cwd=self.dir, **kw)
        return self

    def app(self, seconds):
        self.env["XRT_COMPOSITOR_NULL"] = "1"
        return self.start([os.path.join(BUILD, "fake_app"), args.runtime, str(seconds)], stdin=subprocess.DEVNULL)

    def hello(self, graphics="Vulkan2"):
        """hello_xr as it is, in a window, with the layer that writes down its views."""
        with open(os.path.join(self.dir, "view_layer.json"), "w") as f:
            json.dump({"file_format_version": "1.0.0", "api_layer": {
                "name": "XR_APILAYER_PSVR2_TEST_view_log", "library_path": os.path.join(BUILD, "view_layer.dylib"),
                "api_version": "1.0", "implementation_version": "1", "description": "writes down the app's views"}}, f)  # fmt: skip
        self.env.update({
            "XR_RUNTIME_JSON": args.manifest, "XR_API_LAYER_PATH": self.dir, "XRT_MACOS_WINDOWED": "1",
            "XR_ENABLE_API_LAYERS": "XR_APILAYER_PSVR2_TEST_view_log",
        })  # fmt: skip
        if graphics == "Metal":
            self.env["XRT_LOG"] = "info"  # for used_metal
        return self.start([args.hello_xr, "-g", graphics, "-v"], stdin=subprocess.PIPE)

    def key(self):
        self.process.stdin.write(b"q")
        self.process.stdin.flush()

    def wait(self, timeout):
        """To the end, which has to come by itself."""
        try:
            self.code = self.process.wait(timeout)
        except subprocess.TimeoutExpired:
            subprocess.run(["sample", str(self.process.pid), "1", "-file", os.path.join(self.dir, "hang.txt")],
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)  # fmt: skip
            self.process.kill()
            self.process.wait()
            raise Failed("HANG: still running after %d s; where: hang.txt" % timeout)
        self.out.close()
        self.read()
        return self

    def read(self):
        with open(os.path.join(self.dir, "app.log"), errors="replace") as f:
            self.log = f.read()
        need(os.path.exists(self.fake["PSVR2_FAKE_HEADSET_LOG"]), "the fake headset wasn't loaded")
        self.usb = Recording(self.fake["PSVR2_FAKE_HEADSET_LOG"])
        self.views = Views(self.fake["PSVR2_VIEW_LOG"])
        self.usb.check_requests(usb2="usb2=" in self.fake["PSVR2_FAKE_HEADSET"])
        self.views.sane()

    def has(self, *texts):
        for t in texts:
            need(t in self.log, "the log doesn't say: " + t)

    def used_driver(self):
        self.has("Using builder psvr2: PlayStation VR 2", "head: PS VR2 HMD (FAKESERIAL00001)")
        need("Simulated HMD" not in self.log and "Using builder simulated" not in self.log, "the simulated headset was used")

    def used_metal(self):
        """The driver's Metal part says this when an app's Metal session begins, and only then."""
        self.has("Metal: the app's thread waits for the GPU")

    def ended_clean(self, claimed=0, contexts=0, resets=0):
        need(self.code == 0, "exit code %s" % self.code)
        done = len([c for c in self.usb.calls if c[2] == "reset"])
        need(done == resets, "%d USB resets, not %d" % (done, resets))
        self.gave_all_back(claimed, contexts)

    def gave_all_back(self, claimed=0, contexts=0):
        end = self.usb.end()
        want = {"claimed": claimed, "in_flight": 0, "contexts": contexts, "wrong": 0}
        need({k: end[k] for k in want} == want, "left behind at the end: %s" % end)
        if "threads left:" in self.log:
            left = re.search(r"threads left:.*", self.log).group(0)
            need("PSVR2" not in left, left)

    def told_to_stop(self):
        """The end as on Linux: told to stop, streams cancelled, interface 7 back to 0, all seven released."""
        usb2 = "usb2=" in self.fake["PSVR2_FAKE_HEADSET"]
        calls = [(c[2], fields(c[3])) for c in self.usb.calls]
        kinds = [k for k, _ in calls]
        first_cancel = len(kinds) - 1 - kinds[::-1].index("submit") + kinds[len(kinds) - 1 - kinds[::-1].index("submit"):].index("cancel")  # fmt: skip
        stop = [(f["report"], f["data"]) for k, f in calls[:first_cancel] if k == "control" and f["report"] != "0a"][-2:]
        need(stop == [("0c", ""), ("0b", "0100000000000000")], "not told to stop first: %s" % stop)
        need([int(f["interface"]) for k, f in calls if k == "release"] == (
            [3] if usb2 else INTERFACES), "interfaces not released in order")  # fmt: skip
        if not usb2:  # there 7 was never at 1
            need([f for k, f in calls if k == "alt setting"][-1] == {"interface": "7", "alt": "0", "res": "0"}, "alt setting")


# ---------------------------------------------------------------------------------------------------------------------
# The cases. Each returns what it showed.

CASES = collections.OrderedDict()
WINDOW, FAULT = set(), set()  # FAULT: shows a fault the driver has; none at the moment
NORMAL_DONE = threading.Event()


def case(kind=None):
    def add(f):
        CASES[f.__name__] = f
        if kind is not None:
            kind.add(f.__name__)
        return f

    return add


@case()
def list_works():
    """The checks themselves: report 0x80, an unknown request or an unknown stream fails; and the source has no other."""
    path = os.path.join(LOGS, "self-test.log")
    good = "1\tmain\tcontrol\ttype=c2 request=01 value=0081 index=0000 length=92 report=81 sub=1 size=84 data= res=92\n"
    bad = [
        good.replace("value=0081", "value=0080").replace("report=81", "report=80"),
        good.replace("report=81", "report=80"),
        good.replace("81", "82"),
        good.replace("sub=1", "sub=2"),
        "1\tmain\tcontrol\ttype=42 request=09 value=0012 index=0000 length=9 report=12 sub=1 size=1 data=20 res=9\n",
        "1\tmain\tsubmit\tep=84 length=1024 type=2 res=0\n",
        "1\tmain\talt setting\tinterface=3 alt=1 res=0\n",
    ]
    for text in [good] + bad:
        with open(path, "w") as f:
            f.write(text)
        try:
            Recording(path).check_requests()
            need(text == good, "the check let this through: " + text)
        except Failed as e:
            need(text != good and "let this through" not in str(e), str(e))
    found = collections.Counter()
    for name in sorted(os.listdir(DRIVER)):
        if not name.endswith((".c", ".cpp", ".h")):
            continue
        with open(os.path.join(DRIVER, name)) as f:
            text = re.sub(r"//[^\n]*|/\*.*?\*/", "", f.read(), flags=re.S)
        for m in re.finditer(r"\b(get_psvr2_control|send_psvr2_control(_value)?|libusb_(control|interrupt|bulk)_transfer"
                             r"|libusb_fill_control_\w+|libusb_get_string\w*)\(([^;{]*)", text):  # fmt: skip
            call = " ".join(m.group(0).split())
            if re.match(r"\w+\( ?struct psvr2_hmd \*", call):
                continue  # its declaration or definition
            known = [k for k in ALLOWED_SOURCE if call.startswith(k)]
            need(len(known) == 1, "%s sends something that is not on the list: %s" % (name, call[:120]))
            found[known[0]] += 1
    need(found == collections.Counter(ALLOWED_SOURCE), "calls in the source: %s" % found)
    return "%d wrong recordings refused; the driver's source has the %d known calls and no other" % (len(bad), sum(found.values()))


@case()
def not_in_normal_runs():
    """Loaded without the tests' variable, the stand-ins end the process."""
    for lib in ("libusb-1.0.0.dylib", "libhidapi.0.dylib"):
        code = "import ctypes; ctypes.CDLL(%r); print('LOADED')" % os.path.join(BUILD, "lib", lib)
        env = {k: v for k, v in os.environ.items() if not k.startswith("PSVR2_")}
        p = subprocess.run([sys.executable, "-c", code], env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        need(p.returncode == 86 and b"LOADED" not in p.stdout, "%s: exit code %d" % (lib, p.returncode))
    return "both end the process (exit code 86)"


@case()
def normal():
    """Start, a whole round of head movements, stop."""
    r = Run("normal").app(11.5).wait(25)
    r.used_driver()
    said = follows(r)
    r.ended_clean()
    r.told_to_stop()
    return said


def with_controllers(r, home=None):
    r.fake.update({
        "PSVR2_FAKE_SENSE": "LR", "PSVR2_FAKE_SENSE_LOG": os.path.join(r.dir, "sense.log"),
        "FAKE_APP_HANDS": os.path.join(r.dir, "hands.log"),
    })  # fmt: skip
    r.env["XRT_LOG"] = "info"  # for the lines below
    if home is not None:
        r.env.update({k: home for k in ("HOME", "XDG_CONFIG_HOME", "XDG_CACHE_HOME")})
    r.app(26).wait(45)
    r.used_driver()
    r.ended_clean()
    r.has("Sense left (Bluetooth)", "Sense right (Bluetooth)", "controllers: LED tracker created",
          "[left] controller: LED timing found", "[right] controller: LED timing found")  # fmt: skip
    with open(r.fake["PSVR2_FAKE_SENSE_LOG"]) as f:
        told = [line.split() for line in f]
    need(not [t for t in told if t[2] == "wrong"], "a report that a controller would not take")
    for side in "LR":
        need([t for t in told if t[1] == side and t[2] == "output" and int(t[3]) > 0], side + ": the vibration didn't arrive")
    hands = Hands(r.fake["FAKE_APP_HANDS"], r.fake["PSVR2_FAKE_HEADSET_LOG"], Views.HEAD_IN_IMU)  # its space begins where the sensor was
    return "%s; %s; both vibrated" % (hands.check("L", trigger=0.5), hands.check("R"))


@case()
def controllers():
    """Both Sense controllers, the first time and again: found by their lights, in the right place, trigger, vibration."""
    first = Run("controllers")
    said = with_controllers(first)
    first.has("No saved calibration block yet")
    again = Run("controllers_again")
    said_again = with_controllers(again, first.home)
    again.has("Using the saved calibration block")
    return "the first time: %s. Again: %s" % (said, said_again)


@case(WINDOW)
def smaller_size():
    """PSVR2_MACOS_PANEL_SIZE=3200x1632: the driver and the app take the smaller size, the head is followed as ever."""
    r = Run("smaller_size", env={"PSVR2_MACOS_PANEL_SIZE": "3200x1632"}).hello()
    said = whole_round(r)
    r.has("Picture size: 3200x1632 for both eyes", "Recommended Width=2240 Height=2284")  # 140 % of one eye's half
    need("REFUSED" not in r.log, "it was refused")
    return "each eye 1600x1632, the app draws 2240x2284; " + said


@case(WINDOW)
def size_refused():
    """PSVR2_MACOS_PANEL_SIZE with a size that isn't there: said clearly, and the full size is used."""
    r = Run("size_refused", env={"PSVR2_MACOS_PANEL_SIZE": "1920x1080"}).hello()
    time.sleep(6)
    r.key()
    r.wait(20)
    r.used_driver()
    r.ended_clean()
    r.has("PSVR2_MACOS_PANEL_SIZE=1920x1080 REFUSED: it takes 4000x2040, 3200x1632 or 2000x1020; using 4000x2040",
          "Picture size: 4000x2040 for both eyes", "Recommended Width=2800 Height=2856")  # fmt: skip
    return "the log says what is allowed; 4000x2040 is used"


@case()
def no_headset():
    """Without a headset on USB the runtime takes its simulated one, unasked: the scripts have to look at the log."""
    r = Run("no_headset", "absent=1").app(2).wait(15)
    need(not r.usb.of("open") and not r.usb.of("control"), "something was opened or sent")
    r.has("Using builder legacy", "head: Simulated HMD")
    r.ended_clean()
    return "nothing opened; Monado takes its SIMULATED headset by itself (builder legacy, SIMULATED_ENABLE not set), on every system"


@case()
def no_headset_simulated_off():
    """The same with SIMULATED_ENABLE=0, as the scripts set it for the real driver: a clear failure, no simulated headset."""
    r = Run("no_headset_simulated_off", "absent=1", {"SIMULATED_ENABLE": "0"}).app(2).wait(15)
    need("Simulated HMD" not in r.log, "a simulated headset was used")
    need(r.code == 3, "exit code %s" % r.code)
    r.has("No PS VR2 headset on USB")
    need(not r.usb.of("open") and not r.usb.of("control"), "something was opened or sent")
    r.gave_all_back()
    return "the app gets no system: " + re.search(r"app: xr.*", r.log).group(0)


@case()
def headset_simulated_off():
    """SIMULATED_ENABLE=0 with the headset there."""
    r = Run("headset_simulated_off", env={"SIMULATED_ENABLE": "0"}).app(2).wait(15)
    r.used_driver()
    need(r.views.valid(), "no views")
    r.ended_clean()
    return "the PS VR2 driver"


@case()
def simulated_on():
    """SIMULATED_ENABLE=1, today's default of the scripts, goes before a headset that is there."""
    r = Run("simulated_on", env={"SIMULATED_ENABLE": "1"}).app(2).wait(15)
    r.has("Using builder simulated", "head: Simulated HMD")
    need(not r.usb.of("open") and not r.usb.of("control"), "the headset was opened or something sent")
    r.ended_clean()
    return "the simulated headset, although one is on USB, which is left alone"


@case()
def open_refused():
    r = Run("open_refused", "open_error=-3").app(2).wait(15)
    need(r.code == 3, "exit code %s" % r.code)
    r.has("Failed to open USB device")
    r.gave_all_back()
    return "the app gets no system"


@case()
def claim_refused():
    r = Run("claim_refused", "claim_error=-3").app(2).wait(15)
    need(r.code == 3, "exit code %s" % r.code)
    r.has("Failed to claim USB status interface: LIBUSB_ERROR_ACCESS")
    r.gave_all_back()
    need(not r.usb.of("control"), "something was sent")
    return "the app gets no system; nothing sent"


@case()
def claim_refused_later():
    """Interface 8, after 7, 3, 5 and 6: those four are given back."""
    r = Run("claim_refused_later", "claim_error=-6,claim_no=8").app(2).wait(15)
    need(r.code == 3, "exit code %s" % r.code)
    r.has("Failed to claim USB")
    r.gave_all_back()
    need(not r.usb.of("control"), "something was sent")
    return "the app gets no system; the 4 interfaces claimed before are released; nothing sent"


@case()
def stream_refused():
    """The SLAM stream can't be started (the 4th transfer): the driver stops what it had started."""
    r = Run("stream_refused", "submit_error_at=4").app(2).wait(15)
    need(r.code == 3, "exit code %s" % r.code)
    r.has("Failed to submit USB transfers")
    r.gave_all_back()
    return "the app gets no system; all given back"


@case()
def unplugged():
    return stays_still(Run("unplugged", "unplug_at=3300").app(6).wait(20))


def stays_still(r):
    """After an unplug at 3.3 s."""
    r.used_driver()
    r.has("USB stream stopped")
    t = r.usb.truth[0][0]
    gone = [v for v in r.views.all if v[0] - t > 3.6e9]
    need(len(gone) > 50, "the app stopped with the headset")
    moved = max(angle_between(v[4], gone[0][4]) for v in gone)
    flags = sorted({v[2] for v in gone})
    before = {v[2] for v in r.views.valid() if 0.5e9 < v[0] - t < 3.2e9}
    r.ended_clean()
    need(moved < 5, "the view turned %.1f degrees by itself" % moved)
    need(before == {15} and flags == [3], "flags %s before and %s after" % (before, flags))
    return "the view stays still, and from then on valid but NOT tracked; the app goes on and stops as usual"


@case()
def slam_silent():
    """Status and motion samples but never a SLAM record: as may be in the 1080p flat mode."""
    r = Run("slam_silent", "slam_from=100000000").app(6).wait(20)
    r.used_driver()
    need(r.usb.of("control") and not r.usb.truth, "the fake headset sent SLAM records")
    need(len(r.views.all) > 200 and not r.views.valid(), "%d valid views" % len(r.views.valid()))
    r.ended_clean()
    return "NO VIEW AT ALL: all %d answers have no valid position or orientation, though the motion samples came" % len(r.views.all)


@case()
def only_status():
    """Status reports come, but no SLAM, no cameras and no calibration block: does the driver take that for a dead headset?"""
    r = Run("only_status", "slam_from=100000000,calib=0").app(9).wait(25)
    r.used_driver()
    resets = [c for c in r.usb.calls if c[2] == "reset"]
    need(len(resets) == 1 and not r.views.valid(), "%d resets" % len(resets))
    r.has("The headset answers but sends nothing", "The headset still sends nothing")
    r.ended_clean(resets=1)
    return "YES: streams started again after 2 s, one USB reset after 4 s, given up after 7 s; no view"


@case()
def slam_late():
    """SLAM starts after 1.5 s, as when the headset is put on."""
    r = Run("slam_late", "slam_from=1500").app(12.5).wait(25)
    r.used_driver()
    said = follows(r)
    t = r.usb.truth[0][0]
    need(all(v[0] > t - 100e6 for v in r.views.valid()), "views before the first SLAM record")
    r.ended_clean()
    return "views only from the first record on; then " + said


@case()
def slam_lost():
    """SLAM stops in the middle of the turn to the left: the motion samples have to carry the orientation on."""
    r = Run("slam_lost", "slam_until=2600").app(6.2).wait(20)
    r.used_driver()
    NORMAL_DONE.wait(40)
    full = Recording(os.path.join(LOGS, "normal", "usb.log")).truth
    shift = r.usb.truth[0][0] - full[0][0]
    delay, deg, _, n = r.views.compare([(t + shift, p, q) for t, p, q in full], end=5.9, position=False)
    need(deg < 3, "%.1f degrees off" % deg)
    r.has("Head position lost")
    left = r.views.turns()[0]
    need(abs(left - 40) < 2, "turned %.1f" % left)
    r.ended_clean()
    return "orientation follows on from the motion samples (%.1f left, at most %.2f deg off); position held" % (left, deg)


@case()
def short_packets():
    """A second of status reports and SLAM records that are too short."""
    r = Run("short_packets", "damage=1").app(11.5).wait(25)
    r.used_driver()
    t = r.usb.truth[0][0]
    delay, deg, metres, n = r.views.compare(r.usb.truth, begin=2.6)
    need(deg < 1.5 and metres < 0.01, "after the damage: %.2f deg and %.1f mm off" % (deg, metres * 1000))
    during = [v for v in r.views.valid() if 1.0 < (v[0] - t) / 1e9 < 2.0]
    moved = max([math.dist(v[3], r.views.valid()[0][3]) for v in during] or [0])
    turned = max([angle_between(v[4], [0, 0, 0, 1]) for v in during] or [0])
    r.ended_clean()
    return "no crash; 0.6 s after it at most %.2f deg and %.1f mm off; during it the view moved up to %.2f m and %.1f deg" % (
        deg, metres * 1000, moved, turned)  # fmt: skip




@case()
def silent_until_streams_restart():
    r = Run("silent_until_streams_restart", "silent_until=1").app(6).wait(25)
    r.used_driver()
    need(not r.usb.of("reset") and r.views.valid(), "a reset, or no views")
    r.ended_clean()
    r.has("The headset sends data again")
    return "starts after the driver set its streams up again"


@case()
def silent_until_reset():
    r = Run("silent_until_reset", "silent_until=2").app(8).wait(25)
    resets = [c for c in r.usb.calls if c[2] == "reset"]
    need(len(resets) == 1 and r.views.valid(), "%d resets, %d views" % (len(resets), len(r.views.valid())))
    r.ended_clean(resets=1)
    r.has("The headset sends data again")
    return "starts after one USB reset"


@case()
def silent_for_good():
    r = Run("silent_for_good", "silent_until=3").app(9).wait(25)
    r.used_driver()
    r.has("The headset still sends nothing")
    need(len([c for c in r.usb.calls if c[2] == "reset"]) == 1 and not r.views.valid(), "resets or views")
    r.ended_clean(resets=1)
    return "one restart, one USB reset, then the driver says so and leaves it; the app stops as usual"


@case()
def ctrl_c_app():
    """Ctrl-C to an app that doesn't handle it, with nothing else that does: it is gone at once, on every system."""
    r = Run("ctrl_c_app").app(20)
    time.sleep(2.5)
    r.process.send_signal(signal.SIGINT)
    r.wait(5)
    need(r.code == -signal.SIGINT, "exit code %s" % r.code)
    need(not r.usb.of("release"), "it did stop the headset")
    return "dies at once; the headset is NOT told to stop (the system closes the device); the scripts below do better"


# What the headset should never send. The faults these cases showed are fixed on every system (psvr2_checks.h).


def recovers(r, begin):
    """From begin (s) on the view follows the head as if nothing had been."""
    r.used_driver()
    delay, deg, metres, n = r.views.compare(r.usb.truth, begin=begin)
    need(deg < 1.5 and metres < 0.01, "after the damage: %.2f deg and %.1f mm off" % (deg, metres * 1000))
    t = r.usb.truth[0][0]
    after = {v[2] for v in r.views.valid() if v[0] - t > begin * 1e9}
    need(after == {15}, "flags after the damage: %s" % after)
    r.ended_clean()
    return "from %.1f s on at most %.2f deg and %.1f mm off, tracked" % (begin, deg, metres * 1000)


@case()
def rubbish_motion():
    """A second of status reports of the right size, full of rubbish."""
    r = Run("rubbish_motion", "damage=2").app(11.5).wait(25)
    r.has("Motion sample with a wrong time stamp left out")
    need("clock is another one" not in r.log, "the clock was changed")
    return recovers(r, 2.6)


@case()
def motion_other_clock():
    """A second of motion samples and head positions whose time stamps agree with each other but are 10 minutes back: taken, and undone after."""
    r = Run("motion_other_clock", "damage=5").app(11.5).wait(25)
    need(r.log.count("clock is another one") == 2, "the clock didn't change twice")
    return recovers(r, 3.0)


@case()
def rubbish_slam():
    """A second of SLAM records of the right size, full of rubbish."""
    r = Run("rubbish_slam", "damage=3").app(11.5).wait(25)
    r.has("Head position that isn't one left out")
    return recovers(r, 2.6)


@case()
def slam_not_a_number():
    """SLAM records marked good, with a pose that isn't a number."""
    r = Run("slam_not_a_number", "damage=4").app(11.5).wait(25)
    r.has("Head position that isn't one left out")
    return recovers(r, 2.6)


@case()
def calibration_length_0():
    """A block on the start-up data stream (VD) that says its length is 0."""
    r = Run("calibration_length_0", "calib=2").app(2).wait(15)
    r.used_driver()
    r.has("Gendata block with a wrong length 0")
    need(r.views.valid(), "no views")
    r.ended_clean()
    return "the block is left out; everything else goes on"


@case()
def calibration_too_long():
    """An entry there that says it is longer than what was sent."""
    r = Run("calibration_too_long", "calib=3").app(2).wait(15)
    r.used_driver()
    r.has("Invalid entry left out")
    need(r.views.valid(), "no views")
    r.ended_clean()
    return "the entry is left out; everything else goes on"


@case()
def alt_setting_refused():
    """On USB 3: alternate setting 1 of interface 7 is there but can't be set. An error as ever, not taken for USB 2."""
    r = Run("alt_setting_refused", "alt_error=-5").app(2).wait(15)
    need(r.code == 3, "exit code %s" % r.code)
    r.has("Failed to set USB status interface alt 1: LIBUSB_ERROR_NOT_FOUND")
    need("USB 2 port" not in r.log and not r.usb.of("control"), "taken for USB 2, or something was sent")
    r.gave_all_back()
    return "the same error as before; the app gets no system"


def tracking_submits(r):
    """When the cameras' and the head tracking's transfers were first sent, in s from the driver's first status transfer."""
    subs = [(c[0], fields(c[3])["ep"]) for c in r.usb.calls if c[2] == "submit"]
    first = next(t for t, ep in subs if ep == "88")
    return [(t - first) * 1e-9 for t, ep in subs if ep in ("83", "87")]


@case()
def worn_late():
    """Put on after 11.5 s, between two rounds of movements (straight ahead is where the head is then): all starts then, not before."""
    r = Run("worn_late", "worn_at=11500,slam_from=11500").app(25).wait(40)
    r.used_driver()
    at = tracking_submits(r)
    need(at and min(at) >= 11.5 and max(at) < 12.0, "started at %s s" % at)
    need(r.log.count("Headset worn: cameras and head tracking started") == 1, "the log doesn't say so once")
    need("sends nothing" not in r.log and "not all of them" not in r.log, "restarted, or not all started")
    said = follows(r)
    r.ended_clean()
    return "nothing before, all %d transfers after %.2f s; %s" % (len(at), max(at), said)


@case()
def never_worn():
    """Never put on: nothing is started, no restart, and it stops in order."""
    r = Run("never_worn", "worn_at=100000000").app(6).wait(20)
    r.used_driver()
    need(not tracking_submits(r) and "sends nothing" not in r.log, "started, or restarted")
    r.ended_clean()
    return "no camera or head tracking transfer, no restart; the app stops as usual"


# ---- the headset on a USB 2 port (WP-22): head positions, no motion samples


def usb2_said(r):
    """That the driver took it for one, said so once, and stopped in order."""
    r.used_driver()
    need([f["interface"] for f in r.usb.of("claim")] == ["3"], "interfaces claimed: %s" % r.usb.of("claim"))
    need(r.log.count("The headset is on a USB 2 port (12 Mbit/s") == 1, "the log doesn't say USB 2 once")
    need("Failed to" not in r.log.split("USB stream stopped")[0] and "sends nothing" not in r.log, "an error in the log")
    r.ended_clean()


def usb2_follows(r):
    said = follows(r)
    usb2_said(r)
    r.told_to_stop()
    t = r.usb.truth[0][0]
    need({v[2] for v in r.views.valid() if 0.5e9 < v[0] - t < 11e9} == {15}, "not tracked all the time")
    return said


@case()
def usb2():
    """A whole round of head movements, followed by the head positions alone."""
    return usb2_follows(Run("usb2", "usb2=1").app(12).wait(25))


@case()
def usb2_empty_packets():
    """The same if the headset ends every record with an empty packet, and with six positions from 17 minutes before first."""
    r = Run("usb2_empty_packets", "usb2=2,old_slam=6").app(12).wait(25)
    return "old positions left out; " + usb2_follows(r)


@case()
def usb2_counter_wraps():
    """The headset's microsecond counter starts again at 0 in the middle of the turn to the left."""
    return usb2_follows(Run("usb2_counter_wraps", "usb2=1,wrap_at=3000").app(12).wait(25))


@case()
def usb2_unplugged():
    r = Run("usb2_unplugged", "usb2=1,unplug_at=3300").app(6).wait(20)
    said = stays_still(r)
    usb2_said(r)
    return said


def pause(r, end):
    """No positions from 3.0 s to end, in the middle of a turn: the view stands still, not tracked, then goes on."""
    usb2_said(r)
    t = r.usb.truth[0][0]
    quiet = [v for v in r.views.all if 3.25e9 < v[0] - t < (end - 0.05) * 1e9]
    moved = max(angle_between(v[4], quiet[0][4]) for v in quiet)
    need({v[2] for v in quiet} == {3} and moved < 0.01, "flags %s, moved %.2f" % ({v[2] for v in quiet}, moved))
    after = [v for v in r.views.all if (end + 0.2) * 1e9 < v[0] - t < 11e9]
    need({v[2] for v in after} == {15}, "flags after it: %s" % {v[2] for v in after})
    r.has("No head position from the headset any more", "Head positions come again")
    return r.views.compare(r.usb.truth, begin=end + 0.3)[1:3]


@case()
def usb2_slam_pauses():
    """Positions stop for 0.45 s, and for 2.5 s."""
    deg, metres = pause(Run("usb2_slam_pauses", "usb2=1,slam_off=3000,slam_on=3450").app(12).wait(25), 3.45)
    need(deg < 2.5 and metres < 0.015, "after 0.45 s %.2f deg and %.1f mm off" % (deg, metres * 1000))
    # Longer than 0.5 s: on every system the driver goes on from where it had the head, wherever that has got to (psvr2_slam_latch).
    r = Run("usb2_slam_pauses", "usb2=1,slam_off=3000,slam_on=5500").app(12).wait(25)
    long_deg, long_metres = pause(r, 5.5)
    r.has("Headset tracks again after")
    need(long_deg < 2.5 and long_metres < 0.12, "after 2.5 s %.2f deg and %.1f mm off" % (long_deg, long_metres * 1000))
    return "stands still and NOT tracked, then goes on: after 0.45 s at most %.2f deg and %.1f mm off; after 2.5 s %.2f deg, and a place %.0f mm off" % (
        deg, metres * 1000, long_deg, long_metres * 1000)  # fmt: skip


@case()
def usb2_never_a_position():
    """No position at all: said, nothing restarted, no USB reset, a fixed view."""
    r = Run("usb2_never_a_position", "usb2=1,slam_from=100000000").app(6).wait(20)
    usb2_said(r)
    need(len(r.usb.of("submit")) == 1, "streams started again")
    views = r.views.valid()
    need(len(views) > 100, "no fixed view: %d" % len(views))
    need({v[2] for v in views} == {3}, "a fixed view that claims to be tracked")
    r.views.sane()
    need(all(abs(a - b) < 1e-4 for v in views for a, b in zip(v[3] + v[4], views[0][3] + views[0][4])), "the fixed view moves")
    r.has("No head position from the headset yet")
    return "says so after 2 s, then a fixed view, not tracked; no restart, no USB reset; the app stops as usual"


@case()
def usb2_late_position():
    """The first position comes after the fixed view: the view follows the head from then on."""
    r = Run("usb2_late_position", "usb2=1,slam_from=4000").app(12).wait(25)
    usb2_said(r)
    r.has("No head position from the headset yet")
    flags = [v[2] for v in r.views.valid()]
    need(3 in flags and flags[-1] == 15 and 3 not in flags[flags.index(15):], "not fixed first and tracked after")
    return "fixed view first, tracked after"


@case(WINDOW)
def usb2_script_no_position():
    """run-on-display.sh on USB 2 without a position: the app draws, and the script says the view is fixed."""
    r = ScriptRun("usb2_script_no_position", "usb2=1,slam_from=100000000").script(
        ["run-on-display.sh", "--headset", "real", "--seconds", "6"]).wait(40)  # fmt: skip
    need(r.code == 1, "exit code %d" % r.code)
    r.says("RESULT: FAIL, the headset sent no head position, so the picture was drawn with a fixed view")
    r.driver()
    return "says that the view was fixed; headset stopped in order"


@case()
def usb2_clock():
    """The clock by itself (clock_test.c): 6 hours in a moment."""
    p = subprocess.run([os.path.join(BUILD, "clock_test")], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    need(p.returncode == 0, p.stdout.strip())
    return p.stdout.strip()


@case(WINDOW)
def usb2_hello_xr():
    """hello_xr in a window through a whole round, on USB 2."""
    r = Run("usb2_hello_xr", "usb2=1").hello()
    said = whole_round(r)
    usb2_said(r)
    return said


# ---- the room (WP-30): the fake headset's made-up camera pictures and the function button


def made_up_pair():
    """The fake headset's made-up camera pair, as fake_libusb.c's camera_pair() builds it: two BC4 pictures of four
    known tones each (top left, top right, bottom left, bottom right), the left eye's first."""
    tones = ((40, 80, 120, 160), (200, 220, 100, 60))
    out = bytearray()
    for eye in range(2):
        for by in range(1016 // 4):
            for bx in range(1024 // 4):
                q = (2 if by >= 1016 // 8 else 0) + (1 if bx >= 1024 // 8 else 0)
                level = tones[eye][q]
                out += bytes((level, level, 0, 0, 0, 0, 0, 0))  # a BC4 block of one level
    return bytes(out)


@case()
def camera_pictures():
    """WP-30: the fake headset's made-up camera pictures reach the driver's camera path byte for byte.
    PSVR2_RECORD_CAMERA asks for the room's mode 0x10 -- the setting the Linux and Windows drivers already send
    (rule 5); check_requests holds this case to the allow list, so no new request can hide here."""
    name = "camera_pictures"
    rec = os.path.join(LOGS, name, "cam.bin")
    r = Run(name, env={"PSVR2_RECORD_CAMERA": rec}).app(3.5).wait(25)
    r.used_driver()
    modes = [f["data"] for f in r.usb.of("control") if f["report"] == "0b"]
    need(modes and modes[0] == "0100000010000000", "the room's mode never went out first: %s" % (modes[:2],))
    need(modes[-1] == "0100000000000000", "the cameras were not turned off at the end: %s" % (modes[-1:],))
    pair = made_up_pair()
    with open(rec, "rb") as f:
        data = f.read()
    need(data[:4] == b"PV2C" and len(data) > 8, "no camera recording at %s" % rec)
    off, n, last_count = 8, 0, -1
    while off + 16 <= len(data):
        length = int.from_bytes(data[off + 8:off + 12], "little")
        need(length == 1040640 and off + 16 + length <= len(data), "a record of %d bytes" % length)
        frame = data[off + 16:off + 16 + length]
        need(frame[256:] == pair, "record %d is not the made-up pair" % n)
        count = int.from_bytes(frame[12:16], "little")
        need(count > last_count, "the frame count went backwards at record %d" % n)
        last_count = count
        off += 16 + length
        n += 1
    need(off == len(data) and n >= 20, "the recording ends mid-record, or only %d transfers" % n)
    # The driver's own say-so (PSVR2_LOG=info): the mode it asked for, the first full-size frame, and camera data
    # at the end. (The recorder's own U_LOG_I lines stay at the global level, above info here.)
    r.has("Camera mode 0x10", "first camera frame (1040640 bytes)", "camera yes")
    r.ended_clean()
    r.told_to_stop()
    return ("%d transfers of 1040640 bytes in 3.5 s, the pair byte for byte and the frame counts rising; "
            "mode 0x10 out at the start, off at the end" % n)


@case()
def function_button():
    """WP-30: the headset's function button, pressed on the fake: the driver counts each press once. The seam runs
    the passthrough in-process; the camera mode stays at the default, as nobody keeps the cameras alive here.
    XRT_LOG=info: the passthrough's own lines are info-level on every system."""
    r = Run("function_button", "button_at=3000,button2_at=3600",
            env={"XRT_MACOS_TEST_PASSTHROUGH": "1", "XRT_LOG": "info"}).app(6).wait(20)
    r.used_driver()
    r.has("XRT_MACOS_TEST_PASSTHROUGH: passthrough on", "Passthrough button: press 1", "Passthrough button: press 2")
    need(r.log.count("Passthrough button: press") == 2, "%d presses counted, not 2" % r.log.count("Passthrough button: press"))
    modes = [f["data"] for f in r.usb.of("control") if f["report"] == "0b" and f["data"] == "0100000010000000"]
    need(not modes, "the room's mode went out with nobody watching: %s" % modes)
    r.ended_clean()
    return "two presses, each counted once; no camera mode with no one keeping the cameras alive"


@case(WINDOW)
def room_over_app():
    """WP-30: the function button puts the room over the running app, and the next press brings the app back;
    the made-up pictures flow the whole time (the worker says so every 10 s while the cameras are on)."""
    r = Run("room_over_app", "button_at=6000,button2_at=18000",
            env={"XRT_MACOS_TEST_PASSTHROUGH": "1", "XRT_LOG": "info"}).hello()
    time.sleep(24)
    r.key()
    r.wait(15)
    r.used_driver()
    r.has("XRT_MACOS_TEST_PASSTHROUGH: passthrough on", "Passthrough: ready",
          "Passthrough button: press 1", "Passthrough button: press 2",
          "Passthrough cameras on", "Passthrough cameras off")
    modes = [f["data"] for f in r.usb.of("control") if f["report"] == "0b"]
    need("0100000010000000" in modes, "the room's mode 0x10 never went out: %s" % modes)
    # The pictures: pushed and shown, as the worker says every 10 s while on.
    said = re.findall(r"Passthrough: (\d+) pictures in [\d.]+ s, (\d+) shown", r.log)
    need(said, "the worker never reported pictures")
    pushed, shown = int(said[-1][0]), int(said[-1][1])
    need(pushed > 50 and shown > 50, "the worker reported %s pictures, %s shown" % (pushed, shown))
    r.ended_clean()
    r.told_to_stop()
    return ("press 1 put the room over the app (cameras on, mode 0x10, %s of %s pictures shown in a 10 s window), "
            "press 2 brought the app back (cameras off 2 s later)" % (shown, pushed))


@case(WINDOW)
def cameras_stop():
    """WP-30: the cameras go quiet while the room is over the app: the pictures stop and the worker says so, the
    cameras stay on as the switch keeps them while the room is wanted, and the app comes back -- the switch's own
    rule for pictures that stopped (tests_psvr2_passthrough.cpp: the game stays until there's a picture; the GPU
    test: not the old picture for ever)."""
    r = Run("cameras_stop", "button_at=5000,cam_stop=10000",
            env={"XRT_MACOS_TEST_PASSTHROUGH": "1", "XRT_LOG": "info"}).hello()
    time.sleep(27)
    r.key()
    r.wait(15)
    r.used_driver()
    r.has("Passthrough button: press 1", "Passthrough cameras on")
    need("Passthrough cameras off" not in r.log, "the cameras were turned off: the switch keeps them on while the room is wanted")
    need(r.usb.of("cameras stopped"), "the fake never said the cameras stopped")
    # The worker's window entirely after the stop: no pictures at all.
    said = re.findall(r"Passthrough: (\d+) pictures in [\d.]+ s, (\d+) shown", r.log)
    need(len(said) >= 2, "only %s worker reports" % len(said))
    pushed, shown = int(said[-1][0]), int(said[-1][1])
    need(pushed == 0 and shown == 0, "after the stop the worker still had %s pictures, %s shown" % (pushed, shown))
    need(r.views.valid(), "the app stopped with the cameras")
    r.ended_clean()
    return ("pictures stopped at 10 s (the fake says so), the last 10 s window of the worker has 0 pictures; "
            "the cameras stay on and the app comes back (the switch's rule, unit-tested)")


@case()
def usb2_sky():
    """WP-27: USB 2, the passthrough up (the test seam): the sky's source comes up without cameras and no camera
    request goes out -- only the shutdown's cameras-off on report 0x0B. The room is refused if ever kept alive
    (tests_psvr2_passthrough_source: the refusal, once said); nothing here keeps it alive, and on USB 2 there is
    no function button to ask with (WP-22). The sky itself with no app is the service's, off-screen: the service
    suite's sky part. XRT_LOG=info: the seam's line is info-level."""
    r = Run("usb2_sky", "usb2=1", env={"XRT_MACOS_TEST_PASSTHROUGH": "1", "XRT_LOG": "info"}).app(6).wait(20)
    r.used_driver()
    r.has("XRT_MACOS_TEST_PASSTHROUGH: passthrough on")
    modes = [f["data"] for f in r.usb.of("control") if f["report"] == "0b"]
    need(modes == ["0100000000000000"], "camera modes on USB 2, not only the shutdown's off: %s" % (modes,))
    need("Passthrough cameras on" not in r.log, "the worker turned the cameras on: %s" % r.log.count("Passthrough cameras on"))
    r.ended_clean()
    r.told_to_stop()
    return "the passthrough source up without cameras on USB 2; no camera mode but the shutdown's off"


# ---- with a window


@case(WINDOW)
def hello_xr():
    """The unchanged hello_xr, in a window, through a whole round of head movements."""
    return whole_round(Run("hello_xr").hello())


def whole_round(r):
    time.sleep(14)
    r.key()
    r.wait(12)
    r.used_driver()
    said = follows(r)
    r.ended_clean()
    r.told_to_stop()
    return said


@case(WINDOW)
def hello_xr_ctrl_c():
    """Ctrl-C straight to hello_xr in a window. SDL, which Monado starts for its peek window, catches it, and nobody asks SDL."""
    return only_a_key(Run("hello_xr_ctrl_c").hello())


def only_a_key(r):
    time.sleep(4)
    r.process.send_signal(signal.SIGINT)
    time.sleep(1.5)
    need(r.process.poll() is None, "it ended after all")
    r.key()
    r.wait(12)
    r.used_driver()
    r.ended_clean()
    r.told_to_stop()
    return "Ctrl-C does NOTHING to it (nor does SIGTERM); a key on its input still stops everything in order"


@case(WINDOW)
def hello_xr_metal():
    """hello_xr with Metal, through a whole round of head movements."""
    r = Run("hello_xr_metal").hello("Metal")
    said = whole_round(r)
    r.used_metal()
    return "Metal; " + said


@case(WINDOW)
def hello_xr_metal_unplugged():
    """The headset is unplugged while hello_xr runs with Metal."""
    r = Run("hello_xr_metal_unplugged", "unplug_at=3300").hello("Metal")
    time.sleep(8)
    need(r.process.poll() is None, "it ended with the headset")
    r.key()
    r.wait(12)
    r.used_metal()
    return "Metal; " + stays_still(r)


@case(WINDOW)
def hello_xr_metal_key():
    """hello_xr with Metal: Ctrl-C to it does nothing, a key on its input stops it, as with Vulkan."""
    r = Run("hello_xr_metal_key").hello("Metal")
    said = only_a_key(r)
    r.used_metal()
    return "Metal; " + said


# ---- through the scripts: hello_xr is a small wrapper that puts the fake headset in place, as macOS takes DYLD_LIBRARY_PATH
# away from everything started through /bin/bash. ioreg and screencapture are stand-ins too: no real headset, no pictures.


class ScriptRun(Run):
    def script(self, argv, on_usb=True, wrapper_env="", manifest=None):
        tools = os.path.join(self.dir, "bin")
        os.makedirs(tools)
        ioreg = '"idVendor" = 1356\n"idProduct" = 3294' if on_usb else '"idVendor" = 1356\n"idProduct" = 1'
        exports = "".join("export %s='%s'\n" % kv for kv in self.fake.items())
        for name, text in {
            "ioreg": "cat <<'END'\n%s\nEND\n" % ioreg,
            "screencapture": "exit 1\n",
            "hello_xr": "%s%s\nexec '%s' \"$@\"\n" % (exports, wrapper_env, args.hello_xr),
        }.items():
            with open(os.path.join(tools, name), "w") as f:
                f.write("#!/bin/bash\n" + text)
            os.chmod(os.path.join(tools, name), 0o755)
        self.env["PATH"] = tools + ":" + self.env["PATH"]
        self.evidence = os.path.join(self.dir, "evidence")
        argv = argv + ["--sample-secs", "2", "--evidence", self.evidence, "--runtime-json", manifest or args.manifest,
                       "--hello-xr", os.path.join(tools, "hello_xr")]  # fmt: skip
        return self.start([os.path.join(ROOT, "macos", argv[0])] + argv[1:], fake=False, stdin=subprocess.DEVNULL)

    def read(self):
        with open(os.path.join(self.dir, "app.log"), errors="replace") as f:
            self.said = f.read()
        self.log = ""
        if os.path.exists(os.path.join(self.evidence, "hello-xr.log")):
            with open(os.path.join(self.evidence, "hello-xr.log"), errors="replace") as f:
                self.log = f.read()
            self.usb = Recording(self.fake["PSVR2_FAKE_HEADSET_LOG"])
            self.usb.check_requests(usb2="usb2=" in self.fake["PSVR2_FAKE_HEADSET"])

    def says(self, text):
        need(text in self.said, "the script doesn't say: " + text)

    def no_serial(self):
        found = subprocess.run(["grep", "-rl", "FAKESERIAL", self.evidence, os.path.join(self.dir, "app.log")],
                               stdout=subprocess.PIPE, text=True).stdout  # fmt: skip
        need(not found, "the serial number is in " + found)

    def driver(self):
        self.has("Using builder psvr2: PlayStation VR 2", "head: PS VR2 HMD (SERIAL-HIDDEN)")
        self.no_serial()
        self.gave_all_back()
        self.told_to_stop()


@case()
def scripts_without_headset():
    """--headset real with no headset on USB: they say so, start nothing and never take the simulated one."""
    for script in ("run-hello-xr.sh", "run-on-display.sh"):
        r = ScriptRun("scripts_without_headset").script([script, "--headset", "real", "--seconds", "4"]
                                                        + (["--display-id", "1"] if "display" in script else []), on_usb=False)  # fmt: skip
        r.wait(10)
        need(r.code == 3 and not r.log, "%s: exit code %d, or hello_xr was started" % (script, r.code))
        r.says("NO HEADSET")
        r = ScriptRun("scripts_without_headset").script([script, "--headset", "maybe"]).wait(10)
        need(r.code == 64, "%s took --headset maybe" % script)
    return "both stop with exit code 3 and say why"


@case()
def scripts_refuse_metal():
    """--graphics metal with a hello_xr or a runtime without Metal, and an unknown value: refused, nothing started."""
    for script in ("run-hello-xr.sh", "run-on-display.sh"):
        r = ScriptRun("scripts_refuse_metal").script([script, "--graphics", "metal"]).wait(10)
        need(r.code == 1 and not r.log, "%s: exit code %d, or hello_xr was started" % (script, r.code))
        r.says("NO METAL IN HELLO_XR")
        r = ScriptRun("scripts_refuse_metal")
        manifest = os.path.join(r.dir, "no-metal.json")
        with open(manifest, "w") as f:
            json.dump({"runtime": {"library_path": "./view-only.dylib"}}, f)
        shutil.copy(os.path.join(BUILD, "view_layer.dylib"), os.path.join(r.dir, "view-only.dylib"))
        r.script([script, "--graphics", "metal"], manifest=manifest).wait(10)
        need(r.code == 1 and not r.log, "%s: exit code %d, or hello_xr was started" % (script, r.code))
        r.says("NO METAL IN THE RUNTIME")
        r = ScriptRun("scripts_refuse_metal").script([script, "--graphics", "opengl"]).wait(10)
        need(r.code == 64 and not r.log, "%s took --graphics opengl" % script)
    return "both stop with exit code 1 and say what was built without Metal; an unknown value gives 64"


@case(WINDOW)
def script_headset_vanished():
    """The headset leaves between the script's look and the driver's."""
    r = ScriptRun("script_headset_vanished", "absent=1").script(["run-hello-xr.sh", "--headset", "real", "--seconds", "8"]).wait(30)
    need(r.code == 1 and "Simulated HMD" not in r.log, "exit code %d, or the simulated headset" % r.code)
    r.says("RESULT: FAIL, the real headset was asked for")
    r.says("No PS VR2 headset on USB")
    return "stops with a FAIL that says there is no headset on USB"


@case(WINDOW)
def script_simulated_instead():
    """A runtime that takes the simulated headset all the same, as one built before SIMULATED_ENABLE=0 meant something."""
    r = ScriptRun("script_simulated_instead", "absent=1").script(
        ["run-hello-xr.sh", "--headset", "real", "--seconds", "8"], wrapper_env="unset SIMULATED_ENABLE").wait(30)  # fmt: skip
    need(r.code == 1 and "Simulated HMD" in r.log, "exit code %d" % r.code)
    r.says("NOT the PS VR2 driver (the runtime used: legacy)")
    r.says("RESULT: FAIL, the real headset was asked for")
    return "the script sees it in the log, stops the app and says FAIL"


@case(WINDOW)
def script_window():
    r = ScriptRun("script_window").script(["run-hello-xr.sh", "--headset", "real", "--seconds", "6"]).wait(40)
    need(r.code == 0, "exit code %d: %s" % (r.code, r.said[-300:]))
    r.says("RESULT: PASS (the PS VR2 driver ran")
    r.driver()
    return "PASS with the driver; headset stopped in order; no serial number in the evidence"


@case(WINDOW)
def script_window_metal():
    r = ScriptRun("script_window_metal", env={"XRT_LOG": "info"}).script(
        ["run-hello-xr.sh", "--headset", "real", "--graphics", "metal", "--seconds", "6"],
        wrapper_env="# the hello_xr below has XR_KHR_metal_enable: the script looks for that in this file").wait(40)  # fmt: skip
    need(r.code == 0, "exit code %d: %s" % (r.code, r.said[-300:]))
    r.says("RESULT: PASS (the PS VR2 driver ran")
    r.driver()
    r.used_metal()
    return "Metal; PASS with the driver; headset stopped in order; no serial number in the evidence"


@case(WINDOW)
def script_ctrl_c():
    r = ScriptRun("script_ctrl_c").script(["run-hello-xr.sh", "--headset", "real", "--seconds", "15"])
    time.sleep(6)
    r.process.send_signal(signal.SIGINT)
    r.wait(20)
    need(r.code == 130, "exit code %d" % r.code)
    r.driver()
    return "the headset is stopped in order before the script ends"


@case(WINDOW)
def script_full_screen_no_position():
    """run-on-display.sh with a headset that sends no head position."""
    r = ScriptRun("script_full_screen_no_position", "slam_from=100000000").script(
        ["run-on-display.sh", "--headset", "real", "--seconds", "6"]).wait(40)  # fmt: skip
    need(r.code == 1, "exit code %d" % r.code)
    r.says("RESULT: FAIL, the headset sent no head position")
    r.driver()
    return "says that nothing was drawn and why; headset stopped in order"


@case(WINDOW)
def script_full_screen():
    r = ScriptRun("script_full_screen").script(["run-on-display.sh", "--headset", "real", "--seconds", "6"]).wait(40)
    need(r.code == 0, "exit code %d: %s" % (r.code, r.said[-300:]))
    r.says("RESULT: PASS (the PS VR2 driver ran, full screen")
    r.driver()
    return "PASS with the driver, on the Mac's own display"


@case(WINDOW)
def script_full_screen_vr():
    """run-on-display.sh as a VR rung of headset-day.sh starts it, but in the mode of the Mac's own display."""
    r = ScriptRun("script_full_screen_vr").script(
        ["run-on-display.sh", "--headset", "real", "--no-flat", "--refresh-hz", "60", "--seconds", "6"]).wait(40)  # fmt: skip
    need(r.code == 0, "exit code %d: %s" % (r.code, r.said[-300:]))
    r.says("RESULT: PASS (the PS VR2 driver ran, full screen")
    r.says("60 Hz, what the PS VR2 driver times its frames for")
    need("lens distortion off" not in r.log, "the lens correction is off")
    r.driver()
    return "PASS with the driver and the lens correction, on the Mac's own display"


@case(WINDOW)
def script_default():
    """Without the option: the simulated headset as ever, and a real one is left alone."""
    r = ScriptRun("script_default").script(["run-hello-xr.sh", "--seconds", "4"]).wait(30)
    need(r.code == 0, "exit code %d: %s" % (r.code, r.said[-300:]))
    r.says("simulated HMD; not headset success)")
    r.has("Using builder simulated")
    need(not r.usb.of("open") and not r.usb.of("control"), "the headset was opened")
    return "the simulated headset, PASS as before"


# ---------------------------------------------------------------------------------------------------------------------
# macos/headset-day.sh (WP-21): the real kit and the real run-on-display.sh, with stand-ins for everything that would touch a
# display or a headset. No display's mode is changed, and nothing is asked of USB.

VR = "4000x2040@"
FLAT = "1920x1080@60"

FAKE_DISPLAYS = r"""
d=$DAY_DIR; mode=$(cat "$d/mode")
show() { echo "${1%@*} @ ${1#*@} Hz"; }
case "$1" in
list)
	echo "Display 1 (built-in), main screen"; echo "  current: 2408x1506 @ 60 Hz"; echo "   * 2408x1506 @ 60 Hz"
	echo "Display 2 (external), vendor 0x4DD9"; echo "  current: $(show "$mode")"
	for m in $DAY_MODES; do [ "$m" = "$mode" ] && echo "   * $(show "$m")" || echo "     $(show "$m")"; done ;;
set)
	echo "set $3" >>"$d/calls"
	case " $DAY_MODES " in *" $3 "*) ;; *) exit 4 ;; esac
	echo "$mode" >"$d/saved"
	case " $DAY_REFUSED " in
	*" $3=5 "*) echo "CoreGraphics error" >&2; exit 5 ;;
	*" $3=7 "*) echo 1920x1080@120 >"$d/mode"; echo "WARNING: did not stick" >&2; exit 7 ;;
	esac
	echo "$3" >"$d/mode"; echo "display $2 set to $(show "$3")"; echo "actual mode after set: $(show "$3")" ;;
restore) echo restore >>"$d/calls"; cp "$d/saved" "$d/mode" ;;
esac
"""

# Says what the runtime with the PS VR2 driver would say, for as long as it runs. XR_KHR_metal_enable: the scripts look for that.
FAKE_HELLO = r"""
mode=$(cat "$DAY_DIR/mode")
echo "hello $mode $2 flat=$XRT_MACOS_FLAT simulated=$SIMULATED_ENABLE refresh=${PSVR2_REFRESH_HZ:-none}${PSVR2_MACOS_PANEL_SIZE:+ size=$PSVR2_MACOS_PANEL_SIZE}" >>"$DAY_DIR/calls"
if [ "$SIMULATED_ENABLE" = 0 ]; then
	echo "Using builder psvr2: PlayStation VR 2"; echo "head: PS VR2 HMD (FAKESERIAL)"
	case " $DAY_GREY " in *" $mode "*) ;; *) echo "first head-tracking (SLAM) pose" ;; esac
fi
echo "macOS display 2 mode: ${mode%@*} @ ${mode#*@} Hz; window extent ${mode%@*}"
echo "W,1000000000" >"$XRT_COMPOSITOR_FRAME_LOG"; echo "W,2000000000" >>"$XRT_COMPOSITOR_FRAME_LOG"
read -r -n 1 _
echo "USB shutdown: every interface released"; echo "hello ended" >>"$DAY_DIR/calls"
"""


class Day:
    """One run of the kit. modes: what macOS "offers"; refused: mode=exit code of `displays set`; grey: no head position there."""

    def __init__(self, case_name, options="--real-driver", answers="", modes="", refused="", grey="", port=True, on_usb=True, wait=True, speed="", from_app=False):
        with LOCK:
            Day.count = getattr(Day, "count", 0) + 1
            self.dir = os.path.join(LOGS, case_name, "day-%d" % Day.count)
        shutil.rmtree(self.dir, ignore_errors=True)
        bin_dir, macos = os.path.join(self.dir, "bin"), os.path.join(self.dir, "macos")
        port_says = "Headset (054c:0cde) on USB: " + ("present" if port else "absent")
        for path, text in {
            os.path.join(macos, "tools/port-state.sh"): "echo '%s'\n" % port_says,
            os.path.join(macos, "tools/displays/build/displays"): FAKE_DISPLAYS,
            os.path.join(macos, "tools/psvr2_probe/build/psvr2_probe"): "echo probe >>\"$DAY_DIR/calls\"\n",
            os.path.join(bin_dir, "ioreg"): "echo '\"idVendor\" = 1356'; echo '\"idProduct\" = %d'\n" % (3294 if on_usb else 1),
            os.path.join(bin_dir, "system_profiler"): "[ $1 = SPUSBHostDataType ] && printf 'Vendor ID: 0x054c\\nLink Speed: %s\\n'\n" % speed if speed else "",
            os.path.join(bin_dir, "pgrep"): "exit 1\n",
            os.path.join(bin_dir, "screencapture"): "exit 1\n",
            os.path.join(bin_dir, "hello_xr"): FAKE_HELLO,
        }.items():
            os.makedirs(os.path.dirname(path), exist_ok=True)
            with open(path, "w") as f:
                f.write("#!/bin/bash\n# XR_KHR_metal_enable\n" + text)
            os.chmod(path, 0o755)
        for script in ("headset-day.sh", "run-on-display.sh"):
            shutil.copy(os.path.join(ROOT, "macos", script), macos)
        self.first_mode = "1920x1080@50"
        with open(os.path.join(self.dir, "mode"), "w") as f:
            f.write(self.first_mode + "\n")
        with open(os.path.join(self.dir, "runtime.json"), "w") as f:
            json.dump({"runtime": {"library_path": "./bin/hello_xr"}}, f)
        env = dict(os.environ, PATH=bin_dir + ":" + os.environ["PATH"], DAY_DIR=self.dir, DAY_REFUSED=refused, DAY_GREY=grey,
                   DAY_MODES=" ".join([self.first_mode, "1920x1080@120", FLAT] + modes.split()),
                   XR_RUNTIME_JSON=os.path.join(self.dir, "runtime.json"), HELLO_XR_BIN=os.path.join(bin_dir, "hello_xr"))  # fmt: skip
        for name in [n for n in env if n.startswith("PSVR2_")]:
            del env[name]
        kit = "headset-day.sh"
        if from_app:  # as the app's window starts it (WP-25); its log goes into the home folder
            kit = "app/run-headset-day.sh"
            os.makedirs(os.path.join(macos, "app"))
            for script in ("run-headset-day.sh", "common.sh"):
                shutil.copy(os.path.join(ROOT, "macos/app", script), os.path.join(macos, "app"))
            env["HOME"] = self.dir
        self.process = subprocess.Popen([os.path.join(macos, kit), "--hello-seconds", "1", "--probe-seconds", "1"] + options.split(),
                                        stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, env=env)  # fmt: skip
        self.answers = answers
        if wait:
            self.finish()

    def finish(self):
        try:
            self.said = self.process.communicate(self.answers, timeout=100)[0]
        except subprocess.TimeoutExpired:
            self.process.kill()
            raise Failed("the kit didn't end")
        self.code = self.process.returncode
        with open(os.path.join(self.dir, "said.log"), "w") as f:
            f.write(self.said or "")
        self.calls = self.lines("calls")
        self.mode = self.lines("mode")[0]
        runs = os.path.join(self.dir, ".refs/headset-day")
        run = os.path.join(runs, os.listdir(runs)[0]) if os.path.isdir(runs) else self.dir
        self.status = open(os.path.join(run, "status.txt")).read() if run != self.dir else ""

    def lines(self, name):
        path = os.path.join(self.dir, name)
        return open(path).read().splitlines() if os.path.exists(path) else []

    def expect(self, code, status, calls, *says):
        """The exit code, the state of every rung and step in order, and everything that was started, in order."""
        got = re.findall(r"^(?:step|rung VR) (\d+)(?: Hz|x\d+)?: (.*?) +—", self.status, re.M)
        need(self.code == code, "exit code %d, not %d; %s" % (self.code, code, self.dir))
        need(" ".join("%s:%s" % (n, s.replace(" ", "-")) for n, s in got) == status, "the steps were %s; %s" % (got, self.dir))
        want = [c.strip() for c in calls.split(";") if c.strip()]
        need([c for c in self.calls if c != "hello ended"] == want, "it started %s; %s" % (self.calls, self.dir))
        started = sum(c.startswith("hello ") and c != "hello ended" for c in self.calls)
        need(self.calls.count("hello ended") == started, "hello_xr was left running or killed; " + self.dir)
        for text in says:
            need(text in self.said, "it doesn't say: %s; %s" % (text, self.dir))


def vr(hz, graphics="Vulkan2", size=VR):
    mode = size + hz
    return "set %s; hello %s %s flat=0 simulated=0 refresh=%s size=%s; restore; " % (mode, mode, graphics, hz, size[:-1])


# The 1080p rung with the real driver, which has to time its frames for 60 Hz.
FLAT_STEPS = "3:OK 4:OK 5:OK 6:OK 7:OK"
FLAT_SIMULATED = "set %s; probe; hello %s Vulkan2 flat=1 simulated=1 refresh=none; " % (FLAT, FLAT)
FLAT_CALLS = FLAT_SIMULATED + "hello %s Vulkan2 flat=1 simulated=0 refresh=60" % FLAT
BOTH = "4000x2040@89.91 4000x2040@119.88"
SMALL = "3200x1632@"
SMALLEST = "2000x1020@"
NO_SMALL = "3200:NOT-OFFERED 2000:NOT-OFFERED "


@case()
def day_90_works():
    """headset-day.sh: 90 Hz is offered, runs, and the owner sees it."""
    d = Day("day_90_works", answers="what\ny\nboth eyes, stays in place\n", modes=BOTH + " 4000x2040@60")
    d.expect(0, "1:OK 2:OK 90:OK 5:OK", vr("89.91") + "probe", "Please type y or n.", "Report it as 'VR at 90 Hz'")
    need("saw a picture: both eyes, stays in place" in d.status and d.mode == d.first_mode, "the answer or the earlier mode is lost")
    d = Day("day_90_works", "--real-driver --diagnose", "y\n", BOTH)
    d.expect(0, "1:OK 2:OK 90:OK 5:OK", vr("89.91") + "probe", "every step was OK")
    return "VR at 90 Hz, both eyes, lens correction on, real driver; the flat steps are left out, the earlier mode is back"


@case()
def day_usb2():
    """headset-day.sh: the headset at 12 Mbit/s, in the Mac's USB 2 port."""
    d = Day("day_usb2", answers="y\n\n", modes=BOTH, speed="12 Mb/s")
    d.expect(0, "1:OK 2:OK 90:OK 5:OK", vr("89.91") + "probe", "NOT a reason to stop", "On USB 2 (step 1)", "Charge it first")
    d = Day("day_usb2", answers="y\n\n", modes=BOTH, speed="5 Gb/s")
    d.expect(0, "1:OK 2:OK 90:OK 5:OK", vr("89.91") + "probe", "5 Gb/s")
    need("NOT a reason to stop" not in d.said and "On USB 2 (step 1)" not in d.said, "5 Gb/s was taken for USB 2")
    return "says what is missing, that it is expected, and goes on; nothing of it at 5 Gb/s"


@case()
def day_90_metal():
    """headset-day.sh: step 8 runs in the mode of the VR rung that worked."""
    d = Day("day_90_metal", "--real-driver --graphics metal", "y\n\n", BOTH)
    d.expect(0, "1:OK 2:OK 90:OK 5:OK 8:OK", vr("89.91") + "probe; " + vr("89.91", "Metal"), "'VR at 90 Hz, Metal'")
    return "Metal in the same mode, with the same settings"


@case()
def day_90_not_set():
    """headset-day.sh: 90 Hz is offered, but macOS refuses it, or takes another mode instead."""
    d = Day("day_90_not_set", modes=BOTH, refused=VR + "89.91=5")
    d.expect(0, "1:OK 2:OK 90:FAILED 60:NOT-OFFERED " + NO_SMALL + FLAT_STEPS, "set %s89.91; %s" % (VR, FLAT_CALLS),
             "could not be set (displays exit 5)", "It is not VR")  # fmt: skip
    d = Day("day_90_not_set", answers="y\n", modes=BOTH + " 4000x2040@60", refused=VR + "89.91=7")
    d.expect(0, "1:OK 2:OK 90:FAILED 60:OK 5:OK", "set %s89.91; restore; %sprobe" % (VR, vr("60")), "displays exit 7")
    need(d.mode == d.first_mode, "the display was left at " + d.mode)
    return "says why and goes on to 60 Hz, or to 1080p when 60 isn't offered; the earlier mode is back"


@case()
def day_60():
    """headset-day.sh: 90 Hz is not offered, 60 Hz is."""
    d = Day("day_60", answers="yes\n", modes="4000x2040@60 4000x2040@119.88")
    d.expect(0, "1:OK 2:OK 90:NOT-OFFERED 60:OK 5:OK", vr("60") + "probe", "only at 60, 119.88 Hz", "Report it as 'VR at 60 Hz'")
    return "says at which rates macOS offers the size, runs 60 Hz with the driver timed for it"


@case()
def day_smaller():
    """headset-day.sh: 4000x2040 is not offered, or shows nothing; a smaller size at 90 Hz is offered."""
    d = Day("day_smaller", "--real-driver --graphics metal", "y\n\n", modes=SMALL + "89.91 " + SMALLEST + "89.91")
    d.expect(0, "1:OK 2:OK 90:NOT-OFFERED 60:NOT-OFFERED 3200:OK 5:OK 8:OK", vr("89.91", size=SMALL) + "probe; " + vr("89.91", "Metal", SMALL),
             "Report it as 'VR at 90 Hz in 3200x1632'.", "--panel-size 3200x1632")  # fmt: skip
    need(d.mode == d.first_mode, "the display was left at " + d.mode)
    d = Day("day_smaller", answers="n\n\nn\n\ny\n\n", modes=BOTH + " " + SMALL + "89.91 " + SMALLEST + "89.91")
    d.expect(0, "1:OK 2:OK 90:NO-PICTURE 60:NOT-OFFERED 3200:NO-PICTURE 2000:OK 5:OK",
             vr("89.91") + vr("89.91", size=SMALL) + vr("89.91", size=SMALLEST) + "probe", "'VR at 90 Hz in 2000x1020'")  # fmt: skip
    d = Day("day_smaller", modes=SMALL + "60 " + SMALLEST + "90")
    d.expect(0, "1:OK 2:OK 90:NOT-OFFERED 60:NOT-OFFERED 3200:NOT-OFFERED 2000:RAN,-NOT-CONFIRMED 5:OK", vr("90", size=SMALLEST) + "probe",
             "offers 3200x1632 only at 60 Hz", "--start-at 1080")  # fmt: skip
    return "sets the size, tells the driver, puts the mode back; 3200x1632 before 2000x1020, both before flat 1080p"


@case()
def day_smaller_not_offered():
    """headset-day.sh: macOS doesn't list the smaller sizes."""
    d = Day("day_smaller_not_offered", "--real-driver --only 3200", modes=BOTH)
    d.expect(19, "1:OK 2:OK 3200:NOT-OFFERED", "", "macOS must be given that mode", "BetterDisplay's EDID override, which needs the owner's yes",
             "The kit installs nothing")  # fmt: skip
    d = Day("day_smaller_not_offered", "--real-driver --start-at 3200", modes=BOTH)
    d.expect(0, "1:OK 2:OK " + NO_SMALL + FLAT_STEPS, FLAT_CALLS, "does not offer 2000x1020 at any rate", "it may stay dark")
    return "says what is missing and who has to agree, and goes on to flat 1080p"


@case()
def day_only_1080_offered():
    d = Day("day_only_1080_offered")
    d.expect(0, "1:OK 2:OK 90:NOT-OFFERED 60:NOT-OFFERED " + NO_SMALL + FLAT_STEPS, FLAT_CALLS, "does not offer 4000x2040 at any rate",
             "The headset does not advertise 60 Hz", "Report it as 'flat 1080p with head tracking'")  # fmt: skip
    need("Report it as 'VR" not in d.said, "flat 1080p was called VR")
    return "flat 1080p as before, and never called VR"


@case()
def day_no_picture():
    """headset-day.sh: the runs work, but the owner sees nothing."""
    d = Day("day_no_picture", answers="n\nblack\nn\n\n", modes=BOTH + " 4000x2040@60")
    d.expect(0, "1:OK 2:OK 90:NO-PICTURE 60:NO-PICTURE " + NO_SMALL + FLAT_STEPS, vr("89.91") + vr("60") + FLAT_CALLS, "saw no picture: black")
    return "each no leads to the next rung, down to flat 1080p"


@case()
def day_no_answer():
    """headset-day.sh: nobody answers, and a headset that sends no head position."""
    d = Day("day_no_answer", modes=BOTH)
    d.expect(0, "1:OK 2:OK 90:RAN,-NOT-CONFIRMED 5:OK", vr("89.91") + "probe", "does not count as seen", "--start-at 60")
    need("Report it as" not in d.said, "a picture nobody saw was called one")
    d = Day("day_no_answer", modes=BOTH, grey=VR + "89.91")
    d.expect(0, "1:OK 2:OK 90:FAILED 60:NOT-OFFERED " + NO_SMALL + FLAT_STEPS, vr("89.91") + FLAT_CALLS, "FAILED: the headset sent no head position")
    return "no answer: not counted as seen; no head position: says so and goes on"


@case()
def day_no_headset():
    """headset-day.sh: no headset at all, and one that leaves USB after step 1."""
    d = Day("day_no_headset", port=False, modes=BOTH)
    d.expect(11, "1:MISSING", "", "no sign of the headset on any port")
    d = Day("day_no_headset", on_usb=False, modes=BOTH)
    d.expect(17, "1:OK 2:OK 90:FAILED 60:NOT-OFFERED " + NO_SMALL + "3:OK 4:OK 5:OK 6:OK 7:MISSING", FLAT_SIMULATED, "FAILED: the headset is not on USB")
    return "stops at step 1; without USB the driver is not started and no VR mode is set"


@case()
def day_without_real_driver():
    """headset-day.sh: without --real-driver no VR rung runs, whatever macOS offers."""
    d = Day("day_without_real_driver", "", modes=BOTH + " 4000x2040@60")
    d.expect(0, "1:OK 2:OK 90:SKIPPED 60:SKIPPED 3200:SKIPPED 2000:SKIPPED 3:OK 4:OK 5:OK 6:OK", FLAT_SIMULATED, "run the kit again with --real-driver")
    d = Day("day_without_real_driver", "--only 90", modes=BOTH)
    d.expect(19, "1:OK 2:OK 90:SKIPPED", "", "--real-driver was not given")
    return "all VR rungs are skipped and say why; the steps with the simulated head as before"


@case()
def day_choose_rung():
    """headset-day.sh: --start-at and --only."""
    offered = BOTH + " 4000x2040@60"
    Day("day_choose_rung", "--real-driver --start-at 60", "y\n", offered).expect(0, "1:OK 2:OK 60:OK 5:OK", vr("60") + "probe")
    Day("day_choose_rung", "--real-driver --start-at 1080", "", offered).expect(0, "1:OK 2:OK " + FLAT_STEPS, FLAT_CALLS)
    Day("day_choose_rung", "--real-driver --only 90", "n\n", offered).expect(19, "1:OK 2:OK 90:NO-PICTURE", vr("89.91"))
    small = SMALL + "89.91 " + SMALLEST + "89.91 " + offered
    Day("day_choose_rung", "--real-driver --only 2000", "y\n", small).expect(0, "1:OK 2:OK 2000:OK 5:OK", vr("89.91", size=SMALLEST) + "probe")
    for options in ("--start-at 75", "--only", "--only flat"):
        Day("day_choose_rung", options).expect(2, "", "")
    return "each begins where it should; --only stops with 19; an unknown rung gives 2"


@case()
def day_ctrl_c():
    """headset-day.sh: stopped in the middle of a VR run."""
    d = Day("day_ctrl_c", "--real-driver --hello-seconds 60", modes=BOTH, wait=False)
    for _ in range(200):
        if any(c.startswith("hello") for c in d.lines("calls")):
            break
        time.sleep(0.1)
    time.sleep(1)
    d.process.send_signal(signal.SIGINT)
    d.finish()
    need(d.code == 130 and d.mode == d.first_mode, "exit code %d, the display is at %s" % (d.code, d.mode))
    need(d.calls[-2:] == ["hello ended", "restore"], "it ended with %s" % d.calls)
    return "hello_xr is stopped in order, then the earlier mode is put back"


class AppDay(Day):
    """The same run, started as the app's window does: what the kit says is in a file, the answers go in one at a time."""

    def __init__(self, case_name, options, modes=BOTH):
        super().__init__(case_name, options, modes=modes, wait=False, from_app=True)
        self.log = self.process.stdout.readline().strip()
        need(self.log.startswith(self.dir), "the first line isn't the log: " + self.log)

    def wait_for(self, what, calls=False):
        for _ in range(600):
            if what in ("\n".join(self.lines("calls")) if calls else open(self.log).read()):
                return
            time.sleep(0.1)
        self.process.stdin.close()
        raise Failed("waited for %s in vain; %s" % (what, self.dir))

    def answer(self, question, text):
        self.wait_for(question)
        self.process.stdin.write(text + "\n")
        self.process.stdin.flush()

    def finish(self):
        self.answers = None
        try:
            self.process.wait(100)  # with its input still open: closing it would stop the run
        except subprocess.TimeoutExpired:
            pass
        super().finish()
        self.said = open(self.log).read()


@case()
def day_from_app():
    """run-headset-day.sh: the app's window starts the kit and answers its questions."""
    d = AppDay("day_from_app", "--real-driver")
    d.answer("QUESTION: did you see the cubes", "y")
    d.answer("What did you see? One line", "  'left' eye $(only) \\ é")
    d.finish()
    d.expect(0, "1:OK 2:OK 90:OK 5:OK", vr("89.91") + "probe", "seen by its wearer")
    need("saw a picture: 'left' eye $(only) \\ é" in d.status, "the words are: " + d.status)
    d = AppDay("day_from_app", "--real-driver --only 90")
    d.answer("QUESTION: did you see the cubes", "n")
    d.answer("What did you see? One line", "")
    d.finish()
    d.expect(19, "1:OK 2:OK 90:NO-PICTURE", vr("89.91"))
    return "yes, no, and words with every kind of character arrive; exit codes 0 and 19 come back"


@case()
def day_app_gone():
    """run-headset-day.sh: stopped by the window, or the app is gone: its end of the pipe closes, whatever the reason."""
    for options, modes, moment, calls in (
        ("--real-driver --hello-seconds 60", BOTH, "hello 4000", True),
        ("--real-driver", BOTH, "QUESTION: did you see the cubes", False),
        ("--real-driver", BOTH, "What did you see? One line", False),
        ("--start-at 1080 --hello-seconds 60", "", "hello 1920", True),
    ):
        d = AppDay("day_app_gone", options, modes)
        if moment.startswith("What"):
            d.answer("QUESTION: did you see the cubes", "y")
        d.wait_for(moment, calls)
        time.sleep(1)
        # Nobody reads what it says any more, as after a crash of the app.
        d.process.stdin.close()
        d.process.stdout.close()
        d.process.stdin = d.process.stdout = None
        began = time.time()
        d.finish()
        where = "%s, at %s; %s" % (options, moment, d.dir)
        need(d.code == 143, "exit code %d: %s" % (d.code, where))
        need(d.mode == d.first_mode, "the display is at %s: %s" % (d.mode, where))
        need(d.calls[-2:] == ["hello ended", "restore"], "it ended with %s: %s" % (d.calls, where))
        need(time.time() - began < 30, "it took too long: " + where)
        left = subprocess.run(["pgrep", "-f", d.dir + "/"], capture_output=True, text=True).stdout.split()
        need(not left, "still there: %s: %s" % (left, where))
    return "in a run, at both questions and in flat 1080p: hello_xr ends, then the earlier mode is put back"


# ---------------------------------------------------------------------------------------------------------------------


def run_case(name):
    began = time.time()
    try:
        return name, True, CASES[name](), time.time() - began
    except Failed as e:
        return name, False, str(e), time.time() - began
    except Exception as e:  # a test that breaks is a failure of its case only
        return name, False, "%s: %s" % (type(e).__name__, e), time.time() - began
    finally:
        if name == "normal":
            NORMAL_DONE.set()


def main():
    global args
    common = subprocess.check_output(["git", "-C", ROOT, "rev-parse", "--path-format=absolute", "--git-common-dir"], text=True)
    beside = os.path.dirname(os.path.dirname(common.strip()))
    p = argparse.ArgumentParser()
    p.add_argument("--build-dir", default=os.path.join(ROOT, "build-macos-metal"))
    p.add_argument("--hello-xr", default=os.path.join(beside, "openxr-sdk-source/build/src/tests/hello_xr/hello_xr"))
    p.add_argument("--no-window", action="store_true")
    p.add_argument("--list", action="store_true")
    p.add_argument("--check-hands", nargs=2, metavar=("HANDS", "USB"), help="two recordings, for macos/tests/service")
    p.add_argument("cases", nargs="*")
    args = p.parse_args()
    if args.list:
        for name, f in CASES.items():
            print("%-30s %s" % (name, (f.__doc__ or "").strip()))
        return 0
    if args.check_hands:
        try:
            hands = Hands(*args.check_hands, [0, 0, 0])  # the service puts an app's space where the head is
            # The first seconds: the other one's lights are being timed, and the head looks away.
            print("; ".join([hands.check("L", 10, 0.5, 8), hands.check("R", 10, 1.0, 8)]))
        except Failed as e:
            print(e)
            return 1
        return 0
    args.build_dir = os.path.abspath(args.build_dir)
    args.runtime = os.path.join(args.build_dir, "src/xrt/targets/openxr/libopenxr_monado.dylib")
    args.manifest = os.path.join(args.build_dir, "openxr_monado-dev.json")
    chosen = args.cases or [n for n in CASES if not (n in WINDOW and args.no_window)]
    for path in [args.runtime] + ([args.hello_xr] if set(chosen) & WINDOW else []):
        if not os.path.exists(path):
            print("not built: %s (see run-tests.sh)" % path, file=sys.stderr)
            return 2
    # DYLD_LIBRARY_PATH goes by the file's name: under another one the real library would be loaded, and a headset that is
    # plugged in would be used.
    linked = subprocess.check_output(["otool", "-L", args.runtime], text=True)
    for lib in ("libusb-1.0.0.dylib", "libhidapi.0.dylib"):
        if "/%s " % lib not in linked and (lib.startswith("libusb") or "libhidapi" in linked):
            print("the driver doesn't link %s: not run" % lib, file=sys.stderr)
            return 2
    unknown = [n for n in chosen if n not in CASES]
    if unknown:
        print("no such case: %s" % " ".join(unknown), file=sys.stderr)
        return 2
    os.makedirs(LOGS, exist_ok=True)

    print("SIMULATED: the real PS VR2 driver with a fake USB headset; no USB device is used.")
    began = time.time()
    failed = []

    def tell(result):
        name, ok, text, seconds = result
        print("%s %-30s %4.1f s  %s" % ("FAILED" if not ok else "fault " if name in FAULT else "ok    ", name, seconds, text), flush=True)
        if not ok:
            failed.append(name)

    if "normal" not in chosen and "slam_lost" in chosen:
        chosen.insert(0, "normal")
    window = [n for n in chosen if n in WINDOW]
    # hello_xr itself alone, so that nothing disturbs its timing; full screen alone too.
    alone = [n for n in window if n in ("hello_xr", "hello_xr_metal", "usb2_hello_xr") or "full_screen" in n]
    for names, at_once in (([n for n in chosen if n not in WINDOW], 7), ([n for n in window if n not in alone], 3), (alone, 1)):
        with concurrent.futures.ThreadPoolExecutor(at_once) as pool:
            for result in pool.map(run_case, names):
                tell(result)
    faults = [n for n in chosen if n in FAULT and n not in failed]
    print("%d of %d cases as expected in %.0f s, %d of them show a known fault of the driver; logs: %s" % (
        len(chosen) - len(failed), len(chosen), time.time() - began, len(faults), os.path.relpath(LOGS, ROOT)))  # fmt: skip
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
