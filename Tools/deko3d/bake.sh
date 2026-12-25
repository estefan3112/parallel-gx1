#!/bin/sh
# Makes the deko3d renderer's shaders ahead, a set for each console:
#
#   DEKO3D_H=<deko3d.h> UAM2RT=<uam2 source> UAM2RT_LIB=<libuam2rt's directory> bake.sh [--check]
#
# deko3d.h is deko3d's own header (github.com/devkitPro/deko3d, include/). The
# core is built with DEKO_BAKE=1 and the mock, and draws Tools/stutter's
# made-up log with each of the settings the uber shaders are written by. The
# stages it made become baked/switch1.inc, by the core's own compiler, and
# baked/switch2.inc, by uam2's. To be run when the shared shaders, rslc or
# either compiler change: a stage that is no longer the same is not found, and
# compiled on the console. --check says how many stages that is and writes
# nothing (it needs no uam2). Environment: OUT (./deko3d-bake), JOBS (2).
set -e
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
common=$root/Externals/libretro-common
deko=$root/Source/Core/VideoBackends/Deko3D
[ -f "$DEKO3D_H" ] && { [ "$1" = --check ] || [ -f "$UAM2RT/include/uam2rt.h" ]; } || { sed -n '2,15p' "$0"; exit 2; }
mkdir -p "${OUT:=deko3d-bake}"
out=$(cd "$OUT" && pwd)
mkdir -p "$out/dk/include" "$out/dk/lib" "$out/obj" "$out/sys" "$out/save"
cp "$DEKO3D_H" "$out/dk/include/deko3d.h"
include="-I$out/dk/include -I$here -I$root/Source/Core -I$common/include"
${CC:-cc} -O2 -fPIC -shared $include -o "$out/dk/lib/libdeko3d.so" "$here/mock_api.c" \
   "$here/mock_draw.c" "$here/gm20b.c" -lm
${CC:-cc} -O2 -DHAVE_DEKO3D $include -I"$root/Externals/Vulkan-Headers/include" \
   -o "$out/stutter" "$root/Tools/stutter/stutter.c" "$root/Tools/stutter/allocs.c" \
   -L"$out/dk/lib" -Wl,-rpath,"$out/dk/lib" -ldeko3d -ldl -lm -lpthread
${CC:-cc} -O2 $include -o "$out/gxgen" "$root/Tools/stutter/gxgen.c" -lm
"$out/gxgen" "$out/corpus.dff" > /dev/null
make -C "$root" -j"${JOBS:-2}" HAVE_DEKO3D=1 DEKO_BAKE=1 DEKO3D_DIR="$out/dk" OBJ_DIR="$out/obj" \
   TARGET="$out/core.so" > "$out/build.log" 2>&1 || { tail -20 "$out/build.log"; exit 1; }

rm -rf "$out/spv"
n=0
# The stages drawn with at some settings, a directory to each
stages() {
   n=$((n + 1))
   dir=$out/spv/$(printf %02d $n)
   mkdir -p "$dir"
   options=
   for o in "$@"; do options="$options --opt dolphin_$o"; done
   DEKO_BAKE_DIR=$dir "$out/stutter" "$out/core.so" "$out/corpus.dff" --backend deko3d --frames 3 \
      --opt dolphin_main_cpu_thread=disabled --opt dolphin_shader_compilation_mode=1 $options \
      --system "$out/sys" --save "$out/save" > "$out/run.log" 2>&1 || { tail -20 "$out/run.log"; exit 1; }
}
for depth in enabled disabled; do
   for bbox in disabled enabled; do
      for light in disabled enabled; do
         for scale in 1 2; do
            stages fast_depth_calculation=$depth bbox_enabled=$bbox pixel_lighting=$light efb_scale=$scale
         done
      done
   done
done
for bbox in disabled enabled; do
   for scale in 1 2; do
      stages fast_texture_sampling=disabled bbox_enabled=$bbox efb_scale=$scale
   done
done
stages efb_scale=2 vertex_rounding=enabled
stages efb_scale=2 vertex_rounding=enabled pixel_lighting=enabled
stages efb_to_texture=disabled

if [ "$1" = --check ]; then
   bad=0
   for console in 1 2; do
      # {0x01234567u, 0x89abcdefu, ...}, a stage's key
      sed -n 's/^   {0x\([0-9a-f]*\)u, 0x\([0-9a-f]*\)u,.*/\1\2/p' "$deko/baked/switch$console.inc" | sort > "$out/have"
      find "$out/spv" -name '*.spv' | sed 's:.*/::; s/\.spv$//' | sort -u > "$out/need"
      missing=$(comm -13 "$out/have" "$out/need" | wc -l)
      echo "switch$console.inc: $(wc -l < "$out/need") stages needed, $missing not there"
      [ "$missing" -eq 0 ] || bad=1
   done
   exit $bad
fi
${CC:-cc} -O2 $include -o "$out/bake1" "$here/bake.c" "$deko"/Maxwell*.c \
   "$common/encodings/encoding_xxh64.c" -lm
${CC:-cc} -O2 -DDEKO_SWITCH2 $include -I"$UAM2RT/include" -o "$out/bake2" "$here/bake.c" \
   "$deko/spv_drako3d.c" "$common/encodings/encoding_xxh64.c" "$common/rthreads/rthreads.c" \
   -L"$UAM2RT_LIB" -Wl,-rpath,"$UAM2RT_LIB" -luam2rt -lpthread -lm
mkdir -p "$deko/baked"
"$out/bake1" "$deko/baked/switch1.inc" "$out"/spv/*
"$out/bake2" "$deko/baked/switch2.inc" "$out"/spv/*
