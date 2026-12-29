#!/usr/bin/env python3
# Copyright 2026, PSVR2-DriverKit contributors
# SPDX-License-Identifier: BSL-1.0
"""package_list.py RESOURCES VERSION COMMIT DATE: package.json with every file's size and SHA-256, as on Windows."""
import hashlib
import json
import os
import sys

res, version, commit, date = sys.argv[1:]
files = []
for folder, dirs, names in os.walk(res):
    dirs.sort()
    for n in sorted(names):
        path = os.path.join(folder, n)
        data = open(path, "rb").read()
        files.append({"path": os.path.relpath(path, res), "size": len(data), "sha256": hashlib.sha256(data).hexdigest()})
package = {"format": 1, "name": "PSVR2-DriverKit", "version": version, "commit": commit, "date": date, "files": files}
with open(os.path.join(res, "package.json"), "w") as out:
    json.dump(package, out, indent=1)
