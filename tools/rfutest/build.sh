#!/bin/sh
# Builds rfutest.gba: a tiny test game for PocketLink's virtual Wireless
# Adapter, using the wireless library from Pokemon Emerald (librfu, from the
# pret/pokeemerald decompilation, downloaded at build time and not kept here).
# Player 0 hosts; the others search, join and swap data every frame. The game
# writes its progress at 0x02000000 (see tests/wireless_test.cpp).
#   ZIG=/path/to/zig tools/rfutest/build.sh [out.gba] [librfu version: 1026 Emerald, 1024 FireRed]
# zig: "pip install ziglang" gives one (python -m ziglang).
set -e
here=$(cd "$(dirname "$0")" && pwd)
out=${1:-$PWD/rfutest.gba}
ver=${2:-1026}
ZIG=${ZIG:-zig}
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
mkdir -p "$work/src" "$work/inc/gba"
base=https://raw.githubusercontent.com/pret/pokeemerald/master
for f in librfu_stwi.c librfu_intr.c librfu_sio32id.c librfu_rfu.c librfu_stwi_private.h librfu_ll_private.h; do
  curl -sfL -o "$work/src/$f" "$base/src/$f"
done
curl -sfL -o "$work/src/librfu.h" "$base/include/librfu.h"
for f in types.h defines.h io_reg.h macro.h syscall.h; do
  curl -sfL -o "$work/inc/gba/$f" "$base/include/gba/$f"
done
sed -i "s/#define LIBRFU_VERSION 1026/#define LIBRFU_VERSION $ver/" "$work/src/librfu.h"
cp "$here/inc/global.h" "$work/inc/"
: > "$work/inc/main.h"
F="-target thumb-freestanding-eabi -mcpu=arm7tdmi -Os -ffreestanding -fno-builtin -I$work/inc -I$work/src -Wno-visibility"
for f in librfu_stwi librfu_intr librfu_sio32id librfu_rfu; do
  $ZIG cc $F -w -c "$work/src/$f.c" -o "$work/$f.o"
done
$ZIG cc $F -c "$here/main.c" -o "$work/main.o"
$ZIG cc $F -c "$here/sys.c" -o "$work/sys.o"
$ZIG cc -target arm-freestanding-eabi -mcpu=arm7tdmi -c "$here/crt0.s" -o "$work/crt0.o"
$ZIG cc -target thumb-freestanding-eabi -mcpu=arm7tdmi -nostdlib -T "$here/link.ld" \
  "$work/crt0.o" "$work/main.o" "$work/sys.o" "$work"/librfu_*.o -o "$work/rfutest.elf"
$ZIG objcopy -O binary "$work/rfutest.elf" "$out"
# Mark it as a GBA game (fixed header byte), so PocketLink treats it as one.
printf '\226' | dd of="$out" bs=1 seek=178 conv=notrunc 2>/dev/null
echo "built $out"
