#!/usr/bin/env python3
# Copyright 2026, Mehrab Kooner
# SPDX-License-Identifier: BSL-1.0
"""What is in the ready-made Linux download and under which licence: <package>/licenses, as windows/package.ps1 does for Windows.
Stops at a library, a crate or a part of Monado that comes without one.

  licenses.py <repository> <package> <vcpkg's share folder> <onnxruntime> <version> <cargo's home> <PipeWire's COPYING>
"""
import json
import os
import re
import shutil
import subprocess
import sys

REPO, PKG, SHARE, ORT, VERSION, CARGO, PIPEWIRE = sys.argv[1:]
OUT = os.path.join(PKG, "licenses")
LICENCE_FILE = re.compile(r"^(LICEN[CS]E|COPYING|NOTICE|UNLICENSE|COPYRIGHT)", re.I)
SOURCE = re.compile(r"\.(c|h|cpp|hpp|proto|comp|vert|frag|glsl|license)$")
notices = []


def read(path):
    with open(path, encoding="utf-8", errors="replace") as f:
        return f.read()


def write(rel, text):
    path = os.path.join(OUT, rel)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8") as f:
        f.write(text)


def walk(folder):
    for root, dirs, files in os.walk(folder):
        dirs.sort()
        yield from (os.path.join(root, f) for f in sorted(files))


def header(path):
    """(holders, licence) from the top of a source file."""
    lines = read(path).splitlines()[:40]
    who = [re.sub(r"^[\s/*#!;-]+|\s*\*/\s*$", "", l) for l in lines
           if re.search("copyright", l, re.I) and not re.search(r"copyright (notice|holder|owner)|SPDX-License", l, re.I)]
    m = re.search(r"SPDX-License-Identifier:\s*([A-Za-z0-9 .()+-]+)", "\n".join(lines))
    if m:
        return who, m.group(1).strip()
    return who, "Apache-2.0" if "Licensed under the Apache License, Version 2.0" in " ".join(lines) else ""


texts = {f[:-4]: read(os.path.join(REPO, "monado/LICENSES", f)).strip() for f in os.listdir(os.path.join(REPO, "monado/LICENSES")) if f.endswith(".txt")}
shutil.copytree(os.path.join(REPO, "monado/LICENSES"), os.path.join(OUT, "monado"))
write("PSVR2-DriverKit.txt", read(os.path.join(REPO, "LICENSE")))
notices += [("PSVR2-DriverKit", VERSION, "BSL-1.0", "PSVR2-DriverKit.txt"), ("Monado", "", "BSL-1.0", "monado/BSL-1.0.txt")]

# Parts of Monado by others: their licence files, else the notices in the sources themselves.
other = ["Parts of Monado by others. Licences named without their text: see the files beside this one.\n"]
external = os.path.join(REPO, "monado/src/external")
for d in sorted(os.listdir(external)):
    folder = os.path.join(external, d)
    # Not in what we ship: tests, Android, a web page. metrics: Monado's own, and names no licence.
    if not os.path.isdir(folder) or d in ("Catch2", "android-jni-wrap", "jnipp", "mermaid", "metrics"):
        continue
    files = list(walk(folder))
    if not any(re.search(r"\.(c|h|cpp|hpp)$", f) for f in files):
        continue
    found, heads = False, {}
    for f in files:
        rel = os.path.relpath(f, external)
        if LICENCE_FILE.match(os.path.basename(f)):
            other.append(f"==== {rel}\n{read(f).strip()}\n")
            found = True
        elif SOURCE.search(f):
            who, licence = header(f)
            if licence:
                heads.setdefault(licence, set()).update(who)
    for licence, who in sorted(heads.items()):
        if who:
            other.append(f"==== {d}: {licence}\n" + "\n".join(sorted(who)) + "\n")
            found = True
    if not found:
        for f in files:
            m = re.search(r"^/\* LICENSE:.*?(?=\*/)", read(f), re.M | re.S)
            if m:
                other.append(f"==== {os.path.relpath(f, external)}\n{m.group(0)[2:].strip()}\n")
                found = True
    if not found:
        sys.exit(f"monado/src/external/{d} has no licence text or notice")
for f in walk(os.path.join(REPO, "monado/src/xrt")):
    if SOURCE.search(f) and not re.search(r"/targets/(android_common|openxr_android)/", f):
        who, licence = header(f)
        if licence and "BSL-1.0" not in licence:
            other.append(f"==== {os.path.relpath(f, os.path.join(REPO, 'monado/src/xrt'))}: {licence}\n" + "\n".join(who) + "\n")
write("monado/third-party.txt", "\n".join(other))
notices.append(("Monado's parts by others", "", "named with each", "monado/third-party.txt"))

assets = os.path.join(REPO, "launcher-gui/assets")
write("pictures.txt", "\n".join(f"==== {f[:-8]}\n{read(os.path.join(assets, f)).strip()}\n" for f in sorted(os.listdir(assets)) if f.endswith(".png.license")))
notices.append(("The app's pictures of the headset and the controllers", "", "CC-BY-SA-4.0, CC-BY-4.0", "pictures.txt"))
for f in ("LICENSE", "ThirdPartyNotices.txt"):
    write(f"onnxruntime/{f}", read(os.path.join(ORT, f)))
notices.append(("ONNX Runtime (Microsoft)", read(os.path.join(ORT, "VERSION_NUMBER")).strip(), "MIT", "onnxruntime/"))
write("openvr.txt", read(os.path.join(REPO, "monado/src/external/openvr_includes/LICENSE")))
notices.append(("OpenVR (Valve): kit/tools/libopenvr_api.so", "", "BSD-3-Clause", "openvr.txt"))
write("pipewire.txt", read(PIPEWIRE))
notices.append(("PipeWire: functions from its headers, in the SteamVR layer", "", "MIT", "pipewire.txt"))
notices.append(("MediaPipe hand models (Google)", "", "Apache-2.0", "../models/mediapipe/NOTICE"))
notices.append(("UmeTrack hand models (Meta)", "", "CC-BY-NC-4.0: not for commercial use", "../models/umetrack/NOTICE, LICENSE"))

for port in sorted(os.listdir(SHARE)):
    copyright_file = os.path.join(SHARE, port, "copyright")
    if port.startswith("vcpkg-") or not os.path.isfile(copyright_file):
        continue
    version, licence = "", "see the file"
    spdx = os.path.join(SHARE, port, "vcpkg.spdx.json")
    if os.path.isfile(spdx):
        info = next((p for p in json.loads(read(spdx)).get("packages", []) if p.get("name") == port), {})
        version = info.get("versionInfo", "")
        said = info.get("licenseConcluded", "")
        licence = said if said and said not in ("NOASSERTION", "LicenseRef-vcpkg-null") else licence
    write(f"libraries/{port}.txt", read(copyright_file))
    notices.append((port, version, licence, f"libraries/{port}.txt"))
for port in ("libusb", "opencv4", "ceres", "eigen3", "glog", "libjpeg-turbo"):
    if not os.path.isfile(os.path.join(OUT, f"libraries/{port}.txt")):
        sys.exit(f"{port} has no copyright file in {SHARE}")

# The app's crates.
tree = subprocess.run(["cargo", "tree", "--locked", "--manifest-path", os.path.join(REPO, "launcher-gui/Cargo.toml"), "--target", "x86_64-unknown-linux-gnu",
                       "-e", "normal", "--prefix", "none", "--format", "{p}|{l}"], capture_output=True, text=True, check=True).stdout
crates = sorted({(m.group(1), m.group(2), m.group(3)) for m in (re.match(r"^(\S+) v(\S+?)(?: \(.*?\))*\|(.*?)(?: \(\*\))?$", l) for l in tree.splitlines())
                 if m and m.group(1) != "psvr2-driverkit"})
if len(crates) < 20:
    sys.exit(f"cargo tree gave only {len(crates)} crates")
registry = os.path.join(CARGO, "registry/src")
lines, shared = [], set()
for name, version, licence in crates:
    if not licence:
        sys.exit(f"the crate {name} {version} names no licence")
    src = next((p for p in (os.path.join(registry, r, f"{name}-{version}") for r in os.listdir(registry)) if os.path.isdir(p)), None)
    if src is None:
        sys.exit(f"the sources of {name} {version} aren't in {registry}")
    lines.append(f"==== {name} {version}: {licence}")
    top = False
    for f in walk(src):
        folder = os.path.dirname(f)
        if LICENCE_FILE.match(os.path.basename(f)) or (f.endswith(".txt") and os.path.basename(folder) == "fonts"):
            lines += [f"---- {os.path.relpath(f, src)}", read(f).strip()]
            top = top or folder == src
    if not top:
        # No text for its code: who wrote it, and a licence it offers whose text is the same for everybody.
        take = next((l for l in ("Apache-2.0", "BSL-1.0", "CC0-1.0", "Zlib") if re.search(rf"\b{re.escape(l)}\b", licence)), None)
        if take is None:
            sys.exit(f"the crate {name} {version} has no licence text, and none is known for {licence}")
        toml = read(os.path.join(src, "Cargo.toml"))
        by = re.search(r"^authors\s*=\s*\[(.*?)\]", toml, re.M | re.S)
        where = re.search(r'^repository\s*=\s*"(.*?)"', toml, re.M)
        by = re.sub(r'[\s"]+', " ", by.group(1)).strip(", ") if by else ""
        lines.append(f"By: {by or 'its authors'}, {where.group(1) if where else ''}")
        lines.append(f"Used here under {take}, whose text is at the end of this file.")
        shared.add(take)
    lines.append("")
for l in sorted(shared):
    lines += [f"==== The text of {l}", texts[l], ""]
write("rust-crates.txt", "\n".join(lines))
notices.append((f"{len(crates)} Rust crates in the app", "", "; ".join(sorted({c[2] for c in crates})), "rust-crates.txt"))

head = [f"PSVR2-DriverKit {VERSION} for Linux: what is in it, and under which licence.", "",
        "libusb is under the LGPL 2.1 or later: it is a file of its own (libusb-1.0.so.0 in build/lib and beside the SteamVR driver), which you",
        "may replace with your own build. Its source: https://github.com/libusb/libusb/releases",
        "Hand tracking also uses two models by Mercury, which are not in this package: they are downloaded at the first start.", ""]
for what, version, licence, files in notices:
    head += [f"{what} {version}".strip(), f"    Licence: {licence}", f"    Text:    {files}"]
write("NOTICES.txt", "\n".join(head) + "\n")
print(f"{len(notices)} entries, {len(crates)} crates")
