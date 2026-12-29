#!/usr/bin/env python3
# Copyright 2026, PSVR2-DriverKit contributors
# SPDX-License-Identifier: BSL-1.0
"""package_licences.py PROJECT HOMEBREW DEPS KEGS VERSION OUT: the licences of all that is in the app, as windows/package.ps1 has them.

Stops at a library or crate without a licence text."""
import glob
import json
import os
import re
import shutil
import subprocess
import sys

root, brew, deps, kegs, version, out = sys.argv[1:]
NAMES = re.compile(r"^(LICEN[CS]E|COPYING|NOTICE|UNLICENSE|COPYRIGHT|ThirdPartyNotices)", re.I)
SOURCE = re.compile(r"\.(c|h|cc|cpp|hpp|m|mm|comp|vert|frag|glsl|proto|license)$")
notices = []
OURS = {"ceres-solver": "BSD-3-Clause", "glog": "BSD-3-Clause", "gflags": "BSD-3-Clause", "hidapi": "BSD-3-Clause", "libusb": "LGPL-2.1-or-later",
        "jpeg-turbo": "IJG AND BSD-3-Clause", "sdl2-compat": "Zlib", "sdl3": "Zlib", "vulkan-loader": "Apache-2.0", "opencv": "Apache-2.0",
        "onnxruntime": "MIT, and its parts' own"}  # fmt: skip


def read(path):
    return open(path, encoding="utf-8", errors="replace").read()


def write(name, text):
    path = os.path.join(out, name)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8") as f:
        f.write(text)


def files(folder):
    for d, dirs, names in os.walk(folder):
        dirs.sort()
        for n in sorted(names):
            yield os.path.join(d, n)


def header(path):
    """Who holds it, and its licence, as its first 40 lines say."""
    lines = read(path).splitlines()[:40]
    who = [re.sub(r"^[\s/*#!;-]+", "", x).strip() for x in lines if re.search("copyright", x, re.I) and not re.search(r"copyright (notice|holder|owner)|SPDX-License", x, re.I)]
    m = re.search(r"SPDX-License-Identifier:\s*([A-Za-z0-9 .()+-]+)", "\n".join(lines))
    if not m and "Licensed under the Apache License, Version 2.0" in "\n".join(lines):
        return who, "Apache-2.0"
    return who, m.group(1).strip() if m else ""


texts = {os.path.basename(p)[:-4]: read(p).strip() for p in glob.glob(root + "/monado/LICENSES/*.txt")}
write("PSVR2-DriverKit.txt", read(root + "/LICENSE"))
notices.append(("PSVR2-DriverKit " + version, "BSL-1.0", "PSVR2-DriverKit.txt"))
for n, t in texts.items():
    write("monado/%s.txt" % n, t + "\n")
notices.append(("Monado", "BSL-1.0", "monado/BSL-1.0.txt"))

# Monado's parts by others: licence files, else the notices in the sources themselves.
other = []
external = root + "/monado/src/external"
for d in sorted(os.listdir(external)):
    if d in ("Catch2", "android-jni-wrap", "jnipp", "mermaid", "metrics") or not os.path.isdir(external + "/" + d):
        continue  # tests, Android, a web page; metrics is Monado's own
    mine = list(files(external + "/" + d))
    if not any(re.search(r"\.(c|h|cc|cpp|hpp)$", f) for f in mine):
        continue  # only build files, Monado's
    found = False
    for f in mine:
        if NAMES.match(os.path.basename(f)):
            other.append("==== %s\n%s\n" % (os.path.relpath(f, external), read(f).strip()))
            found = True
    groups = {}
    for f in mine:
        if SOURCE.search(f):
            who, licence = header(f)
            if licence:
                groups.setdefault(licence, set()).update(who)
    for licence, who in sorted(groups.items()):
        other.append("==== %s: %s\n%s\n" % (d, licence, "\n".join(sorted(who))))
        found = True
    if not found:
        for f in mine:
            m = re.search(r"^/\* LICENSE:.*?(?=\*/)", read(f), re.S | re.M)
            if m:
                other.append("==== %s/%s\n%s\n" % (d, os.path.basename(f), m.group()[2:].strip()))
                found = True
    if not found:
        sys.exit("monado/src/external/%s has no licence text or notice" % d)
for f in files(root + "/monado/src/xrt"):
    if SOURCE.search(f) and "/targets/android_common/" not in f and "/targets/openxr_android/" not in f:
        who, licence = header(f)
        if licence and "BSL-1.0" not in licence:
            other.append("==== %s: %s\n%s\n" % (os.path.relpath(f, root + "/monado/src/xrt"), licence, "\n".join(who)))
write("monado/third-party.txt", "Parts of Monado by others. Licences named without their text: see the files beside this one.\n\n" + "\n".join(other))
notices.append(("Monado's parts by others", "named with each", "monado/third-party.txt"))

write("controller-models.txt", read(root + "/monado/src/xrt/targets/steamvr_hand_view/resources/rendermodels/ATTRIBUTION.md"))
notices.append(("The 3D models of the controllers", "see the file", "controller-models.txt"))
for n, what, licence in (("umetrack", "UmeTrack's hand models, for hand tracking", "CC-BY-NC-4.0: not for commercial use"), ("mediapipe", "MediaPipe's hand models, for hand tracking", "Apache-2.0")):
    parts = [f for f in files(root + "/models/" + n) if NAMES.match(os.path.basename(f))]
    write("hand-models-%s.txt" % n, "\n\n".join(read(f).strip() for f in parts) + ("" if n == "umetrack" else "\n\n" + texts["Apache-2.0"]) + "\n")
    notices.append((what, licence, "hand-models-%s.txt" % n))
credits = []
for p in sorted(glob.glob(root + "/launcher-gui/assets/*.png")):
    credits.append("==== %s\n%s\n" % (os.path.basename(p), read(p + ".license").strip()))
write("pictures.txt", "\n".join(credits))
notices.append(("The app's pictures of the headset and the controllers", "CC-BY-SA-4.0, CC-BY-4.0", "pictures.txt"))

# The libraries.
for line in read(kegs).split("\n"):
    if not line:
        continue
    kind, name, *ver = line.split()
    if kind == "deps":
        # Built from its release by macos/tools/build-libraries.sh, which names the versions.
        ver = re.search(r"\b%s (\d[\w.]*\w)" % re.escape(name), read(root + "/macos/tools/build-libraries.sh")).group(1)
        keg = "%s/src/%s" % (deps, name)
        licence = OURS[name]
    else:
        ver, licence = ver[0], "see the files"
        keg = "%s/Cellar/%s/%s" % (brew, name, ver)
    have = [n for n in sorted(os.listdir(keg)) if NAMES.match(n)]
    if name == "hidapi":
        have = ["LICENSE-bsd.txt"]  # one of the three it may be used under
    if not have:
        sys.exit("%s has no licence text in %s" % (name, keg))
    sbom = keg + "/sbom.spdx.json"
    if os.path.exists(sbom):
        said = [p.get("licenseConcluded") for p in json.loads(read(sbom))["packages"] if p.get("name") == name]
        licence = next((s for s in said if s and s != "NOASSERTION"), licence)
    os.makedirs("%s/libraries/%s" % (out, name))
    for n in have:
        if os.path.isdir(keg + "/" + n):
            shutil.copytree(keg + "/" + n, "%s/libraries/%s/%s" % (out, name, n))
            continue
        shutil.copyfile(keg + "/" + n, "%s/libraries/%s/%s" % (out, name, n))
    notices.append((name + " " + ver, licence, "libraries/%s/" % name))

# Compiled into the driver (headers only).
eigen = brew + "/opt/eigen"
parts = [n for n in sorted(os.listdir(eigen)) if NAMES.match(n)]
if not parts:
    sys.exit("Homebrew's eigen has no licence text in " + eigen)
write("libraries/eigen.txt", "\n\n".join(read(eigen + "/" + n).strip() for n in parts if os.path.isfile(eigen + "/" + n)) + "\n\nIts source: https://gitlab.com/libeigen/eigen\n")
notices.append(("Eigen", "MPL-2.0", "libraries/eigen.txt"))
png = deps + "/src/opencv/3rdparty/libpng/LICENSE"
if os.path.exists("%s/libraries/opencv" % out):
    shutil.copyfile(png, "%s/libraries/opencv/libpng-LICENSE" % out)

# The window's crates.
cargo = shutil.which("cargo") or brew + "/bin/cargo"
tree = subprocess.run([cargo, "tree", "--locked", "--manifest-path", root + "/launcher-gui/Cargo.toml", "--target", "aarch64-apple-darwin", "-e", "normal",
                       "--prefix", "none", "--format", "{p}|{l}"], check=True, capture_output=True, text=True).stdout  # fmt: skip
crates = set()
for line in tree.splitlines():
    m = re.match(r"^(\S+) v([^\s|]+)[^|]*\|(.*?)( \(\*\))?$", line)
    if m and m.group(1) != "psvr2-driverkit":
        crates.add(m.group(1, 2, 3))
if len(crates) < 20:
    sys.exit("cargo tree gave only %d crates" % len(crates))
home = os.environ.get("CARGO_HOME", os.path.expanduser("~/.cargo"))
text, shared = [], set()
for name, ver, licence in sorted(crates):
    src = glob.glob("%s/registry/src/*/%s-%s" % (home, name, ver))
    if not src or not licence:
        sys.exit("The crate %s %s: %s" % (name, ver, "names no licence" if src else "its sources aren't in " + home))
    text.append("==== %s %s: %s" % (name, ver, licence))
    found = [f for f in files(src[0]) if NAMES.match(os.path.basename(f)) or (f.endswith(".txt") and os.path.basename(os.path.dirname(f)) == "fonts")]
    text += ["---- %s\n%s" % (os.path.relpath(f, src[0]), read(f).strip()) for f in found]
    if not any(os.path.dirname(f) == src[0] for f in found):
        take = next((x for x in ("Apache-2.0", "BSL-1.0", "CC0-1.0", "Zlib", "MIT") if re.search(r"\b%s\b" % re.escape(x), licence)), None)
        if not take:
            sys.exit("The crate %s %s has no licence text, and none is known for %s" % (name, ver, licence))
        where = re.search(r'^repository\s*=\s*"(.*?)"', read(src[0] + "/Cargo.toml"), re.M)
        text.append("By its authors, %s\nUsed here under %s, whose text is at the end of this file." % (where.group(1) if where else name, take))
        shared.add(take)
    text.append("")
text += ["==== The text of %s\n%s\n" % (x, texts[x]) for x in sorted(shared)]
write("rust-crates.txt", "\n".join(text))
notices.append(("%d Rust crates in the window" % len(crates), "; ".join(sorted({c[2] for c in crates})), "rust-crates.txt"))

lines = ["PSVR2-DriverKit %s for macOS: what is in it, and under which licence." % version, "",
         "libusb is under the LGPL 2.1 or later: it is a library file of its own (lib/libusb-1.0.0.dylib), which you may replace with your own build.",
         "Its source: https://github.com/libusb/libusb/releases", ""]  # fmt: skip
for what, licence, where in notices:
    lines += [what, "    Licence: " + licence, "    Text:    " + where]
write("NOTICES.txt", "\n".join(lines) + "\n")
print("   %d entries, %d crates" % (len(notices), len(crates)))
