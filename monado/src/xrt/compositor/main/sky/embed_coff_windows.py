#!/usr/bin/env python3
# Copyright 2026, PSVR2-DriverKit contributors
# SPDX-License-Identifier: BSL-1.0
"""Wraps a file in an x64 COFF object: MSVC's stand-in for the .incbin in comp_sky_image.c.

Usage: embed_coff_windows.py INPUT SYMBOL OUTPUT. Defines SYMBOL_data and SYMBOL_end.
"""

import struct
import sys


def main():
    source, symbol, output = sys.argv[1:]
    with open(source, "rb") as f:
        data = f.read()
    raw = data + b"\0"

    headers = 20 + 40
    strings = b""
    symbols = b""
    for name, value in ((symbol + "_data", 0), (symbol + "_end", len(data))):
        # Name (offset in the string table), value, section 1, no type, external, no auxiliary records.
        symbols += struct.pack("<IIIhHBB", 0, 4 + len(strings), value, 1, 0, 2, 0)
        strings += name.encode("ascii") + b"\0"

    with open(output, "wb") as f:
        f.write(struct.pack("<HHIIIHH", 0x8664, 1, 0, headers + len(raw), 2, 0, 0))
        # Initialized, read only, aligned to 16.
        f.write(struct.pack("<8sIIIIIIHHI", b".rdata", 0, 0, len(raw), headers, 0, 0, 0, 0, 0x40500040))
        f.write(raw + symbols + struct.pack("<I", 4 + len(strings)) + strings)


main()
