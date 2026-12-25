#!/bin/sh
# The CPU's view of memory: mmu.c changes the BATs, the segments and the page
# table at random, and checks accesses, exceptions, the page table's entries
# and the host's mappings against a translation of its own.
#
#    Tools/stutter/mmu.sh [seeds]
#
# Exits 0 and prints PASS when every check holds. By hand, for any change to
# Core/PowerPC/MMU.c. No core is needed.

set -e

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
SEEDS=${1:-6}
OUT=${OUT:-$PWD/stutter-out}
CC=${CC:-cc}

mkdir -p "$OUT"
case "$(uname -s)" in
   MINGW*|MSYS*) EXE=.exe ;;
   *) EXE= ;;
esac
case "$(uname -m)" in
   arm64|aarch64) ARCH="-D_M_ARM_64 -D_ARCH_64" ;;
   *) ARCH="-D_M_X86_64 -D_ARCH_64" ;;
esac
$CC -std=gnu89 -Wall -O1 -g $ARCH $CFLAGS -I"$ROOT/Source/Core" \
   -isystem "$ROOT/Externals/libretro-common/include" -o "$OUT/mmu$EXE" "$HERE/mmu.c" \
   "$ROOT/Source/Core/Core/PowerPC/MMU.c" "$ROOT/Source/Core/Core/PowerPC/PPCCache.c" \
   "$ROOT/Source/Core/Common/PointerWrap.c"

status=0
seed=1
while [ "$seed" -le "$SEEDS" ]; do
   "$OUT/mmu$EXE" "$seed" || status=1
   seed=$((seed + 1))
done

[ $status -eq 0 ] && echo "mmu: PASS"
exit $status
