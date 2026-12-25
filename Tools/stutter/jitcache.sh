#!/bin/sh
# The recompilers' block cache on its own: jitcache.c makes, runs, invalidates,
# suspends and gives up made-up blocks at random, and checks what is looked up
# and where the exits go.
#
#    Tools/stutter/jitcache.sh [seeds]
#
# Exits 0 and prints PASS when every check holds. By hand, for any change to
# Core/PowerPC/JitCommon/JitCache.c. No core is needed.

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
# as on x86-64, whose blocks can be closed, whatever this machine is
$CC -std=gnu89 -Wall -O1 -g -D_M_X86_64 -D_ARCH_64 $CFLAGS -I"$ROOT/Source/Core" \
   -isystem "$ROOT/Externals/libretro-common/include" -o "$OUT/jitcache$EXE" \
   "$HERE/jitcache.c" "$ROOT/Source/Core/Core/PowerPC/JitCommon/JitCache.c"

status=0
seed=1
while [ "$seed" -le "$SEEDS" ]; do
   "$OUT/jitcache$EXE" "$seed" || status=1
   seed=$((seed + 1))
done

[ $status -eq 0 ] && echo "jitcache: PASS"
exit $status
