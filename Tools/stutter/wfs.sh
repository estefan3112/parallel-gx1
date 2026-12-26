#!/bin/sh
# WFS, the file system of titles that install to a USB drive, and what installs
# them: wfs.c makes the requests a title would, and checks what comes of them.
#
#    Tools/stutter/wfs.sh [rounds] [seed]
#
# Exits 0 and prints PASS when all is as it should be. By hand, for any change to
# Core/IOS/WFS, and also with
#
#    CFLAGS="-fsanitize=address,undefined -fno-sanitize-recover=all"
#
# No core is needed. CC builds for another machine and RUN runs it there, as in
# fpurc.sh.

set -e

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
ROUNDS=${1:-6}
SEED=${2:-1}
OUT=${OUT:-$PWD/stutter-out}
CC=${CC:-cc}

mkdir -p "$OUT"
MACHINE=$($CC -dumpmachine 2>/dev/null || uname -m)
case "$MACHINE" in
   *mingw*) EXE=.exe; LIBS= ;;
   *) EXE=; LIBS="-DHAVE_MMAP -lpthread -lm" ;;
esac
case "$MACHINE" in
   arm64*|aarch64*) ARCH_FLAGS="-D_M_ARM_64 -march=armv8-a+crc" ;;
   *) ARCH_FLAGS="-D_M_X86_64" ;;
esac
SRC="$ROOT/Source/Core"
RETRO="$ROOT/Externals/libretro-common"
$CC -std=gnu89 -Wall -O2 -g $ARCH_FLAGS -D_ARCH_64 -DHAVE_THREADS -D_FILE_OFFSET_BITS=64 \
   -D_DEFAULT_SOURCE $CFLAGS -I"$SRC" -isystem "$RETRO/include" -o "$OUT/wfs$EXE" \
   "$HERE/wfs.c" "$SRC"/Core/IOS/WFS/*.c "$SRC/Core/IOS/ES/EsFormats.c" \
   "$SRC/Common/CommonFuncs.c" "$SRC/Common/FileUtil.c" "$SRC/Common/NandPaths.c" \
   "$SRC/Common/RFile.c" "$SRC/Common/ValueText.c" \
   "$RETRO/crypto/crypto.c" "$RETRO/compat/compat_strl.c" "$RETRO/compat/compat_strcasestr.c" \
   "$RETRO/compat/fopen_utf8.c" "$RETRO"/encodings/encoding_utf.c \
   "$RETRO/features/features_cpu.c" "$RETRO/file/file_path.c" "$RETRO/file/file_path_io.c" \
   "$RETRO/file/retro_dirent.c" "$RETRO/hash/lrc_hash.c" "$RETRO/string/rstrtod.c" \
   "$RETRO/string/stdstring.c" "$RETRO/streams/file_stream.c" \
   "$RETRO/rthreads/rthreads.c" "$RETRO/rthreads/retro_eventcount.c" "$RETRO/time/rtime.c" \
   "$RETRO/vfs/vfs_implementation.c" $LIBS

if $RUN "$OUT/wfs$EXE" "$OUT/wfs.d" "$ROUNDS" "$SEED" $DIGEST; then
   echo "wfs: PASS"
else
   echo "wfs: FAIL"
   exit 1
fi
