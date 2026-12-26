#!/bin/sh
# The disc interface, the drive behind it and the thread that reads the disc:
# discdrive.c gives them made-up commands with made-up discs, and checks that
# they do what they did and when, and that a state of them goes on the same.
#
#    Tools/stutter/discdrive.sh [rounds] [seed]
#
# Exits 0 and prints PASS when they do. By hand, for any change to Core/HW/DVD
# but AMMediaboard.c, and also with
#
#    CFLAGS="-fsanitize=address,undefined -fno-sanitize-recover=all"
#    CFLAGS="-fsanitize=thread"
#
# No core is needed.

set -e

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
ROUNDS=${1:-200}
SEED=${2:-1}
OUT=${OUT:-$PWD/stutter-out}
CC=${CC:-cc}

mkdir -p "$OUT"
case "$(uname -s)" in
   MINGW*|MSYS*) EXE=.exe; LIBS= ;;
   *) EXE=; LIBS="-lpthread -lm" ;;
esac
MACHINE=$($CC -dumpmachine 2>/dev/null || uname -m)
case "$MACHINE" in
   arm64*|aarch64*) ARCH_FLAGS="-D_M_ARM_64" ;;
   *) ARCH_FLAGS="-D_M_X86_64" ;;
esac
SRC="$ROOT/Source/Core"
DVD="$SRC/Core/HW/DVD"
RETRO="$ROOT/Externals/libretro-common"
$CC -std=gnu89 -O2 -g $ARCH_FLAGS -D_ARCH_64 -DHAVE_THREADS -ffp-contract=off $CFLAGS -I"$SRC" \
   -isystem "$RETRO/include" -o "$OUT/discdrive$EXE" "$HERE/discdrive.c" "$DVD/DVDInterface.c" \
   "$DVD/DVDThread.c" "$DVD/DVDMath.c" "$DVD/FileMonitor.c" "$SRC/Core/HW/MMIO.c" \
   "$SRC/Core/HW/StreamADPCM.c" "$SRC/Common/PathList.c" "$SRC/Common/PointerWrap.c" \
   "$SRC/Common/WorkQueue.c" "$RETRO/rthreads/rthreads.c" "$RETRO/rthreads/retro_eventcount.c" \
   "$RETRO/compat/compat_strl.c" "$RETRO/string/stdstring.c" "$RETRO/encodings/encoding_utf.c" \
   $LIBS

if $RUN "$OUT/discdrive$EXE" "$ROUNDS" "$SEED"; then
   echo "discdrive: PASS"
else
   echo "discdrive: FAIL"
   exit 1
fi
