#!/bin/sh
# The emulated machine's memory and its maps on the host: memmap.c changes the
# DBATs and the page table at random and looks at what the host has mapped,
# with the system's pages and as with larger ones.
#
#    Tools/stutter/memmap.sh [seeds]
#
# Exits 0 and prints PASS when every check holds. By hand, for any change to
# Core/HW/Memmap.c or Common/MemArena*.c. No core is needed.

set -e

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
SEEDS=${1:-3}
OUT=${OUT:-$PWD/stutter-out}
CC=${CC:-cc}

mkdir -p "$OUT"
case "$(uname -s)" in
   MINGW*|MSYS*) EXE=.exe; ARENA=Win; MORE="$ROOT/Source/Core/Common/DynamicLibrary.c" ;;
   Darwin) EXE=; ARENA=Darwin ;;
   *) EXE=; ARENA=Unix ;;
esac
case "$(uname -m)" in
   arm64|aarch64) ARCH="-D_M_ARM_64 -D_ARCH_64" ;;
   *) ARCH="-D_M_X86_64 -D_ARCH_64" ;;
esac
$CC -std=gnu89 -Wall -O1 -g $ARCH $CFLAGS -I"$ROOT/Source/Core" \
   -isystem "$ROOT/Externals/libretro-common/include" -o "$OUT/memmap$EXE" "$HERE/memmap.c" \
   "$ROOT/Source/Core/Common/MemArena$ARENA.c" "$ROOT/Source/Core/Common/PointerWrap.c" \
   "$ROOT/Source/Core/Common/CommonFuncs.c" \
   "$ROOT/Externals/libretro-common/compat/compat_strl.c" $MORE

status=0
seed=1
while [ "$seed" -le "$SEEDS" ]; do
   for size in 0 0x4000 0x10000; do
      "$OUT/memmap$EXE" "$size" "$seed" || status=1
   done
   seed=$((seed + 1))
done

[ $status -eq 0 ] && echo "memmap: PASS"
exit $status
