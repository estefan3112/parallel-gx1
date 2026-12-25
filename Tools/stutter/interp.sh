#!/bin/sh
# The interpreter's instructions on their own: interp.c runs them on made-up
# registers and checks what a DSI leaves, the quantized loads and stores, the
# sums with their carry, overflow and CR0, and the recompilers' constant
# propagation and division constants against it.
#
#    Tools/stutter/interp.sh [seeds]
#
# Exits 0 and prints PASS when every check holds. By hand, for any change to
# Core/PowerPC/Interpreter, ConstantPropagation or DivUtils. No core is needed.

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
   -isystem "$ROOT/Externals/libretro-common/include" -o "$OUT/interp$EXE" "$HERE/interp.c" \
   "$ROOT"/Source/Core/Core/PowerPC/Interpreter/*.c \
   "$ROOT/Source/Core/Core/PowerPC/JitCommon/ConstantPropagation.c" \
   "$ROOT/Source/Core/Core/PowerPC/JitCommon/DivUtils.c" \
   "$ROOT/Source/Core/Core/PowerPC/PPCTables.c" "$ROOT/Source/Core/Common/FloatUtils.c" -lm

status=0
seed=1
while [ "$seed" -le "$SEEDS" ]; do
   "$OUT/interp$EXE" "$seed" || status=1
   seed=$((seed + 1))
done

[ $status -eq 0 ] && echo "interp: PASS"
exit $status
