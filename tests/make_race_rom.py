"""Builds a Game Boy ROM whose two consoles fight over who drives the link
cable, like Pokemon's trade/battle handshake: each listens with the external
clock for a while (how long depends on DIV and the buttons held), then tries
to send with its own clock. Received bytes go to a ring at C000.
    make_race_rom.py <any-gb-rom-for-header> <out.gb>
"""
import sys

src = open(sys.argv[1], "rb").read()
rom = bytearray(32 * 1024)
rom[0x100:0x150] = src[0x100:0x150]
rom[0x100:0x104] = bytes([0x00, 0xC3, 0x50, 0x01])  # nop; jp $0150
rom[0x134:0x144] = b"RACE TEST".ljust(16, b"\0")
for a in (0x143, 0x146, 0x147, 0x148, 0x149):
    rom[a] = 0x00

code = bytearray()
labels, fixups = {}, []

def emit(*b): code.extend(b)
def label(n): labels[n] = 0x150 + len(code)
def jr(op, n):
    emit(op, 0); fixups.append((len(code) - 1, n))

emit(0x21, 0x00, 0xC0)                     # ld hl,$C000
emit(0x06, 0x00)                           # ld b,0   (byte to send)
label("loop")
# listen: SB=b, SC=$80 (external clock)
emit(0x78, 0xE0, 0x01, 0x3E, 0x80, 0xE0, 0x02)
# timeout c = (DIV xor buttons) & $3F, plus 8
emit(0x3E, 0x10, 0xE0, 0x00, 0xF0, 0x00, 0xF0, 0x00)  # select buttons, read P1
emit(0x57)                                 # ld d,a
emit(0xF0, 0x04, 0xAA, 0xE6, 0x3F, 0xC6, 0x08, 0x4F)  # ldh a,(DIV); xor d; and $3F; add 8; ld c,a
label("listen")
emit(0xF0, 0x02, 0xCB, 0x7F); jr(0x28, "got")  # ldh a,(SC); bit 7,a; jr z,got
emit(0x1E, 0x20)                           # ld e,$20
label("spin")
emit(0x1D); jr(0x20, "spin")               # dec e; jr nz
emit(0x0D); jr(0x20, "listen")             # dec c; jr nz,listen
# nobody drove the clock: try ourselves (SC=$81)
emit(0x78, 0xE0, 0x01, 0x3E, 0x81, 0xE0, 0x02)
label("send")
emit(0xF0, 0x02, 0xCB, 0x7F); jr(0x20, "send")
label("got")
emit(0xF0, 0x01, 0x22)                     # ldh a,(SB); ld (hl+),a
emit(0x7C, 0xFE, 0xC1); jr(0x20, "nowrap") # ld a,h; cp $C1; jr nz
emit(0x26, 0xC0)                           # ld h,$C0
label("nowrap")
emit(0x04)                                 # inc b
jr(0x18, "loop")

for pos, n in fixups:
    off = labels[n] - (0x150 + pos + 1)
    assert -128 <= off < 128, n
    code[pos] = off & 0xFF
rom[0x150:0x150 + len(code)] = code
x = 0
for b in rom[0x134:0x14D]:
    x = (x - b - 1) & 0xFF
rom[0x14D] = x
open(sys.argv[2], "wb").write(rom)
