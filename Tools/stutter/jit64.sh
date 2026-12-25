#!/bin/sh
# Jit64 on its own: jit64.c compiles made-up blocks of every instruction, for
# CPUs with and without each feature and with each setting, and checks that
# nothing complains, no register is left locked, and the code is the same when
# compiled again. The blocks are not run: regfuzz.sh does that.
#
#    Tools/stutter/jit64.sh [seeds]
#
# Exits 0 and prints PASS when every check holds. By hand, for any change to
# Core/PowerPC/Jit64 or Jit64Common. No core is needed. For x86-64 hosts.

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
   arm64|aarch64) echo "jit64: only for x86-64"; exit 0 ;;
esac
SRC="$ROOT/Source/Core"
PPC="$SRC/Core/PowerPC"
$CC -std=gnu89 -O1 -g -D_M_X86_64 -D_ARCH_64 $CFLAGS -I"$SRC" \
   -isystem "$ROOT/Externals/libretro-common/include" -o "$OUT/jit64$EXE" "$HERE/jit64.c" \
   "$PPC"/Jit64/*.c "$PPC"/Jit64/RegCache/*.c "$PPC"/Jit64Common/*.c "$PPC"/JitCommon/*.c \
   "$PPC"/Interpreter/*.c "$PPC/PPCAnalyst.c" "$PPC/PPCTables.c" "$PPC/CPUCoreBase.c" \
   "$SRC/Common/x64Emitter.c" "$SRC/Common/x64ABI.c" "$SRC/Common/FreeRangeSet.c" \
   "$SRC/Common/FloatUtils.c" -lm

status=0
seed=1
while [ "$seed" -le "$SEEDS" ]; do
   "$OUT/jit64$EXE" "$seed" || status=1
   seed=$((seed + 1))
done

[ $status -eq 0 ] && echo "jit64: PASS"
exit $status
