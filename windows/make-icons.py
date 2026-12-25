#!/usr/bin/env python3
# Copyright 2026, Mehrab Kooner
# SPDX-License-Identifier: BSL-1.0
"""Windows' icon files from the app's own pictures (launcher-gui/assets/icon), pixel for pixel; needs Pillow and numpy.

  python windows/make-icons.py            writes windows/psvr2-driverkit.ico and windows/psvr2-driverkit-tray.ico
  python windows/make-icons.py --check F  compares the pictures in F (.ico) with the sources

The app has two drawings: icon-small.svg, simpler, for 16 to 32 pixels and the tray, and icon.svg from 48 up. Windows also
wants sizes there is no picture of: they're scaled from a larger picture of the drawing meant for that size.
"""
import io
import struct
import sys
from pathlib import Path

import numpy as np
from PIL import Image

HERE = Path(__file__).resolve().parent
ICONS = HERE.parent / "launcher-gui" / "assets" / "icon"
# size: the picture it is, or is scaled from
APP = {16: "16", 20: "tray-64", 24: "24", 32: "32", 40: "64", 48: "48", 64: "64", 128: "128", 256: "256"}
TRAY = {16: "16", 20: "tray-64", 24: "24", 28: "tray-64", 32: "32", 36: "tray-64", 40: "tray-64", 48: "tray-48", 64: "tray-64"}


def picture(size, name):
    image = Image.open(ICONS / f"{name}.png").convert("RGBA")
    if image.width != size:  # with the colours weighted by how solid they are, or the edges get dark
        image = image.convert("RGBa").resize((size, size), Image.LANCZOS).convert("RGBA")
    return image


def entry(image):
    """256: PNG, as Windows wants it. Else a bitmap: BGRA from the bottom up, then a mask nobody uses with 32 bits."""
    n = image.width
    if n >= 256:
        out = io.BytesIO()
        image.save(out, "PNG")
        return out.getvalue()
    pixels = np.asarray(image)[::-1, :, [2, 1, 0, 3]].tobytes()
    row = (n + 31) // 32 * 4
    clear = np.asarray(image)[::-1, :, 3] == 0
    mask = b"".join(np.packbits(line).tobytes().ljust(row, b"\0") for line in clear)
    return struct.pack("<IiiHHIIiiII", 40, n, 2 * n, 1, 32, 0, len(pixels) + len(mask), 0, 0, 0, 0) + pixels + mask


def ico(sizes):
    parts = [(n, entry(picture(n, name))) for n, name in sizes.items()]
    at = 6 + 16 * len(parts)
    head = struct.pack("<HHH", 0, 1, len(parts))
    for n, data in parts:
        head += struct.pack("<BBBBHHII", n % 256, n % 256, 0, 0, 1, 32, len(data), at)
        at += len(data)
    return head + b"".join(data for _, data in parts)


def read(data):
    """{size: RGBA pixels} of an .ico"""
    out = {}
    for i in range(struct.unpack_from("<H", data, 4)[0]):
        n, *_, length, at = struct.unpack_from("<BBBBHHII", data, 6 + 16 * i)
        n, part = n or 256, data[at : at + length]
        if part[:4] == b"\x89PNG":
            out[n] = np.asarray(Image.open(io.BytesIO(part)).convert("RGBA"))
        else:
            out[n] = np.frombuffer(part, np.uint8, n * n * 4, 40).reshape(n, n, 4)[::-1, :, [2, 1, 0, 3]]
    return out


def main():
    if len(sys.argv) == 3 and sys.argv[1] == "--check":
        found = read(Path(sys.argv[2]).read_bytes())
        sizes = TRAY if set(found) == set(TRAY) else APP
        good = set(found) == set(sizes)
        for n, name in sizes.items():
            same = n in found and np.array_equal(found[n], np.asarray(picture(n, name)))
            exact = Image.open(ICONS / f"{name}.png").width == n
            print(f"{n:4}: {'the same pixels as' if same else 'DIFFERS from'} {name}.png{'' if exact else ', scaled'}")
            good &= same
        sys.exit(0 if good else 1)
    for name, sizes in (("psvr2-driverkit", APP), ("psvr2-driverkit-tray", TRAY)):
        (HERE / f"{name}.ico").write_bytes(ico(sizes))
        print(f"{name}.ico: {', '.join(map(str, sizes))}")


main()
