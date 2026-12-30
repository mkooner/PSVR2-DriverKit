#!/usr/bin/env python3
# Copyright 2026, PSVR2-DriverKit contributors
# SPDX-License-Identifier: BSL-1.0
"""package_paths.py APP HOME PROJECT: for macos/package-app.sh, as windows/package.ps1 does it.

Compilers write source paths into programs, for messages. The builder's home folder in them is written over in place with
stars. In any other file such a path is an error, and the user's name anywhere is too, but not "runner": that is GitHub's own
account, nobody's name, and a word in the driver (thread_runner)."""
import os
import re
import sys

app, home, project = sys.argv[1:]
user = os.path.basename(home)
folders = re.compile(b"|".join(re.escape(os.path.realpath(p).encode()) for p in (project, home)))
name = re.compile(rb"(?<![A-Za-z])" + re.escape(user.encode()) + rb"(?![A-Za-z ])", re.I)
MACHO = (b"\xcf\xfa\xed\xfe", b"\xca\xfe\xba\xbe")
bad = []
for folder, _, files in os.walk(app):
    for f in files:
        path = os.path.join(folder, f)
        if os.path.islink(path):
            continue
        data = open(path, "rb").read()
        if data[:4] in MACHO and folders.search(data):
            data, n = folders.subn(lambda m: b"*" * len(m.group()), data)
            with open(path, "r+b") as out:
                out.write(data)
            print("   %s: %d" % (f, n))
        m = folders.search(data) or (user != "runner" and name.search(data))
        if m:
            bad.append("%s: %r" % (os.path.relpath(path, app), data[max(0, m.start() - 20) : m.end() + 40]))
if bad:
    sys.exit("The builder's name or folders are still in:\n" + "\n".join(bad))
