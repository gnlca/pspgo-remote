#!/usr/bin/env python3
"""Generates the chip_patches table of ark4-wifi.patch.

usage: chip_patch.py sceWlanFirmVoyager_driver.bin

The input is that module's memory, read from your own PSP on 6.61. It is Sony's code
and is not in this repository. The chip runs ARM Thumb and loads this image in blocks:
{ command, chip address, length, header CRC, data, data CRC }.
"""
import struct
import sys

IMAGE = 0x9B8


def crc(data):
    c = 0
    for x in data:
        c ^= x << 24
        for _ in range(8):
            c = ((c << 1) ^ 0x04C11DB7 if c & 0x80000000 else c << 1) & 0xFFFFFFFF
    return c


original = open(sys.argv[1], "rb").read()
image = bytearray(original)
blocks, p = [], IMAGE
while True:
    _, address, length = struct.unpack_from("<III", original, p)
    p += 16
    if not length:
        break
    assert struct.unpack_from(">I", original, p + length - 4)[0] == crc(original[p:p + length - 4])
    blocks.append((address, p, length - 4))
    p += length


def offset(address):
    found = [(a, p, n) for a, p, n in blocks if a <= address < a + n]
    assert len(found) == 1, hex(address)
    a, p, n = found[0]
    return p + address - a


def put(address, new, old=None):
    for i in range(0, len(new), 2):
        o = offset(address + i)
        assert old is None or original[o:o + 2] == old[i:i + 2], hex(address + i)
        image[o:o + 2] = new[i:i + 2]


def thumb(*code):
    return b"".join(struct.pack("<H", x) for x in code)


def word(x):
    return struct.pack("<I", x)


def bl(source, target):
    d = target - source - 4
    return thumb(0xF000 | (d >> 12 & 0x7FF), 0xF800 | (d >> 1 & 0x7FF))


STATE = 0xC0015180        # 2 while the chip is joining a network
TIMING = 0xC00146E8       # beacon interval at +0x30, DTIM period at +0x44
SETUP = 0xAE58            # called at the start of a join
PROBE = 0xC0004288        # sends a probe request
CAVE, CAVE_END = 0x4CFC, 0x4DAC  # body of test command 0x48, which the driver never sends

code = bytearray()


def here():
    return CAVE + len(code)


# Type of a probe response: 5 (beacon) while joining, else 0x2f as before. r1 = sp.
answer = here()
code += thumb(0x4669)                          # mov r1, sp
load_state = len(code); code += thumb(0)       # ldr r0, =STATE
code += thumb(0x7800, 0x2802, 0xD001,          # ldrb r0, [r0]; cmp r0, #2; beq 1f
              0x202F, 0x4770, 0x2005, 0x4770)  # movs r0, #0x2f; bx lr; 1: movs r0, #5; bx lr

# A probe response has no DTIM period (r0), so use 1. r1 = beacon interval, r5 = network.
interval = here()
code += thumb(0x2880, 0xD302,                  # cmp r0, #0x80; blo 1f
              0x2001, 0x2246, 0x52A8)          # movs r0, #1; movs r2, #0x46; strh r0, [r5, r2]
load_timing = len(code); code += thumb(0)      # 1: ldr r2, =TIMING
code += thumb(0x6450, 0x6311, 0x4770)          # str r0, [r2, #0x44]; str r1, [r2, #0x30]; bx lr

# Join request in r0, capability at r6: set up as before, then ask twice unless it is ad hoc.
ask = here()
code += thumb(0xB510, 0x7834) + bl(here() + 4, SETUP)  # push {r4, lr}; ldrb r4, [r6]; bl SETUP
code += thumb(0x07A4, 0xD403)                  # lsls r4, #30; bmi 1f
calls = len(code); code += bytes(8)            # bl far; bl far
code += thumb(0xBD10)                          # 1: pop {r4, pc}
while here() % 4:
    code += thumb(0x46C0)
far = here()                                   # bx pc; nop; ldr ip, [pc]; bx ip; .word PROBE
code += thumb(0x4778, 0x46C0) + word(0xE59FC000) + word(0xE12FFF1C) + word(PROBE | 1)
state_word = here(); code += word(STATE)
timing_word = here(); code += word(TIMING)


def load(at, register, literal):
    pc = (CAVE + at + 4) & ~3
    code[at:at + 2] = thumb(0x4800 | register << 8 | (literal - pc) // 4)


load(load_state, 0, state_word)
load(load_timing, 2, timing_word)
code[calls:calls + 4] = bl(CAVE + calls, far)
code[calls + 4:calls + 8] = bl(CAVE + calls + 4, far)
assert here() <= CAVE_END

put(0x4CF8, thumb(0x2001, 0x4770))                       # test command 0x48 now only returns 1
put(CAVE, bytes(code))
put(0x83BC, bl(0x83BC, answer), thumb(0x4669, 0x202F))
put(0xC0000650, word(ask | 1), word(SETUP | 1))          # far call to SETUP, used by the join only
put(0xC0000590, word(interval | 1), word(0x95C5))        # far call that stored the beacon interval
put(0xC0003AAE, thumb(0x46C0), thumb(0xD00C))            # accept a network without a DTIM period
put(0xC00015EE, thumb(0x2001), thumb(0x7800))            # join as 802.11g (ArnayG/psp-iphone-hotspot)

for _, p, n in blocks:
    if image[p:p + n] != original[p:p + n]:
        struct.pack_into(">I", image, p + n, crc(image[p:p + n]))
for o in range(0, len(original) - 3, 4):
    old, new = (struct.unpack_from("<I", x, o)[0] for x in (original, image))
    if old != new:
        print("    { 0x%05x, 0x%08x, 0x%08x }," % (o, old, new))
