#!/bin/sh
# Rebuilds tests/link_gba.gba from tests/link_gba.s (needs clang + llvm-objcopy).
set -e
dir=$(dirname "$0")
tmp=$(mktemp -d)
clang --target=armv4t-none-eabi -c "$dir/link_gba.s" -o "$tmp/link.o"
llvm-objcopy -O binary -j .text "$tmp/link.o" "$tmp/link.bin"
python3 - "$tmp/link.bin" "$dir/link_gba.gba" <<'PY'
import sys
d = bytearray(open(sys.argv[1], "rb").read())
d[0xA0:0xAC] = b"LINKTEST".ljust(12, b"\0")
c = 0
for b in d[0xA0:0xBD]:
    c = (c - b) & 0xFF
d[0xBD] = (c - 0x19) & 0xFF
d += bytes(-len(d) % 1024)
open(sys.argv[2], "wb").write(d)
PY
rm -r "$tmp"
