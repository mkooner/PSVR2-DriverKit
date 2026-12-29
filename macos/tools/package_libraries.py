#!/usr/bin/env python3
# Copyright 2026, PSVR2-DriverKit contributors
# SPDX-License-Identifier: BSL-1.0
"""package_libraries.py HOMEBREW DEPS BUILD...: for macos/package-app.sh.

Copies every library that the programs in each BUILD need, and what those need, into BUILD/lib, and makes them look there:
our own builds (macos/tools/build-libraries.sh: DEPS/install) before Homebrew's. Prints each package it took from: "deps
NAME" or "brew NAME VERSION"."""
import os
import re
import shutil
import subprocess
import sys

brew, deps, builds = sys.argv[1], sys.argv[2], sys.argv[3:]
OURS = os.path.realpath(deps + "/install/lib")
# Which source in DEPS/src a library of ours is from.
SOURCES = {"libceres": "ceres-solver", "libglog": "glog", "libgflags": "gflags", "libhidapi": "hidapi", "libusb": "libusb", "libjpeg": "jpeg-turbo",
           "libSDL3": "sdl3", "libSDL2": "sdl2-compat", "libvulkan": "vulkan-loader", "libopencv": "opencv", "libonnxruntime": "onnxruntime"}  # fmt: skip
# From a program in the app (BUILD/src/xrt/targets/x/), and from where macos/service.sh puts a copy.
RPATHS = ["@loader_path/../../../../lib", "@loader_path/lib"]
kegs = set()


def run(*args):
    return subprocess.run(args, check=True, capture_output=True, text=True).stdout


def needs(path):
    own = run("otool", "-D", path).splitlines()[1:]
    return [line.split(" (")[0].strip() for line in run("otool", "-L", path).splitlines()[1:] if line.split(" (")[0].strip() not in own]


def rpaths(path):
    return re.findall(r"cmd LC_RPATH\n.*\n\s+path (.*) \(offset", run("otool", "-l", path))


def find(name, user):
    """Where the library `name` that `user` asks for is; None: it comes with macOS."""
    if name.startswith(("/usr/lib/", "/System/")):
        return None
    places = [name]
    if name.startswith("@"):
        rest = name.split("/", 1)[1]
        folders = [os.path.dirname(user)] + [r.replace("@loader_path", os.path.dirname(user)) for r in rpaths(user)] + [OURS, brew + "/lib"]
        places = [os.path.join(f, rest) for f in folders]
    for p in places:
        if os.path.exists(p):
            return os.path.realpath(p)
    sys.exit("%s, which %s needs, isn't there" % (name, user))


def take(real, name, lib):
    """Copies a library into lib as `name`, and what it needs."""
    to = os.path.join(lib, name)
    if os.path.exists(to):
        return
    m = re.match(re.escape(os.path.realpath(brew)) + r"/Cellar/([^/]+)/([^/]+)/", real)
    ours = next((s for n, s in SOURCES.items() if name.startswith(n)), None) if os.path.dirname(real) == OURS else None
    if not m and not ours:
        sys.exit("%s isn't one of ours or Homebrew's: its licence isn't known" % real)
    kegs.add("deps " + ours if ours else "brew %s %s" % m.groups())
    shutil.copyfile(real, to)
    os.chmod(to, 0o755)
    changes = ["-id", "@rpath/" + name]
    for n in needs(real):
        found = find(n, real)
        if found:
            take(found, os.path.basename(n), lib)
            changes += ["-change", n, "@loader_path/" + os.path.basename(n)]
    edit(to, changes, rpaths(real))


def edit(path, changes, old=(), new=()):
    args = ["install_name_tool"] + list(changes)
    # Apple's tool refuses to take away and add the same one.
    for r in set(old) - set(new):
        args += ["-delete_rpath", r]
    for r in new:
        args += ["-add_rpath", r] if r not in old else []
    if len(args) == 1:
        return
    subprocess.run(args + [path], check=True, stderr=subprocess.DEVNULL)  # it warns that the signature is no longer valid
    subprocess.run(["codesign", "--force", "--sign", "-", path], check=True, stderr=subprocess.DEVNULL)


for build in builds:
    lib = os.path.join(build, "lib")
    for folder, _, files in os.walk(os.path.join(build, "src")):
        for f in files:
            path = os.path.join(folder, f)
            changes = []
            for n in needs(path):
                found = find(n, path)
                if found:
                    take(found, os.path.basename(n), lib)
                    changes += ["-change", n, "@rpath/" + os.path.basename(n)]
            edit(path, changes, rpaths(path), RPATHS)
    # Loaded by name while running: the Vulkan loader takes MoltenVK (vulkan/MoltenVK_icd.json), SDL2 takes SDL3 from beside itself.
    take(os.path.realpath(brew + "/lib/libMoltenVK.dylib"), "libMoltenVK.dylib", lib)
    if os.path.exists(os.path.join(lib, "libSDL2-2.0.0.dylib")):
        take(os.path.realpath(OURS + "/libSDL3.0.dylib"), "libSDL3.dylib", lib)  # the name SDL2 opens it by
    if os.path.exists(os.path.join(OURS, "libonnxruntime.1.dylib")):  # hand tracking's, by the driver (aux_onnx)
        take(os.path.realpath(OURS + "/libonnxruntime.1.dylib"), "libonnxruntime.1.dylib", lib)
    for folder, _, files in os.walk(build):
        for f in files:
            path = os.path.join(folder, f)
            if f.endswith(".dylib") or os.access(path, os.X_OK):
                left = [n for n in needs(path) if not n.startswith(("/usr/lib/", "/System/", "@rpath/", "@loader_path/"))]
                if left:
                    sys.exit("%s still needs %s" % (path, ", ".join(left)))
print("\n".join(sorted(kegs)))
