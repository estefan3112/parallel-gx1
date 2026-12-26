#!/bin/sh
# The vertex loaders: vertexloader.c decodes made-up vertices of made-up
# layouts by the code generated for each and by the C functions, and checks that
# both come to the same.
#
#    Tools/stutter/vertexloader.sh [layouts] [seed]
#
# Exits 0 and prints PASS when they always do. By hand, for any change to
# VideoCommon's VertexLoader files. No core is needed. The generated code is that
# of x86-64 there, and on ARM64, or from x86-64 with qemu, that of ARM64:
#
#    CC=aarch64-linux-gnu-gcc RUN="qemu-aarch64-static -L /usr/aarch64-linux-gnu" \
#       Tools/stutter/vertexloader.sh

set -e

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
LAYOUTS=${1:-20000}
SEED=${2:-1}
OUT=${OUT:-$PWD/stutter-out}
CC=${CC:-cc}

mkdir -p "$OUT"
case "$(uname -s)" in
   MINGW*|MSYS*) EXE=.exe ;;
   *) EXE= ;;
esac
MACHINE=$($CC -dumpmachine 2>/dev/null || uname -m)
SRC="$ROOT/Source/Core"
VIDEO="$SRC/VideoCommon"
case "$MACHINE" in
   arm64*|aarch64*)
      ARCH_FLAGS="-D_M_ARM_64"
      ARCH_SOURCES="$VIDEO/VertexLoaderARM64.c $SRC/Common/Arm64Emitter.c" ;;
   *)
      ARCH_FLAGS="-D_M_X86_64"
      ARCH_SOURCES="$VIDEO/VertexLoaderX64.c $SRC/Common/x64Emitter.c $SRC/Common/x64ABI.c" ;;
esac
$CC -std=gnu89 -O1 -g $ARCH_FLAGS -D_ARCH_64 $CFLAGS -I"$SRC" \
   -isystem "$ROOT/Externals/libretro-common/include" -o "$OUT/vertexloader$EXE" \
   "$HERE/vertexloader.c" "$VIDEO/VertexLoader.c" "$VIDEO/VertexLoaderSoft.c" $ARCH_SOURCES \
   "$SRC/Common/ObjectPool.c" "$SRC/Common/MemoryUtil.c" "$SRC/Common/CommonFuncs.c" \
   "$ROOT/Externals/libretro-common/compat/compat_strl.c"

if $RUN "$OUT/vertexloader$EXE" "$LAYOUTS" "$SEED"; then
   echo "vertexloader: PASS"
else
   echo "vertexloader: FAIL"
   exit 1
fi
