#!/bin/sh
# The DSP's recompiler against its interpreter: dspjit.c runs made-up programs
# by both, a block or some thousand cycles at a time, and checks that they come
# to the same registers, stacks, memory, hardware registers and exceptions.
#
#    Tools/stutter/dspjit.sh [programs]
#
# Exits 0 and prints PASS when they always do. By hand, for any change to
# Core/DSP. No core is needed. x86-64 only, where the recompiler is.

set -e

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
PROGRAMS=${1:-200}
OUT=${OUT:-$PWD/stutter-out}
CC=${CC:-cc}

mkdir -p "$OUT"
case "$(uname -s)" in
   MINGW*|MSYS*) EXE=.exe ;;
   *) EXE= ;;
esac
SRC="$ROOT/Source/Core"
DSP="$SRC/Core/DSP"
$CC -std=gnu89 -O1 -g -D_M_X86_64 -D_ARCH_64 $CFLAGS -I"$SRC" \
   -isystem "$ROOT/Externals/libretro-common/include" -o "$OUT/dspjit$EXE" "$HERE/dspjit.c" \
   "$DSP"/*.c "$DSP"/Interpreter/*.c "$DSP"/Jit/x64/*.c \
   "$SRC/Common/x64Emitter.c" "$SRC/Common/x64ABI.c" "$SRC/Common/MemoryUtil.c" \
   "$SRC/Common/CommonFuncs.c" "$ROOT/Externals/libretro-common/compat/compat_strl.c"

if $RUN "$OUT/dspjit$EXE" "$PROGRAMS"; then
   echo "dspjit: PASS"
else
   echo "dspjit: FAIL"
   exit 1
fi
