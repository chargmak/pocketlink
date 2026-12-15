"""Copy a GB ROM and mark it as MBC1+RAM+BATTERY with 8 KB SRAM (fixes the header checksum)."""
import sys

data = bytearray(open(sys.argv[1], "rb").read())
data[0x147] = 0x03
data[0x149] = 0x02
c = 0
for i in range(0x134, 0x14D):
    c = (c - data[i] - 1) & 0xFF
data[0x14D] = c
open(sys.argv[2], "wb").write(data)
