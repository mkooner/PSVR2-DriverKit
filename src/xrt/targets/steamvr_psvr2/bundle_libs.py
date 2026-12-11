#!/usr/bin/env python3
# Copyright 2026, Mehrab Kooner
# SPDX-License-Identifier: BSL-1.0
"""
Bundle the SteamVR plugin's shared libraries that Steam's runtime doesn't provide, next to the plugin, so SteamVR can
load it inside its Steam Linux Runtime container (sniper). The plugin is linked with DT_RPATH=$ORIGIN, which the
dynamic loader also applies to the bundled libraries' own dependencies (they carry no RUNPATH of their own), so the
whole set resolves from the plugin's folder.

Without this, SteamVR started normally couldn't load the plugin (libgstapp-1.0.so.0 not found, 2026-11-19), the
launcher had to run SteamVR outside the container (VALVE_SKIP_RUNTIME_SAFETY), and Steam games, which always run
inside it, couldn't connect.

Usage: bundle_libs.py <plugin.so> <steam runtime files dir, or auto> [--dry-run]
       bundle_libs.py --check-blas      exit 1 and why: Ceres uses FlexiBLAS here and there's no OpenBLAS to bundle
       bundle_libs.py --find-runtime    prints the runtime files dir "auto" uses (exit 1 and where it looked: none)
"auto" looks in every Steam install (native, Debian, Flatpak, Snap, $STEAM_ROOT) and all their library folders: a user's
runtime was in another library, and the build failed at its last step (2026-11-28).
  The runtime dir is e.g. ~/.local/share/Steam/steamapps/common/SteamLinuxRuntime_sniper/sniper_platform_*/files.
Bundled libraries with a DT_RUNPATH of their own (e.g. Arch's OpenCV and libjpeg: /usr/lib) don't take the plugin's
DT_RPATH for their dependencies, so inside the container those wouldn't be found next to the plugin (the hand tracking
build, 2026-11-22: 35 of OpenCV's libraries, Qt, GStreamer and FFmpeg among them). Their copies get that entry turned
into a DT_RPATH (the tag only, the path stays): the loader then searches it and, after it, the RPATHs of the libraries
that loaded it, up to the plugin's $ORIGIN. No tool needed (an earlier version used patchelf, which a user's build
then stopped on, for libjpeg).
A library the runtime has is still bundled when the runtime's copy is too old for us: it lacks a symbol the plugin or a
bundled library takes from it (e.g. the runtime's 2021 libdeflate under the system's OpenEXR: undefined symbol
libdeflate_alloc_compressor_ex; its fontconfig under libass: FcConfigSetDefaultSubstitute; 2026-11-24). Checked with
binutils' nm, repeated until nothing changes; without nm, the runtime's copies are used as before.
FlexiBLAS (Fedora's BLAS/LAPACK, which its Ceres and OpenCV link) opens its backend by path at run time and aborts the
process without it: a copy of it alone made SteamVR crash while loading the plugin (a user's log, 2026-11-29). OpenBLAS,
which needs nothing at run time, is bundled under its name instead, with its own libraries (Fortran, OpenMP), also when
Steam's runtime has those: SteamVR runs on the host, which may not.
Never bundled: the C runtime (glibc, libstdc++, libgcc_s): pressure-vessel uses the newer of the host's and the
runtime's, and a second copy would clash with the one SteamVR itself loads.
"""

import os
import shutil
import subprocess
import sys

NEVER = (
    "linux-vdso.so", "ld-linux", "libc.so", "libm.so", "libmvec.so", "libdl.so", "libpthread.so", "librt.so",
    "libresolv.so", "libutil.so", "libstdc++.so", "libgcc_s.so",
    # graphics and system services: always the host's (pressure-vessel imports the host's graphics stack)
    "libvulkan.so", "libGL", "libEGL.so", "libGLX", "libGLdispatch.so", "libOpenGL.so", "libdrm.so", "libgbm.so",
    "libnvidia", "libudev.so", "libsystemd.so", "libdbus-1.so",
)


def steam_libraries():
    """Every Steam library folder: each install found, and the folders its libraryfolders.vdf lists."""
    import re
    roots = [os.environ.get("STEAM_ROOT", "")] + [os.path.expanduser(p) for p in (
        "~/.local/share/Steam", "~/.steam/steam", "~/.steam/root", "~/.steam/debian-installation",
        "~/.var/app/com.valvesoftware.Steam/.local/share/Steam", "~/.var/app/com.valvesoftware.Steam/data/Steam",
        "~/snap/steam/common/.local/share/Steam")]
    libs = []

    def add(path):
        path = os.path.realpath(path)
        if os.path.isdir(path) and path not in libs:
            libs.append(path)

    for root in roots:
        if not root or not os.path.isdir(root):
            continue
        add(root)
        for vdf in ("steamapps/libraryfolders.vdf", "config/libraryfolders.vdf"):
            try:
                with open(os.path.join(root, vdf), errors="replace") as f:
                    text = f.read()
            except OSError:
                continue
            for path in re.findall(r'^\s*"path"\s+"(.*)"', text, re.M):
                add(path.replace("\\\\", "\\"))
    return libs


def find_runtime(libs):
    """The newest sniper runtime's files dir in these libraries (else the one the Steam client unpacked), or None."""
    import glob
    import re
    for pattern in ("steamapps/common/SteamLinuxRuntime_sniper*/sniper_platform_*/files",
                    "ubuntu12_64/steam-runtime-sniper*/sniper_platform_*/files"):
        found = [d for lib in libs for d in glob.glob(os.path.join(glob.escape(lib), pattern)) if runtime_libs(d)]
        if found:
            # By version number: 3.0.20260805 before 3.0.20261110, whichever library it is in.
            return max(found, key=lambda d: [int(n) for n in re.findall(r"\d+", os.path.basename(os.path.dirname(d)))])
    return None


def find_client_runtime(libs):
    """The newest runtime the Steam client itself runs in (steamrt3c), or None.

    Steam's client also loads every SteamVR driver (a watchdog check, at each SteamVR start) inside this runtime, which
    has fewer libraries than sniper: no BLAS, LAPACK or Fortran. With only sniper's list, liblapack.so.3 wasn't bundled
    and Steam's process logged "DriverManager monado_psvr2 load error liblapack.so.3" at every start (2026-12-10).
    """
    import glob
    import re
    found = [d for lib in libs for d in glob.glob(os.path.join(
        glob.escape(lib), "steamrt64/pv-runtime/steam-runtime-steamrt/steamrt3c_platform_*/files")) if runtime_libs(d)]
    if not found:
        return None
    return max(found, key=lambda d: [int(n) for n in re.findall(r"\d+", os.path.basename(os.path.dirname(d)))])


def no_runtime_message(libs):
    return ("Steam's runtime \"Steam Linux Runtime 3.0 (sniper)\" wasn't found. Install it in Steam (Library, Tools; or "
            "paste steam://install/1628350 in a browser), then compile again. Looked in: "
            + (", ".join(libs) if libs else "no Steam install found"))


def runtime_libs(files_dir):
    names = set()
    lib_dir = os.path.join(files_dir, "lib", "x86_64-linux-gnu")
    if os.path.isdir(lib_dir):
        names.update(os.listdir(lib_dir))
    mtree = os.path.join(os.path.dirname(files_dir), "usr-mtree.txt.gz")
    if os.path.exists(mtree):
        import gzip
        with gzip.open(mtree, "rt", errors="replace") as f:
            for line in f:
                p = line.split(" ", 1)[0]
                if "/x86_64-linux-gnu/" in p and ".so" in p:
                    names.add(os.path.basename(p))
    return names


def dependencies(path):
    out = subprocess.run(["ldd", path], capture_output=True, text=True, check=True).stdout
    deps = {}
    for line in out.splitlines():
        parts = line.strip().split()
        if len(parts) >= 3 and parts[1] == "=>" and parts[2].startswith("/"):
            deps[parts[0]] = parts[2]
        elif parts and parts[0].startswith("/") and "ld-linux" not in parts[0]:
            deps[os.path.basename(parts[0])] = parts[0]
    return deps


def dynamic_symbols(path, defined):
    """The library's dynamic symbol names (defined ones, or undefined ones), versions stripped; None without nm."""
    flag = "--defined-only" if defined else "--undefined-only"
    try:
        out = subprocess.run(["nm", "-D", flag, path], capture_output=True, text=True, check=True).stdout
    except (OSError, subprocess.CalledProcessError):
        return None
    names = set()
    for line in out.splitlines():
        parts = line.split()
        if parts:
            names.add(parts[-1].split("@", 1)[0])
    return names


def runtime_copy(files_dir, name):
    """The runtime's file for a library, also in subfolders (Debian keeps BLAS/LAPACK in openblas-pthread/)."""
    for d in ("lib/x86_64-linux-gnu", "usr/lib/x86_64-linux-gnu"):
        base = os.path.join(files_dir, d)
        p = os.path.join(base, name)
        if os.path.exists(p):
            return p
        if os.path.isdir(base):
            for root, _dirs, files in os.walk(base):
                if name in files:
                    return os.path.join(root, name)
                # the runtime's unpacked files may hold only the versioned file (libharfbuzz.so.0.20704.0)
                versioned = sorted(f for f in files if f.startswith(name + "."))
                if versioned:
                    return os.path.join(root, versioned[-1])
    return None


def too_old_in_runtime(deps, files_dir, bundled):
    """Runtime-provided libraries whose runtime copy lacks symbols the plugin or bundled libraries take from them."""
    consumers = [p for n, p in deps.items() if n in bundled]
    undefined = {}
    for p in consumers:
        u = dynamic_symbols(p, False)
        if u is None:
            return []
        undefined[p] = u
    need_all = set().union(*undefined.values()) if undefined else set()
    old = []
    for name, src in sorted(deps.items()):
        if name in bundled or any(name.startswith(n) for n in NEVER):
            continue
        rt = runtime_copy(files_dir, name)
        host_def = dynamic_symbols(src, True)
        rt_def = dynamic_symbols(rt, True) if rt else None
        if host_def is None or rt_def is None:
            continue
        missing = (need_all & host_def) - rt_def
        if missing:
            old.append((name, sorted(missing)[0], len(missing)))
    return old


FLEXIBLAS = "libflexiblas.so.3"
# The OpenMP build first: safe to call from several threads, and what Fedora's FlexiBLAS itself requires.
OPENBLAS = ("libopenblaso.so.0", "libopenblasp.so.0", "libopenblas.so.0")
NO_OPENBLAS = ("OpenBLAS is needed (this system's Ceres uses FlexiBLAS, which can't be bundled): press Install "
               "dependencies on DriverKit's Compile Driver tab (Fedora: sudo dnf install openblas-openmp), then compile "
               "again")


def system_libraries():
    """{name: path} of the 64-bit libraries the system's loader knows (ldconfig -p)."""
    libs = {}
    for tool in ("ldconfig", "/sbin/ldconfig", "/usr/sbin/ldconfig"):
        try:
            out = subprocess.run([tool, "-p"], capture_output=True, text=True, check=True).stdout
        except (OSError, subprocess.CalledProcessError):
            continue
        for line in out.splitlines():
            name, sep, path = line.strip().partition(" => ")
            if sep and "x86-64" in name:
                libs.setdefault(name.split(" ", 1)[0], path)
        break
    return libs


def find_openblas():
    libs = system_libraries()
    for name in OPENBLAS:
        for path in [libs.get(name)] + [os.path.join(d, name) for d in ("/usr/lib64", "/usr/lib", "/usr/lib/x86_64-linux-gnu")]:
            if path and os.path.exists(path):
                return path
    return None


def needed(path):
    """The libraries a file asks for by name (DT_NEEDED)."""
    import re
    out = subprocess.run(["readelf", "-dW", path], capture_output=True, text=True, check=True).stdout
    return re.findall(r"\(NEEDED\).*\[(.*)\]", out)


def strong_undefined(path):
    out = subprocess.run(["nm", "-D", "--undefined-only", path], capture_output=True, text=True, check=True).stdout
    return {p[-1].split("@", 1)[0] for p in (line.split() for line in out.splitlines()) if len(p) >= 2 and p[-2] == "U"}


def replace_flexiblas(plugin, deps):
    """
    OpenBLAS in FlexiBLAS's place in @deps (its name kept, as that's what the others ask for). Returns the names to
    bundle whatever Steam's runtime has, and an error: no OpenBLAS, or one without a function the libraries use.
    """
    if FLEXIBLAS not in deps:
        return [], None
    openblas = find_openblas()
    if openblas is None:
        return [], NO_OPENBLAS
    users = {p: needed(p) for n, p in list(deps.items()) + [("", plugin)] if not n.startswith("libflexiblas")
             and not any(n.startswith(x) for x in NEVER if n)}
    extra = [n for n in deps if n.startswith("libflexiblas") and n != FLEXIBLAS]
    wanted = sorted({n for names in users.values() for n in names if n in extra})
    if wanted:
        return [], f"the driver's libraries use {', '.join(wanted)}, which can't be bundled"
    own = dependencies(openblas)
    defined = dynamic_symbols(openblas, True)
    others = set()
    for n, p in list(deps.items()) + list(own.items()):
        if not n.startswith("libflexiblas"):
            others |= dynamic_symbols(p, True) or set()
    for p, names in users.items():
        missing = sorted(strong_undefined(p) - defined - others) if FLEXIBLAS in names else []
        if missing:
            return [], (f"{openblas} lacks {len(missing)} functions {os.path.basename(p)} takes from FlexiBLAS, e.g. "
                        f"{missing[0]}")
    for n in extra:
        del deps[n]
    force = [FLEXIBLAS]
    deps[FLEXIBLAS] = openblas
    for n, p in own.items():
        if not any(n.startswith(x) for x in NEVER):
            deps.setdefault(n, p)
            force.append(n)
    print(f"FlexiBLAS replaced by {openblas} (bundled as {FLEXIBLAS})")
    return force, None


def runpath_to_rpath(path):
    """Turn the library's DT_RUNPATH entries into DT_RPATH (ELF64 little-endian, via PT_DYNAMIC). Returns how many."""
    import struct
    DT_NULL, DT_RPATH, DT_RUNPATH, PT_DYNAMIC = 0, 15, 29, 2
    with open(path, "r+b") as f:
        head = f.read(64)
        if head[:4] != b"\x7fELF" or head[4] != 2 or head[5] != 1:
            return 0  # not ELF64 little-endian: left as it is
        e_phoff, = struct.unpack_from("<Q", head, 0x20)
        e_phentsize, e_phnum = struct.unpack_from("<HH", head, 0x36)
        changed = 0
        for i in range(e_phnum):
            f.seek(e_phoff + i * e_phentsize)
            ph = f.read(e_phentsize)
            p_type, = struct.unpack_from("<I", ph, 0)
            if p_type != PT_DYNAMIC:
                continue
            p_offset, = struct.unpack_from("<Q", ph, 0x08)
            p_filesz, = struct.unpack_from("<Q", ph, 0x20)
            for off in range(p_offset, p_offset + p_filesz, 16):
                f.seek(off)
                tag, = struct.unpack("<q", f.read(8))
                if tag == DT_NULL:
                    break
                if tag == DT_RUNPATH:
                    f.seek(off)
                    f.write(struct.pack("<q", DT_RPATH))
                    changed += 1
        return changed


def main():
    if sys.argv[1:] == ["--check-blas"]:
        ceres = [p for n, p in sorted(system_libraries().items()) if n.startswith("libceres.so")]
        if ceres and FLEXIBLAS in dependencies(ceres[-1]) and find_openblas() is None:
            print(NO_OPENBLAS)
            return 1
        return 0
    if sys.argv[1:] == ["--find-runtime"]:
        libs = steam_libraries()
        found = find_runtime(libs)
        print(found or no_runtime_message(libs))
        return 0 if found else 1
    if len(sys.argv) < 3:
        print(__doc__)
        return 2
    plugin, files_dir = sys.argv[1], sys.argv[2]
    libs = steam_libraries()
    if files_dir == "auto":
        files_dir = find_runtime(libs)
        if not files_dir:
            print(no_runtime_message(libs))
            return 1
        print(f"Steam runtime: {files_dir}")
    dry = "--dry-run" in sys.argv[3:]
    have = runtime_libs(files_dir)
    if not have:
        print(f"no runtime libraries found under {files_dir}")
        return 1
    # A library counts as provided only if the Steam client's runtime has it too (it loads the driver as well).
    client_dir = find_client_runtime(libs)
    if client_dir:
        client_have = runtime_libs(client_dir)
        print(f"Steam client runtime: {client_dir} (libraries it lacks are bundled too)")
        have = have & client_have
    out_dir = os.path.dirname(os.path.abspath(plugin))
    deps = dependencies(plugin)
    bundled, skipped, repathed = [], [], []
    try:
        force, error = replace_flexiblas(os.path.abspath(plugin), deps)
    except (OSError, subprocess.CalledProcessError) as e:
        force, error = [], f"FlexiBLAS couldn't be replaced (binutils' nm and readelf are needed): {e}"
    if error:
        print(error)
        return 1
    for name, src in sorted(deps.items()):
        if any(name.startswith(n) for n in NEVER):
            skipped.append(name)
            continue
        if name in have and name not in force:
            continue
        bundled.append(name)
    # The plugin itself takes symbols from its dependencies too.
    deps_with_plugin = dict(deps)
    deps_with_plugin["(plugin)"] = os.path.abspath(plugin)
    newer = []
    while True:
        old = too_old_in_runtime(deps_with_plugin, files_dir, set(bundled) | {"(plugin)"})
        if not old:
            break
        for name, sym, n in old:
            bundled.append(name)
            newer.append(f"{name} ({n} symbols, e.g. {sym})")
    bundled = [b for b in bundled if b != "(plugin)"]
    for name in bundled:
        src = deps[name]
        if not dry:
            dst = os.path.join(out_dir, name)
            if os.path.abspath(src) != os.path.abspath(dst):
                shutil.copy2(os.path.realpath(src), dst)
            if runpath_to_rpath(dst):
                repathed.append(name)
    print(f"{len(deps)} dependencies: {len(bundled)} bundled into {out_dir}, {len(deps) - len(bundled) - len(skipped)} "
          f"from Steam's runtime, {len(skipped)} from the system (C runtime, graphics, udev/dbus)")
    if bundled:
        print("bundled: " + " ".join(bundled))
    if newer:
        print("bundled although the runtime has them (its copies too old): " + "; ".join(newer))
    if repathed:
        print(f"{len(repathed)} had a RUNPATH, now an RPATH (they find the bundled libraries): " + " ".join(repathed))
    return 0


if __name__ == "__main__":
    sys.exit(main())
