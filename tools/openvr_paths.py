#!/usr/bin/env python3
# Copyright 2026, Mehrab Kooner
# SPDX-License-Identifier: BSL-1.0
"""SteamVR's registration files: which runtime games reach, and our driver on SteamVR's list for one session.

openvrpaths.vrpath says which OpenVR runtime is used (the first "runtime") and which drivers SteamVR loads
("external_drivers"). SteamVR, its tools and Proton look for it in $VR_PATHREG_OVERRIDE, then
$XDG_CONFIG_HOME/openvr, then ~/.config/openvr; so does this. Proton hands a game the first runtime, or $VR_OVERRIDE.
OpenXR games get the runtime of the first active_runtime.json the OpenXR loader finds ($XR_RUNTIME_JSON, then
$XDG_CONFIG_HOME, then $XDG_CONFIG_DIRS, then /etc).

launch-steamvr.sh:
  openvr_paths.py path                                      the file SteamVR reads
  openvr_paths.py find-steamvr                              SteamVR's folder, in any Steam library
  openvr_paths.py dir config|log                            SteamVR's config or log folder
  openvr_paths.py start --plugin P --steamvr S --state F    only our driver for this session, S as the runtime
                                                            (OpenXR's too)
  openvr_paths.py end --state F [--old-backup B]            take that back; what others changed meanwhile stays
  openvr_paths.py check --steamvr S                         what would keep games from reaching SteamVR

Nothing here starts anything. Files are replaced in one step (a reader never sees half of one; Proton fails on that),
and a symlink stays one.
"""

import argparse
import json
import os
import sys
import tempfile

OURS = "steamvr-monado-psvr2"


class Broken(Exception):
    """A registration file that can't be used; str() says why."""


def config_home(env):
    return env.get("XDG_CONFIG_HOME") or os.path.join(env.get("HOME", ""), ".config")


def vrpath_file(env):
    return env.get("VR_PATHREG_OVERRIDE") or os.path.join(config_home(env), "openvr", "openvrpaths.vrpath")


def load(path):
    try:
        with open(path, encoding="utf-8") as f:
            data = json.load(f)
    except OSError as e:
        raise Broken(f"{path}: {e.strerror}") from e
    except ValueError as e:
        raise Broken(f"{path} isn't valid JSON ({e}): SteamVR and Proton games can't read it") from e
    if not isinstance(data, dict):
        raise Broken(f"{path} isn't a JSON object")
    return data


def strings(data, key):
    v = data.get(key)
    return [x for x in v if isinstance(x, str)] if isinstance(v, list) else []


def write(path, text):
    """Replaces the file in one step, behind a symlink too, keeping its mode."""
    real = os.path.realpath(path)
    fd, tmp = tempfile.mkstemp(prefix=".psvr2-", dir=os.path.dirname(real))
    try:
        with os.fdopen(fd, "w", encoding="utf-8") as f:
            f.write(text)
            f.flush()
            os.fsync(f.fileno())
        os.chmod(tmp, os.stat(real).st_mode & 0o777 if os.path.exists(real) else 0o644)
        os.replace(tmp, real)
    except BaseException:
        os.unlink(tmp)
        raise


def save(path, data):
    write(path, json.dumps(data, indent="\t") + "\n")


def same(a, b):
    return os.path.realpath(a) == os.path.realpath(b)


def is_psvr2(path):
    """Sony's driver or a copy of ours: two of them can't both run the headset."""
    return "PlayStation VR2 App" in path or path.rstrip("/").endswith(OURS)


def start(path, plugin, steamvr, state):
    """Returns lines to print."""
    said = end(path, state) if os.path.exists(state) else []
    data = load(path)
    drivers, runtime = strings(data, "external_drivers"), strings(data, "runtime")
    new = list(runtime)
    if not runtime or not same(runtime[0], steamvr):
        new = [steamvr] + [r for r in runtime if not same(r, steamvr)]
    # Written before the change: whatever happens next, it can be taken back.
    save(state, {"drivers": drivers, "runtime": runtime, "our_drivers": [plugin], "our_runtime": new})
    data["external_drivers"] = [plugin]
    data["runtime"] = new
    save(path, data)
    said += [f"  disabled for this session: {d}" for d in drivers if d != plugin]
    if new != runtime:
        said.append(f"  games' VR runtime for this session: {steamvr} (it was {runtime[0] if runtime else 'not set'})")
    return said + [f"  registered: {plugin}"]


def end(path, state):
    """Undoes start(), but not what was changed since: a driver registered meanwhile stays, and so does a new runtime."""
    try:
        was = load(state)
    except Broken as e:
        os.unlink(state)
        return [f"  the last session's record couldn't be read ({e}): SteamVR's driver list is left as it is"]
    ours = strings(was, "our_drivers")
    try:
        data = load(path)
    except Broken as e:
        return [f"  SteamVR's driver list not restored: {e}"]
    now = strings(data, "external_drivers")
    back = strings(was, "drivers")
    if now != ours:
        added = [d for d in now if d not in ours]
        if any(is_psvr2(d) for d in added):
            back = [d for d in back if not is_psvr2(d)]
        if not any(d in now for d in ours):
            back = [d for d in back if d not in ours]  # taken off the list meanwhile
        back += [d for d in added if d not in back]
    data["external_drivers"] = back
    if strings(data, "runtime") == strings(was, "our_runtime"):
        data["runtime"] = strings(was, "runtime")
    save(path, data)
    os.unlink(state)
    return [f"Restored SteamVR's driver list ({path})."]


def end_old(path, backup):
    """A session of an older launcher was killed: it left a copy of the whole file. Only its drivers are put back."""
    try:
        was, data = load(backup), load(path)
    except Broken as e:
        return [f"  the copy an older launcher left isn't used: {e}"]
    now, back = strings(data, "external_drivers"), strings(was, "external_drivers")
    if len(now) == 1 and now[0].rstrip("/").endswith(OURS) and now[0] not in back and any(
        d.rstrip("/").endswith(OURS) for d in back
    ):
        back = [d for d in back if not is_psvr2(d)] + now  # registered at a new place since
    back += [d for d in now if d not in back and not is_psvr2(d)]
    data["external_drivers"] = back
    save(path, data)
    os.unlink(backup)
    return [f"Restored SteamVR's driver list ({path})."]


def steam_roots(env):
    home = env.get("HOME", "")
    roots = [env["STEAM_ROOT"]] if env.get("STEAM_ROOT") else []
    for r in (
        ".local/share/Steam",
        ".steam/steam",
        ".steam/root",
        ".steam/debian-installation",
        ".var/app/com.valvesoftware.Steam/.local/share/Steam",
        ".var/app/com.valvesoftware.Steam/data/Steam",
        "snap/steam/common/.local/share/Steam",
    ):
        roots.append(os.path.join(home, r))
    return roots


def libraries(root):
    libs = [root]
    try:
        with open(os.path.join(root, "steamapps", "libraryfolders.vdf"), encoding="utf-8", errors="replace") as f:
            for line in f:
                q = line.strip().split('"')
                if len(q) >= 4 and q[1] == "path":
                    libs.append(q[3].replace("\\\\", "\\"))
    except OSError:
        pass
    return libs


def is_steamvr(folder):
    return os.path.isfile(os.path.join(folder, "bin", "vrstartup.sh"))


def find_steamvr(env):
    """Where SteamVR says it is first (openvrpaths.vrpath), then every Steam library."""
    if env.get("STEAMVR_DIR"):
        return env["STEAMVR_DIR"] if is_steamvr(env["STEAMVR_DIR"]) else None
    found = []
    if not env.get("STEAM_ROOT"):
        try:
            found += strings(load(vrpath_file(env)), "runtime")
        except Broken:
            pass
    for root in steam_roots(env):
        found += [os.path.join(lib, "steamapps", "common", "SteamVR") for lib in libraries(root)]
    return next((f for f in found if is_steamvr(f)), None)


def folder(env, key):
    """SteamVR's config or log folder; None: the file doesn't say."""
    try:
        return next(iter(strings(load(vrpath_file(env)), key)), None)
    except Broken:
        return None


def active_runtime_files(env):
    dirs = [config_home(env)] + [d for d in (env.get("XDG_CONFIG_DIRS") or "/etc/xdg").split(":") if d] + ["/etc"]
    for d in dirs:
        for name in ("active_runtime.x86_64.json", "active_runtime.json"):
            yield os.path.join(d, "openxr", "1", name)


KEPT = ".psvr2-driverkit-kept"  # the player's own OpenXR runtime during a session


def openxr_files(env):
    d = os.path.join(config_home(env), "openxr", "1")
    return [os.path.join(d, name) for name in ("active_runtime.x86_64.json", "active_runtime.json")]


def points_to_steamvr(path):
    return os.path.islink(path) and os.readlink(path).endswith("/SteamVR/steamxr_linux64.json")


def start_openxr(env, steamvr):
    """SteamVR as OpenXR games' runtime. A working other one is put back by end_openxr(); none or a broken one isn't."""
    if check_openxr(env, steamvr)[0] == "ok":
        return []
    manifest = os.path.join(steamvr, "steamxr_linux64.json")
    if not os.path.isfile(manifest):
        return [f"  [??] OpenXR games' runtime not set: {manifest} is missing"]
    # The loader reads the first of the two that is there.
    files = openxr_files(env)
    path = next((f for f in files if os.path.lexists(f)), files[-1])
    tmp = path + ".psvr2-driverkit-tmp"
    try:
        os.makedirs(os.path.dirname(path), exist_ok=True)
        if os.path.lexists(tmp):
            os.unlink(tmp)
        os.symlink(manifest, tmp)
        if os.path.exists(path) and not points_to_steamvr(path) and not os.path.lexists(path + KEPT):
            os.rename(path, path + KEPT)
        os.replace(tmp, path)
    except OSError as e:
        return [f"  [??] OpenXR games' runtime not set: {e}"]
    return [f"  OpenXR games' runtime set to SteamVR ({path})"]


def end_openxr(env):
    """Puts the player's own OpenXR runtime back, unless another one was set meanwhile."""
    said = []
    for path in openxr_files(env):
        kept = path + KEPT
        if not os.path.lexists(kept):
            continue
        try:
            if not os.path.lexists(path) or points_to_steamvr(path):
                os.replace(kept, path)
                said.append(f"Restored the OpenXR runtime ({path}).")
            else:
                os.unlink(kept)
        except OSError as e:
            said.append(f"  OpenXR runtime not restored: {e}")
    return said


def check_openxr(env, steamvr):
    """(level, text) about what 64-bit OpenXR games get."""
    chosen = next((f for f in active_runtime_files(env) if os.path.lexists(f)), None)
    fix = "in SteamVR: Settings > OpenXR > Set SteamVR as OpenXR runtime"
    if chosen is None:
        return ("??", f"no OpenXR runtime is set: OpenXR games won't find SteamVR ({fix})")
    if not os.path.exists(chosen):
        return ("??", f"{chosen} points to {os.readlink(chosen)}, which is gone: OpenXR games won't start ({fix})")
    try:
        runtime = load(chosen).get("runtime")
    except Broken as e:
        return ("??", f"{e}: OpenXR games won't start ({fix})")
    runtime = runtime if isinstance(runtime, dict) else {}
    library = runtime.get("library_path")
    if not isinstance(library, str) or not library:
        return ("??", f"{chosen} names no library: OpenXR games won't start ({fix})")
    if "/" in library:
        at = os.path.join(os.path.dirname(os.path.realpath(chosen)), library)
        if not os.path.exists(at):
            return ("??", f"{chosen} names {at}, which is gone: OpenXR games won't start ({fix})")
        if (os.path.realpath(at) + "/").startswith(os.path.realpath(steamvr) + "/"):
            return ("ok", "OpenXR games get SteamVR")
        library = at
    if runtime.get("VALVE_runtime_is_steamvr"):
        return ("??", f"OpenXR games get another SteamVR ({library}), not {steamvr} ({fix})")
    name = runtime.get("name") or library
    return ("??", f"OpenXR games get {name}, not SteamVR ({chosen}); {fix}")


VARIABLES = {
    "VR_OVERRIDE": "it replaces SteamVR for every OpenVR game",
    "VR_PATHREG_OVERRIDE": "SteamVR and games read another registration file",
    "XR_RUNTIME_JSON": "it replaces the OpenXR runtime for every OpenXR game",
    "XR_ENABLE_API_LAYERS": "it puts layers into every OpenXR game",
    "XR_API_LAYER_PATH": "OpenXR games look for layers there",
}


def implicit_layers(env):
    """The OpenXR layers every OpenXR game loads without asking (the loader's folders): (file, name) each."""
    dirs = [config_home(env)] + [d for d in (env.get("XDG_CONFIG_DIRS") or "/etc/xdg").split(":") if d] + ["/etc"]
    dirs += [env.get("XDG_DATA_HOME") or os.path.join(env.get("HOME", ""), ".local", "share")]
    dirs += [d for d in (env.get("XDG_DATA_DIRS") or "/usr/local/share:/usr/share").split(":") if d]
    found = []
    for d in dict.fromkeys(d.rstrip("/") for d in dirs):
        folder_ = os.path.join(d, "openxr", "1", "api_layers", "implicit.d")
        try:
            names = sorted(n for n in os.listdir(folder_) if n.endswith(".json"))
        except OSError:
            continue
        for n in names:
            path = os.path.join(folder_, n)
            try:
                layer = load(path).get("api_layer")
            except Broken as e:
                found.append((path, f"unreadable: {e}"))
                continue
            found.append((path, str(layer.get("name")) if isinstance(layer, dict) else "no layer in it"))
    return found


def steam_environ(proc="/proc"):
    """The running Steam's variables: the games it starts have them. {} if there's none or it can't be read."""
    try:
        pids = [p for p in os.listdir(proc) if p.isdigit()]
    except OSError:
        return {}
    for pid in pids:
        try:
            with open(os.path.join(proc, pid, "comm"), encoding="utf-8") as f:
                if f.read().strip() != "steam":
                    continue
            with open(os.path.join(proc, pid, "environ"), "rb") as f:
                raw = f.read()
        except OSError:
            continue
        out = {}
        for entry in raw.split(b"\0"):
            k, _, v = entry.partition(b"=")
            if k.decode(errors="replace") in (*VARIABLES, "XDG_CONFIG_HOME"):
                out[k.decode()] = v.decode(errors="replace")
        return out
    return {}


def variable_problems(env, steam, steamvr):
    said = []
    for name, why in VARIABLES.items():
        for who, e in (("Steam was started with", steam), ("this shell has", env)):
            value = e.get(name)
            if not value:
                continue
            if name == "VR_OVERRIDE" and same(value, steamvr):
                continue
            if name == "XR_RUNTIME_JSON" and (os.path.realpath(value) + "/").startswith(os.path.realpath(steamvr) + "/"):
                continue
            if name == "VR_PATHREG_OVERRIDE" and env is e and not steam:
                continue
            if name == "VR_PATHREG_OVERRIDE" and same(value, vrpath_file(env)):
                continue
            said.append(("??", f"{who} {name}={value}: {why}"))
            break
    if steam and config_home({**env, "XDG_CONFIG_HOME": steam.get("XDG_CONFIG_HOME", "")}) != config_home(env):
        said.append(("??", "Steam and this launcher have different XDG_CONFIG_HOME: games may not see this registration"))
    return said


def check(env, steamvr, steam):
    """(level, text) lines: ok, ?? (games may not reach SteamVR)."""
    path = vrpath_file(env)
    out = []
    try:
        data = load(path)
    except Broken as e:
        return [("!!", str(e))]
    runtime = strings(data, "runtime")
    if runtime and same(runtime[0], steamvr):
        out.append(("ok", "OpenVR games get SteamVR"))
    else:
        first = runtime[0] if runtime else "nothing"
        gone = "" if not runtime or os.path.isdir(first) else " (gone)"
        out.append(("??", f"OpenVR games get {first}{gone}, not {steamvr}: set to SteamVR for this session"))
    if not os.access(os.path.dirname(os.path.realpath(path)), os.W_OK):
        out.append(("!!", f"{os.path.realpath(path)} can't be replaced (read-only folder): our driver can't be registered"))
    out.append(check_openxr(env, steamvr))
    for layer, name in implicit_layers({**env, **steam}):
        out.append(("--", f"OpenXR layer in every OpenXR game: {name} ({layer})"))
    return out + variable_problems(env, steam, steamvr)


def main(argv, env):
    ap = argparse.ArgumentParser(description="SteamVR's registration files")
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("path")
    sub.add_parser("find-steamvr")
    p = sub.add_parser("dir")
    p.add_argument("which", choices=("config", "log"))
    p = sub.add_parser("start")
    for a in ("--plugin", "--steamvr", "--state"):
        p.add_argument(a, required=True)
    p = sub.add_parser("end")
    p.add_argument("--state", required=True)
    p.add_argument("--old-backup")
    p = sub.add_parser("check")
    p.add_argument("--steamvr", required=True)
    a = ap.parse_args(argv)
    path = vrpath_file(env)
    try:
        if a.cmd == "path":
            print(path)
        elif a.cmd == "find-steamvr":
            found = find_steamvr(env)
            if found is None:
                return 1
            print(found)
        elif a.cmd == "dir":
            found = folder(env, a.which)
            if found is None:
                return 1
            print(found)
        elif a.cmd == "start":
            said = start(path, a.plugin, a.steamvr, a.state) + end_openxr(env) + start_openxr(env, a.steamvr)
            print("\n".join(said))
        elif a.cmd == "end":
            said = end(path, a.state) if os.path.exists(a.state) else []
            if a.old_backup and os.path.exists(a.old_backup):
                said += end_old(path, a.old_backup)
            said += end_openxr(env)
            if said:
                print("\n".join(said))
        elif a.cmd == "check":
            lines = check(env, a.steamvr, steam_environ())
            for level, text in lines:
                print(f"  [{level}] {text}")
            return 2 if any(level == "!!" for level, _ in lines) else 0
    except (Broken, OSError) as e:
        print(f"  [!!] {e}")
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:], os.environ))
