#!/bin/sh
# Builds renderer_test and runs it: DEKO3D_H=<deko3d.h> renderer_test.sh
# [seed ...], deko3d.h being deko3d's own header (pictures.sh). SANITIZE=1
# builds it with the address and undefined behaviour sanitizers.
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
common="$root/Externals/libretro-common"
core="$root/Source/Core"
[ -f "$DEKO3D_H" ] || { sed -n '2,5p' "$0"; exit 2; }
work=$(mktemp -d) || exit 1
trap 'rm -rf "$work"' EXIT
cp "$DEKO3D_H" "$work/deko3d.h"
flags="-O2 -Wall -Wextra -Wdeclaration-after-statement -DHAVE_THREADS -DRSLC_EXTENDED"
flags="$flags -DRSLC_BUILD -DRSLC_NO_DXBC"
[ -n "$SANITIZE" ] && flags="$flags -g -O1 -fsanitize=address,undefined"
${CC:-cc} $flags -I"$work" -I"$here" -I"$core" -I"$common/include" -o "$work/renderer_test" \
   "$here/renderer_test.c" "$here/mock_api.c" "$here/mock_draw.c" "$here/gm20b.c" \
   "$core"/VideoBackends/Deko3D/DK*.c "$core"/VideoBackends/Deko3D/Maxwell*.c "$core/Common/ObjectPool.c" "$core/VideoCommon/GfxBackend.c" \
   "$core/VideoCommon/ShaderArena.c" "$core/VideoCommon/ShaderBuild.c" \
   "$core/VideoCommon/ShaderText.c" "$common"/gfx/shaders/rslc_*.c \
   "$common/encodings/encoding_rzstd.c" "$common/encodings/encoding_xxh64.c" \
   "$common/rthreads/rthreads.c" "$common/compat/compat_strl.c" -lm -lpthread || exit 1
for seed in ${*:-1 2 3}; do
   "$work/renderer_test" "$seed" || exit 1
done
