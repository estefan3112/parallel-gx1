#!/bin/sh
# The disc images and what is on them: discimage.c makes discs up, writes them
# in every format there is, reads them back, whole and damaged, and checks that
# they are what they were.
#
#    Tools/stutter/discimage.sh [rounds] [seed]
#
# Exits 0 and prints PASS when they are. By hand, for any change to DiscIO, and
# also with
#
#    CFLAGS="-fsanitize=address,undefined -fno-sanitize-recover=all"
#    CFLAGS="-fsanitize=thread"
#
# No core is needed.

set -e

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
ROUNDS=${1:-12}
SEED=${2:-1}
OUT=${OUT:-$PWD/stutter-out}
CC=${CC:-cc}

mkdir -p "$OUT"
MACHINE=$($CC -dumpmachine 2>/dev/null || uname -m)
case "$MACHINE" in
   *mingw*) EXE=.exe; LIBS=; ARENA=Win ;;
   *darwin*) EXE=; LIBS="-DHAVE_MMAP"; ARENA=Darwin ;;
   *) EXE=; LIBS="-DHAVE_MMAP -lpthread -lm"; ARENA=Unix ;;
esac
case "$MACHINE" in
   arm64*|aarch64*) ARCH_FLAGS="-D_M_ARM_64 -march=armv8-a+crc" ;;
   *) ARCH_FLAGS="-D_M_X86_64" ;;
esac
SRC="$ROOT/Source/Core"
RETRO="$ROOT/Externals/libretro-common"
$CC -std=gnu89 -O2 -g $ARCH_FLAGS -D_ARCH_64 -DHAVE_THREADS -D_FILE_OFFSET_BITS=64 \
   -D_DEFAULT_SOURCE $CFLAGS -I"$SRC" \
   -isystem "$RETRO/include" -o "$OUT/discimage$EXE" "$HERE/discimage.c" "$SRC"/DiscIO/*.c \
   "$SRC/Core/IOS/ES/EsFormats.c" "$SRC/Common/CommonFuncs.c" "$SRC/Common/DFile.c" \
   "$SRC/Common/DynamicLibrary.c" "$SRC/Common/FileUtil.c" \
   "$SRC/Common/Hash.c" "$SRC/Common/MemArena$ARENA.c" "$SRC/Common/ParallelFor.c" \
   "$SRC/Common/RFile.c" "$SRC/Common/Thread.c" "$SRC/Common/ValueText.c" \
   "$RETRO/crypto/crypto.c" "$RETRO/compat/compat_strl.c" "$RETRO/compat/compat_strcasestr.c" \
   "$RETRO/compat/fopen_utf8.c" "$RETRO"/encodings/encoding_[cdrsux]*.c \
   "$RETRO/features/features_cpu.c" "$RETRO/file/file_path.c" "$RETRO/file/file_path_io.c" \
   "$RETRO/file/retro_dirent.c" "$RETRO"/formats/7z/r7z_lzma*.c "$RETRO/formats/rvz/rvz.c" \
   "$RETRO/hash/lrc_hash.c" "$RETRO/rthreads/rthreads.c" "$RETRO/rthreads/retro_eventcount.c" \
   "$RETRO/streams/file_stream.c" "$RETRO/string/rstrtod.c" "$RETRO/string/stdstring.c" \
   "$RETRO/time/rtime.c" \
   "$RETRO/vfs/vfs_implementation.c" $LIBS

if $RUN "$OUT/discimage$EXE" "$OUT/discimage.d" "$ROUNDS" "$SEED" $DIGEST; then
   echo "discimage: PASS"
else
   echo "discimage: FAIL"
   exit 1
fi
