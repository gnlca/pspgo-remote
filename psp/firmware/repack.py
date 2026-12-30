#!/usr/bin/env python3
"""usage: repack.py input/FLASH0.ARK module output/FLASH0.ARK

Replaces ark_pspcompat.prx and copies every other file as it is.
"""
import struct
import sys

NAME = b"/kd/ark_pspcompat.prx"
source, module, target = sys.argv[1:]
data, new = open(source, "rb").read(), open(module, "rb").read()
count, = struct.unpack_from("<I", data)
out, p, replaced = data[:4], 4, 0
for _ in range(count):
    size, length = struct.unpack_from("<IB", data, p)
    p += 5
    name, body = data[p:p + length], data[p + length:p + length + size]
    p += length + size
    if name == NAME:
        body, replaced = new, replaced + 1
    out += struct.pack("<IB", len(body), length) + name + body
if replaced != 1 or p != len(data):
    sys.exit("This is not an ARK-4 FLASH0.ARK.")
open(target, "wb").write(out)
