#!/bin/sh
# The recompiler on its own: jit64.c compiles made-up blocks of every
# instruction, for CPUs with and without each feature and with each setting, and
# checks that nothing complains, no register is left locked, the code is the
# same when compiled again, and on ARM64 that a fault patches the right access. The blocks are not run: regfuzz.sh does that.
#
#    Tools/stutter/jit64.sh [seeds]
#
# Exits 0 and prints PASS when every check holds. By hand, for any change to
# Core/PowerPC/Jit64, Jit64Common or JitArm64. No core is needed. Jit64 on
# x86-64; JitArm64 on ARM64, or from x86-64 with qemu:
#
#    CC=aarch64-linux-gnu-gcc RUN="qemu-aarch64-static -L /usr/aarch64-linux-gnu" \
#       Tools/stutter/jit64.sh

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
MACHINE=$($CC -dumpmachine 2>/dev/null || uname -m)
SRC="$ROOT/Source/Core"
PPC="$SRC/Core/PowerPC"
case "$MACHINE" in
   arm64*|aarch64*)
      ARCH_FLAGS="-D_M_ARM_64"
      ARCH_SOURCES="$(ls "$PPC"/JitArm64/*.c) $SRC/Common/Arm64Emitter.c" ;;
   *)
      ARCH_FLAGS="-D_M_X86_64"
      ARCH_SOURCES="$(ls "$PPC"/Jit64/*.c "$PPC"/Jit64/RegCache/*.c "$PPC"/Jit64Common/*.c)
         $SRC/Common/x64Emitter.c $SRC/Common/x64ABI.c" ;;
esac
$CC -std=gnu89 -O1 -g $ARCH_FLAGS -D_ARCH_64 $CFLAGS -I"$SRC" \
   -isystem "$ROOT/Externals/libretro-common/include" -o "$OUT/jit64$EXE" "$HERE/jit64.c" \
   $ARCH_SOURCES "$PPC"/JitCommon/*.c "$PPC"/Interpreter/*.c "$PPC/PPCAnalyst.c" \
   "$PPC/PPCTables.c" "$PPC/CPUCoreBase.c" "$SRC/Common/FreeRangeSet.c" \
   "$SRC/Common/FloatUtils.c" -lm

status=0
seed=1
while [ "$seed" -le "$SEEDS" ]; do
   $RUN "$OUT/jit64$EXE" "$seed" || status=1
   seed=$((seed + 1))
done

[ $status -eq 0 ] && echo "jit64: PASS"
exit $status
