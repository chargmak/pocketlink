"""Builds a tiny Game Boy ROM that plays a steady square-wave tone, to check
that emulated sound actually reaches the app (not just silent samples).
    make_tone_rom.py <any-gb-rom-for-header> <out.gb>
"""
import sys

src = open(sys.argv[1], "rb").read()
rom = bytearray(32 * 1024)
rom[0x100:0x150] = src[0x100:0x150]          # entry point + logo + header
rom[0x100:0x104] = bytes([0x00, 0xC3, 0x50, 0x01])  # nop; jp $0150
rom[0x134:0x144] = b"TONE TEST".ljust(16, b"\0")
rom[0x147] = 0x00  # ROM only
rom[0x148] = 0x00  # 32 KB
rom[0x149] = 0x00  # no RAM
code = []
for reg, val in [(0x26, 0x80), (0x24, 0x77), (0x25, 0xFF), (0x11, 0x80),
                 (0x12, 0xF0), (0x13, 0x00), (0x14, 0x87)]:
    code += [0x3E, val, 0xE0, reg]  # ld a,val ; ldh (reg),a
code += [0x18, 0xFE]                # jr @
rom[0x150:0x150 + len(code)] = bytes(code)
x = 0
for b in rom[0x134:0x14D]:
    x = (x - b - 1) & 0xFF
rom[0x14D] = x
open(sys.argv[2], "wb").write(rom)
