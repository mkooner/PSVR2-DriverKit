#!/usr/bin/env python3
# Copyright 2026, PSVR2-DriverKit contributors
# SPDX-License-Identifier: BSL-1.0
"""TEST ONLY: makes a Windows console .exe of one x86_64 object of clang's, so the Mac needs no Windows linker.

link_exe.py in.obj out.exe    entry point "start"; every __imp_ name comes from KERNEL32.dll; fixed address.
"""
import struct
import sys

BASE, PAGE, FILE = 0x140000000, 0x1000, 0x200
up = lambda n, a: (n + a - 1) // a * a
obj = open(sys.argv[1], "rb").read()
_, nsec, _, symtab, nsym, _, _ = struct.unpack_from("<HHIIIHH", obj)
strings = symtab + 18 * nsym
text = lambda at: obj[at : obj.index(b"\0", at)].decode()

sections, rva = [], PAGE
for i in range(nsec):
    raw, _, _, size, data, relocs, _, nrel, _, flags = struct.unpack_from("<8sIIIIIIHHI", obj, 20 + 40 * i)
    name = raw.rstrip(b"\0").decode()
    name = text(strings + int(name[1:])) if name.startswith("/") else name
    keep = size and not flags & 0x02000A00 and not name.startswith((".debug", ".pdata", ".xdata", ".llvm"))
    body = bytearray(size) if flags & 0x80 else bytearray(obj[data : data + size])
    sections.append(dict(name=name, body=body, relocs=relocs, nrel=nrel, flags=flags, rva=rva if keep else None))
    if keep:
        rva += up(size, PAGE)

symbols, imports, i = [], [], 0
while i < nsym:
    raw, value, sec, _, _, aux = struct.unpack_from("<8sIhHBB", obj, symtab + 18 * i)
    name = text(strings + struct.unpack("<I", raw[4:])[0]) if raw[:4] == b"\0" * 4 else raw.rstrip(b"\0").decode()
    symbols += [(name, value, sec)] + [None] * aux
    if sec == 0 and name.startswith("__imp_"):
        imports.append(name[6:])
    i += 1 + aux

# The import table: directory, lookup list, address list, names.
n, at = len(imports), rva
lookup, address = 40, 40 + 8 * (n + 1)
names, table = address + 8 * (n + 1), b""
hints = []
for name in imports:
    hints.append(at + names + len(table))
    table += b"\0\0" + name.encode() + b"\0" * (2 - len(name) % 2)
dll = at + names + len(table)
thunks = b"".join(struct.pack("<Q", h) for h in hints) + bytes(8)
idata = struct.pack("<IIIII", at + lookup, 0, 0, dll, at + address) + bytes(20) + thunks * 2 + table + b"KERNEL32.dll\0"
where = {"__imp_" + name: at + address + 8 * k for k, name in enumerate(imports)}


def target(symbol):
    name, value, sec = symbol
    if sec > 0 and sections[sec - 1]["rva"] is not None:
        return sections[sec - 1]["rva"] + value
    if name in where:
        return where[name]
    sys.exit(f"not found: {name}")


entry = next(target(s) for s in symbols if s and s[0] == "start")
for s in sections:
    for k in range(s["nrel"] if s["rva"] is not None else 0):
        spot, index, kind = struct.unpack_from("<IIH", obj, s["relocs"] + 10 * k)
        to = target(symbols[index])
        if kind == 1:  # ADDR64
            struct.pack_into("<Q", s["body"], spot, struct.unpack_from("<Q", s["body"], spot)[0] + BASE + to)
        elif 4 <= kind <= 9:  # REL32, REL32_1 to _5
            add = struct.unpack_from("<i", s["body"], spot)[0]
            struct.pack_into("<i", s["body"], spot, add + to - (s["rva"] + spot + 4 + kind - 4))
        else:
            sys.exit(f"relocation {kind} isn't handled")

out = [(s["name"][:8], s["rva"], s["body"], s["flags"]) for s in sections if s["rva"] is not None]
out.append((".idata", at, bytearray(idata), 0xC0000040))
header = up(64 + 24 + 240 + 40 * len(out), FILE)
image, heads, place = b"", b"", header
for name, start, body, flags in out:
    size = up(len(body), FILE)
    heads += struct.pack("<8sIIIIIIHHI", name.encode(), len(body), start, size, place, 0, 0, 0, 0, flags & 0xE00000E0)
    image += bytes(body) + bytes(size - len(body))
    place += size
optional = struct.pack("<HBBIIIIIQIIHHHHHHIIIIHHQQQQII", 0x20B, 14, 0, 0, 0, 0, entry, PAGE, BASE, PAGE, FILE, 6, 0, 0, 0,
                       6, 0, 0, at + up(len(idata), PAGE), header, 0, 3, 0x100, 1 << 20, 1 << 16, 1 << 20, 1 << 12, 0, 16)  # fmt: skip
optional += struct.pack("<II", 0, 0) + struct.pack("<II", at, 40) + bytes(8 * 14)
start = b"MZ" + bytes(58) + struct.pack("<I", 64)
start += b"PE\0\0" + struct.pack("<HHIIIHH", 0x8664, len(out), 0, 0, 0, len(optional), 0x23) + optional + heads
open(sys.argv[2], "wb").write(start + bytes(header - len(start)) + image)
