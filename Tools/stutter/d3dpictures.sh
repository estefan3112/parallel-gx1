#!/bin/sh
# The Direct3D renderers' pictures: the corpus on a device with no window,
# on Direct3D 11 as a frontend of each version of the interface hands the
# device over and as one that clears the context after each picture, on
# Direct3D 12 on each version of its interface, with the options that reach
# the rest of the renderers (multisampling, the bounding box, the queries,
# EFB access and copies to RAM, textures decoded on the GPU, per-pixel
# lighting). The harness is built for Windows with MinGW and run under
# Wine, on its software devices where there is no GPU.
#
#    Tools/stutter/d3dpictures.sh <core.dll> [reference core.dll]
#
# Exits 0 and prints PASS when every run ends well and presents its
# pictures and, with a reference core, when the pictures are the
# reference's, where it presents any; 1 and FAIL otherwise. FRAMES (60) is
# the runs of each; WINE (wine) runs them and HOSTCC
# (x86_64-w64-mingw32-gcc) builds the harness.

set -e

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
CORE=$1
REF=$2
FRAMES=${FRAMES:-60}
OUT=${OUT:-$PWD/stutter-out}
CC=${CC:-cc}
HOSTCC=${HOSTCC:-x86_64-w64-mingw32-gcc}
WINE=${WINE:-wine}

if [ -z "$CORE" ]; then
   echo "usage: $0 <core.dll> [reference core.dll]" >&2
   exit 2
fi
case "$CORE" in /*) ;; *) CORE=$PWD/$CORE ;; esac
if [ -n "$REF" ]; then
   case "$REF" in /*) ;; *) REF=$PWD/$REF ;; esac
fi

mkdir -p "$OUT/wine"
INC="-isystem $ROOT/Externals/libretro-common/include"
INC="$INC -isystem $ROOT/Externals/Vulkan-Headers/include"
$CC -std=c89 -pedantic -Wall -Wextra -Wno-long-long -O2 -o "$OUT/gxgen" "$HERE/gxgen.c"
$HOSTCC -std=c89 -pedantic -Wall -Wextra -Wno-long-long -O2 $INC -DHAVE_D3D11 -DHAVE_D3D12 \
   -o "$OUT/stutter-d3d.exe" "$HERE/stutter.c" "$HERE/allocs.c" -ld3d11 -ld3d12
"$OUT/gxgen" "$OUT/corpus.dff" 2 > /dev/null

# Wine with nothing of the caller's environment, and a display if there is
# none
X=
if [ -z "$DISPLAY" ] && command -v xvfb-run > /dev/null; then
   X="xvfb-run -a"
fi

# run <core> <name> <renderer> <frontend: v2, v1 or clear> <options>: its
# pictures in <dir>/pictures.txt, how it ended in <dir>/rc.txt
run() {
   core=$1
   rdir="$OUT/d3d-$2"
   api=$3
   mode=$4
   shift 4
   [ "$mode" = v2 ] && mode=
   rm -rf "$rdir"
   mkdir -p "$rdir/system/parallel-gx1" "$rdir/save"
   cp -r "$ROOT/Data/Sys" "$rdir/system/parallel-gx1/Sys"
   cp "$core" "$rdir/core.dll"
   cp "$OUT/corpus.dff" "$rdir/corpus.dff"
   rc=0
   (cd "$rdir" && env -i HOME="$OUT/wine" PATH="$PATH" DISPLAY="$DISPLAY" \
      WINEPREFIX="$OUT/wine/prefix" WINEDEBUG=-all STUTTER_D3D11=$mode STUTTER_D3D12=$mode \
      $X "$WINE" "$OUT/stutter-d3d.exe" core.dll corpus.dff --backend "$api" \
      --frames "$FRAMES" --check --system system --save save \
      --opt dolphin_main_cpu_thread=disabled "$@" \
      < /dev/null > run.txt 2> log.txt) || rc=$?
   echo "$rc" > "$rdir/rc.txt"
   grep '^picture ' "$rdir/run.txt" | sed 's/^picture frame=[0-9]* //' > "$rdir/pictures.txt"
}

# a renderer, a frontend and the core options of each run
O="--opt dolphin_"
status=0
n=0
while read -r api frontend options; do
   n=$((n + 1))
   run "$CORE" "$n" "$api" "$frontend" $options
   dir="$OUT/d3d-$n"
   pictures=$(wc -l < "$dir/pictures.txt")
   rc=$(cat "$dir/rc.txt")
   what="$api $frontend $options"
   if [ "$rc" != 0 ]; then
      echo "d3dpictures $what: FAIL (ended with $rc; see $dir)"
      status=1
   elif [ "$pictures" -eq 0 ]; then
      echo "d3dpictures $what: FAIL (no pictures; see $dir)"
      status=1
   elif [ -z "$REF" ]; then
      echo "d3dpictures $what: PASS ($pictures pictures)"
   else
      run "$REF" "$n-ref" "$api" "$frontend" $options
      if cmp -s "$dir/pictures.txt" "$OUT/d3d-$n-ref/pictures.txt"; then
         echo "d3dpictures $what: PASS ($pictures pictures, the reference's)"
      elif [ ! -s "$OUT/d3d-$n-ref/pictures.txt" ]; then
         echo "d3dpictures $what: PASS ($pictures pictures; the reference presents none)"
      else
         echo "d3dpictures $what: FAIL (not the reference's pictures; see $dir)"
         status=1
      fi
   fi
done <<EOF
d3d11 v2
d3d11 v1
d3d11 clear
d3d11 v2 ${O}anti_aliasing=2 ${O}efb_scale=2
d3d11 v2 ${O}bbox_enabled=enabled ${O}per_queries_enable=enabled ${O}efb_access_enable=enabled
d3d11 v2 ${O}gpu_texture_decoding=enabled ${O}efb_to_texture=disabled
d3d11 v2 ${O}shader_compilation_mode=2 ${O}max_anisotropy=3 ${O}xfb_to_texture_enable=disabled
d3d11 v1 ${O}bbox_enabled=enabled ${O}per_queries_enable=enabled ${O}anti_aliasing=2
d3d11 clear ${O}bbox_enabled=enabled ${O}gpu_texture_decoding=enabled
d3d12 v2
d3d12 v1
d3d12 v2 ${O}anti_aliasing=2 ${O}efb_scale=2
d3d12 v2 ${O}bbox_enabled=enabled ${O}per_queries_enable=enabled ${O}efb_access_enable=enabled
d3d12 v2 ${O}gpu_texture_decoding=enabled ${O}efb_to_texture=disabled
d3d12 v2 ${O}shader_compilation_mode=2 ${O}max_anisotropy=3 ${O}xfb_to_texture_enable=disabled
d3d12 v1 ${O}bbox_enabled=enabled ${O}pixel_lighting=enabled ${O}anti_aliasing=2
EOF
exit $status
