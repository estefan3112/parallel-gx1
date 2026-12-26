#!/bin/sh
# The DSP HLE's microcodes: hleucode.c runs each on made-up programs, and checks
# that they make the samples and mails they did, that a state of them goes on the
# same, and that programs with anything wrong in them end.
#
#    Tools/stutter/hleucode.sh [rounds] [seed]
#
# Exits 0 and prints PASS when they do. By hand, for any change to
# Core/HW/DSPHLE, and also with
#
#    CFLAGS="-fsanitize=address,undefined -fno-sanitize-recover=all"
#
# No core is needed.

set -e

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
ROUNDS=${1:-10}
SEED=${2:-1}
OUT=${OUT:-$PWD/stutter-out}
CC=${CC:-cc}

mkdir -p "$OUT"
case "$(uname -s)" in
   MINGW*|MSYS*) EXE=.exe ;;
   *) EXE= ;;
esac
MACHINE=$($CC -dumpmachine 2>/dev/null || uname -m)
case "$MACHINE" in
   arm64*|aarch64*) ARCH_FLAGS="-D_M_ARM_64" ;;
   *) ARCH_FLAGS="-D_M_X86_64" ;;
esac
SRC="$ROOT/Source/Core"
HLE="$SRC/Core/HW/DSPHLE"
$CC -std=gnu89 -O2 -g $ARCH_FLAGS -D_ARCH_64 $CFLAGS -I"$SRC" \
   -isystem "$ROOT/Externals/libretro-common/include" -o "$OUT/hleucode$EXE" \
   "$HERE/hleucode.c" "$HLE/DSPHLE.c" "$HLE/MailHandler.c" "$HLE/UCodes/UCodes.c" \
   "$HLE/UCodes/GBA.c" "$HLE/UCodes/AX.c" "$HLE/UCodes/AXWii.c" "$HLE/UCodes/ASnd.c" \
   "$HLE/UCodes/AESnd.c" "$HLE/UCodes/Zelda.c" "$SRC/Core/DSP/DSPAccelerator.c" \
   "$SRC/Common/PointerWrap.c" "$ROOT/Externals/libretro-common/compat/compat_strl.c"

if $RUN "$OUT/hleucode$EXE" "$ROUNDS" "$SEED"; then
   echo "hleucode: PASS"
else
   echo "hleucode: FAIL"
   exit 1
fi
