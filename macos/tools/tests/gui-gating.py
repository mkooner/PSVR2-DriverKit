#!/usr/bin/env python3
# Copyright 2026, PSVR2-DriverKit contributors
# SPDX-License-Identifier: BSL-1.0
"""Do Linux and Windows still get the same launcher-gui as in the base?

    macos/tools/tests/gui-gating.py [--test] [base]      base: a commit, default the tag upstream-base

It undoes the macOS port as those two see it: what is for macOS only goes out, "all but macOS" becomes "always", "linux" becomes
"unix" again and "Windows or macOS" becomes "Windows". What is left must be the old text, but for blank lines. Text that is
equal compiles to the same, so nothing has to be compiled. It says nothing about other Unix systems, such as FreeBSD: those
had Linux's code and now lack it.

--test changes lines in shared code, one at a time, and shows that each is noticed.
Exit codes: 0 the same, 1 a difference.
"""
import difflib, re, subprocess, sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
BASE = next((a for a in sys.argv[1:] if a != "--test"), "upstream-base")
MAC = re.compile(r'#!?\[cfg(?:_attr)?\((?:all\(test, )?target_os = "macos"')
# A comment, a text, a raw text, a character: brackets in them don't count.
SKIP = re.compile(r'//[^\n]*|/\*.*?\*/|r(#*)".*?"\1|"(?:\\.|[^"\\])*"|\'(?:\\.[^\']*|[^\'\\])\'', re.S)


def end_of_item(s, i):
    """The end of what the attribute that starts at i belongs to."""
    if s.startswith("#!", i) or s.startswith("#[cfg_attr", i):
        return s.index("\n", i) + 1
    while m := re.compile(r'\s*(#\[[^\n]*\]\n|//[^\n]*\n)').match(s, i):
        i = m.end()
    head = s[i:i + 200].lstrip()
    to_semicolon = re.match(r'(pub )?(use|let|const|static|return|mod \w+;)', head)
    block = re.match(r'(pub )?(unsafe )?(fn|struct|enum|impl|mod|trait) ', head)
    field = re.match(r'(pub )?\w+: ', head)
    depth = 0
    while i < len(s):
        if m := SKIP.match(s, i):
            i = m.end()
            continue
        c = s[i]
        depth += c in "([{" or bool(field and c == "<")
        depth -= c in ")]}" or bool(field and c == ">")
        assert depth >= 0, "a gate that this script can't read: " + head[:80]
        i += 1
        if depth == 0 and (c == ";" or c == "," and not to_semicolon and not block or c == "}" and not to_semicolon and not re.match(r'\s*(else\b|[.;,?])', s[i:i + 40])):
            return i
    raise ValueError(head)


def as_before(s):
    while m := MAC.search(s):
        s = s[:m.start()] + s[end_of_item(s, m.start()):]
    s = s.replace('#[cfg(not(target_os = "macos"))]', "").replace('any(windows, target_os = "macos")', "windows").replace('target_os = "linux"', "unix")
    return lines(s)


def lines(s):
    return [l.rstrip() for l in s.splitlines() if l.strip()]


def manifest(s):
    s = re.sub(r'\[target\.\'cfg\(target_os = "macos"\)\'\.dependencies\]\n.*?(?=^\[)', "", s, flags=re.S | re.M)
    return lines(s.replace('target_os = "linux"', "unix"))


def lock(s):
    """The three libraries are named in our own entry; none is new, and no version changes."""
    ours = re.search(r'name = "psvr2-driverkit"\n.*?\n\n', s + "\n", re.S)
    return lines(s[:ours.start()] + re.sub(r' "objc2(-app-kit|-foundation)? [\d.]+",\n', "", ours[0]) + s[ours.end():])


def git(*a):
    return subprocess.run(["git", "-C", str(ROOT), *a], check=True, capture_output=True, text=True).stdout


def old(f):
    return git("show", f"{BASE}:{f}")


def undo(f, s):
    return manifest(s) if f.endswith("Cargo.toml") else lock(s) if f.endswith("Cargo.lock") else as_before(s)


changed = git("diff", "--name-only", "--no-renames", BASE, "--", "launcher-gui").split("\n")[:-1]
new = git("ls-files", "--others", "--exclude-standard", "--", "launcher-gui").split("\n")[:-1]
shared = [f for f in changed if not f.startswith("launcher-gui/src/macos/")]
stray = [f for f in new if not f.startswith("launcher-gui/src/macos/")]
bad = len(stray)
for f in stray:
    print(f"NEW, outside src/macos/: {f}")
for f in shared:
    try:
        before, after = lines(old(f)), undo(f, (ROOT / f).read_text())
    except (subprocess.CalledProcessError, FileNotFoundError):
        print(f"ADDED OR REMOVED: {f}")
        bad += 1
        continue
    diff = list(difflib.unified_diff(before, after, BASE, f, lineterm="", n=0))
    print(f"{'DIFFERENT' if diff else 'the same'}: {f}")
    print("\n".join(diff), end="\n" if diff else "")
    bad += bool(diff)
if "target_os" in old("launcher-gui/src/main.rs"):
    sys.exit("The base has gates of this kind itself: this script would misread them.")

if "--test" in sys.argv:
    tried = missed = 0
    for f in shared:
        s = (ROOT / f).read_text()
        want = lines(old(f))
        kept = [i for i, l in enumerate(s.splitlines()) if l.rstrip() in set(want) and len(l.strip()) > 12]
        for i in kept[:: max(1, len(kept) // 60)]:
            for change in (lambda l: [], lambda l: [l, l], lambda l: [l + " x"], lambda l: ['#[cfg(target_os = "macos")]', l]):
                all_lines = s.splitlines()
                all_lines[i:i + 1] = change(all_lines[i])
                tried += 1
                try:
                    unseen = undo(f, "\n".join(all_lines) + "\n") == want
                except (AssertionError, ValueError, TypeError):
                    unseen = False
                if unseen:
                    missed += 1
                    print(f"  not noticed, so it has to be a line of macOS's own: {f}:{i + 1}: {s.splitlines()[i].strip()}")
    print(f"{tried} changes tried, {missed} not noticed")

print("Linux and Windows get the same source as before." if not bad else f"{bad} file(s) differ")
sys.exit(bool(bad))
