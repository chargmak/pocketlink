"""Builds a tiny Game Boy ROM that exercises the link cable.
Press A to become the clock master, B to become the slave. The master sends
0,1,2.. and the slave sends 0x80,0x81..; each stores what it receives at C000.
    make_link_rom.py <any-gb-rom-for-header> <out.gb>
"""
import sys

src = open(sys.argv[1], "rb").read()
rom = bytearray(32 * 1024)
rom[0x100:0x150] = src[0x100:0x150]
rom[0x100:0x104] = bytes([0x00, 0xC3, 0x50, 0x01])  # nop; jp $0150
rom[0x134:0x144] = b"LINK TEST".ljust(16, b"\0")
rom[0x146] = 0x00  # no SGB functions
rom[0x147] = 0x00
rom[0x148] = 0x00
rom[0x149] = 0x00

code = bytearray()
labels, fixups = {}, []

def emit(*b): code.extend(b)
def label(n): labels[n] = 0x150 + len(code)
def jr(op, n):  # relative jump to label
    emit(op, 0); fixups.append((len(code) - 1, n))

label("poll")
emit(0x3E, 0x10, 0xE0, 0x00)            # ld a,$10 ; ldh (P1),a  select buttons
emit(0xF0, 0x00, 0xF0, 0x00, 0xF0, 0x00)  # ldh a,(P1) x3 (settle)
emit(0x47)                               # ld b,a
emit(0xE6, 0x01); jr(0x28, "master")     # and 1 ; jr z,master   (A pressed)
emit(0x78, 0xE6, 0x02); jr(0x28, "slave")  # ld a,b ; and 2 ; jr z,slave (B pressed)
jr(0x18, "poll")

def loop(name, start, sc, delay):
    label(name)
    emit(0x06, start)                    # ld b,start
    emit(0x21, 0x00, 0xC0)               # ld hl,$C000
    label(name + "_loop")
    emit(0x78, 0xE0, 0x01)               # ld a,b ; ldh (SB),a
    emit(0x3E, sc, 0xE0, 0x02)           # ld a,sc ; ldh (SC),a
    label(name + "_wait")
    emit(0xF0, 0x02, 0xCB, 0x7F); jr(0x20, name + "_wait")  # ldh a,(SC); bit 7,a; jr nz
    emit(0xF0, 0x01, 0x22, 0x04)         # ldh a,(SB) ; ld (hl+),a ; inc b
    if delay:
        emit(0x0E, 0x00)                 # ld c,0
        label(name + "_delay")
        emit(0x0D); jr(0x20, name + "_delay")  # dec c ; jr nz
    emit(0x7C, 0xFE, 0xC1); jr(0x20, name + "_loop")  # ld a,h ; cp $C1 ; jr nz
    label(name + "_done")
    jr(0x18, name + "_done")

loop("master", 0x00, 0x81, True)
loop("slave", 0x80, 0x80, False)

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
