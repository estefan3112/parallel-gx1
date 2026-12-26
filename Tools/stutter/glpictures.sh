#!/bin/sh
# The OpenGL renderer's pictures: the corpus on a context of EGL's with no
# window (Mesa's, in software where there is no GPU), at the highest
# version the driver has, at 3.3 and on OpenGL ES, as it is and with the
# options that reach the rest of the renderer (multisampling, the bounding
# box, the queries, EFB access and copies to RAM, textures decoded on the
# GPU).
#
#    Tools/stutter/glpictures.sh <core> [reference core]
#
# Exits 0 and prints PASS when every run presents its pictures and GL keeps
# no error of the core's calls, taking the renderer down included, and,
# with a reference core, when the pictures are the reference's; 1 and FAIL
# otherwise. FRAMES (100) is the runs of each.

set -e

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
CORE=$1
REF=$2
FRAMES=${FRAMES:-100}
OUT=${OUT:-$PWD/stutter-out}
CC=${CC:-cc}

if [ -z "$CORE" ]; then
   echo "usage: $0 <core> [reference core]" >&2
   exit 2
fi
case "$CORE" in /*) ;; *) CORE=$PWD/$CORE ;; esac
if [ -n "$REF" ]; then
   case "$REF" in /*) ;; *) REF=$PWD/$REF ;; esac
fi

mkdir -p "$OUT"
INC="-isystem $ROOT/Externals/libretro-common/include"
INC="$INC -isystem $ROOT/Externals/Vulkan-Headers/include"
$CC -std=c89 -pedantic -Wall -Wextra -Wno-long-long -O2 -o "$OUT/gxgen" "$HERE/gxgen.c"
$CC -std=c89 -pedantic -Wall -Wextra -Wno-long-long -O2 $INC -DHAVE_EGL -o "$OUT/stutter-gl" \
   "$HERE/stutter.c" "$HERE/allocs.c" -ldl -lpthread -lEGL
"$OUT/gxgen" "$OUT/corpus.dff" 2 > /dev/null

# run <core> <name> <GL version, or none> <options>: its pictures in <dir>/pictures.txt
run() {
   core=$1
   rdir="$OUT/gl-$2"
   version=$3
   shift 3
   rm -rf "$rdir"
   mkdir -p "$rdir/system/parallel-gx1" "$rdir/save"
   cp -r "$ROOT/Data/Sys" "$rdir/system/parallel-gx1/Sys"
   STUTTER_GL_VERSION=$version "$OUT/stutter-gl" "$core" "$OUT/corpus.dff" --backend gl \
      --frames "$FRAMES" --check --system "$rdir/system" --save "$rdir/save" \
      --opt dolphin_main_cpu_thread=disabled "$@" > "$rdir/run.txt" 2> "$rdir/log.txt" || true
   grep '^picture ' "$rdir/run.txt" | sed 's/^picture frame=[0-9]* //' > "$rdir/pictures.txt"
}

# a GL version, highest or es, and the core options of each run
O="--opt dolphin_"
status=0
n=0
while read -r version options; do
   n=$((n + 1))
   [ "$version" = highest ] && version=
   run "$CORE" "$n" "$version" $options
   dir="$OUT/gl-$n"
   pictures=$(wc -l < "$dir/pictures.txt")
   errors=$(sed -n 's/^gl errors=//p' "$dir/run.txt")
   what="${version:-highest} $options"
   if [ "$pictures" -eq 0 ]; then
      echo "glpictures $what: FAIL (no pictures; see $dir)"
      status=1
   elif [ "$errors" != 0 ]; then
      echo "glpictures $what: FAIL (GL errors: ${errors:-not counted}; see $dir)"
      status=1
   elif [ -z "$REF" ]; then
      echo "glpictures $what: PASS ($pictures pictures)"
   else
      run "$REF" "$n-ref" "$version" $options
      if cmp -s "$dir/pictures.txt" "$OUT/gl-$n-ref/pictures.txt"; then
         echo "glpictures $what: PASS ($pictures pictures, the reference's)"
      else
         echo "glpictures $what: FAIL (not the reference's pictures; see $dir)"
         status=1
      fi
   fi
done <<EOF
highest
3.3
highest ${O}anti_aliasing=2 ${O}efb_scale=2
3.3 ${O}bbox_enabled=enabled ${O}per_queries_enable=enabled ${O}efb_access_enable=enabled
highest ${O}gpu_texture_decoding=enabled ${O}efb_to_texture=disabled
highest ${O}shader_compilation_mode=2 ${O}max_anisotropy=3 ${O}xfb_to_texture_enable=disabled
es
es ${O}bbox_enabled=enabled ${O}per_queries_enable=enabled ${O}anti_aliasing=2
EOF

# The resolution changed while the game runs: another option changing with it
# (one the pictures do not show) must not set it back
T="--turn dolphin_"
turned="${O}efb_scale=1 ${T}efb_scale=2"
run "$CORE" native "" ${O}efb_scale=1
run "$CORE" scale "" $turned
run "$CORE" scale-and-more "" $turned \
   ${O}defer_efb_copies=enabled ${T}defer_efb_copies=disabled
if cmp -s "$OUT/gl-native/pictures.txt" "$OUT/gl-scale/pictures.txt"; then
   echo "glpictures: FAIL (the resolution did not change; see $OUT/gl-scale)"
   status=1
elif cmp -s "$OUT/gl-scale/pictures.txt" "$OUT/gl-scale-and-more/pictures.txt"; then
   echo "glpictures resolution changed with another option: PASS"
else
   echo "glpictures: FAIL (another option set the resolution back; see $OUT/gl-scale-and-more)"
   status=1
fi
exit $status
