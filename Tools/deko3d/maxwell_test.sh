#!/bin/sh
# Builds maxwell_test and runs it over shaders/ and any SPIR-V given:
#
#   UAM=<uam> ENVYDIS=<envydis> SANITIZE=1 maxwell_test.sh [stage.spv ...]
#
# UAM is deko3d's own shader compiler (github.com/devkitPro/uam) built for this
# machine; with it, each shader in shaders/ is compared with the same one
# compiled by uam. A .spv with a .dksh of the same name beside it is compared
# with that. ENVYDIS is envytools' disassembler (github.com/envytools/envytools):
# with it, every word of code has to be one it knows. Without them, the shaders
# are compiled, their scheduling checked and run on the interpreter alone.
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
common="$root/Externals/libretro-common"
work=$(mktemp -d) || exit 1
trap 'rm -rf "$work"' EXIT
flags="-O2 -std=gnu89 -Wall -Wextra -Wdeclaration-after-statement -DRSLC_EXTENDED -DRSLC_NO_DXBC"
[ -n "$SANITIZE" ] && flags="$flags -g -O1 -fsanitize=address,undefined"
${CC:-cc} $flags -I"$root/Source/Core" -I"$common/include" -o "$work/maxwell_test" \
   "$here/maxwell_test.c" "$here/gm20b.c" "$root"/Source/Core/VideoBackends/Deko3D/Maxwell*.c \
   "$common"/gfx/shaders/rslc_*.c "$common"/compat/compat_strl.c -lm || exit 1
list=
for f in "$here"/shaders/*; do
   list="$list $f"
   name=$(basename "$f")
   if [ -n "$UAM" ] && [ "${name#zero_}" = "$name" ]; then
      stage=frag
      [ "${name##*.}" = vert ] && stage=vert
      # one set of bindings, OpenGL's name for the vertex
      sed 's/set = [0-9], //; s/gl_VertexIndex/gl_VertexID/' "$f" > "$work/$name"
      "$UAM" -s $stage -o "$work/$name.dksh" "$work/$name" || exit 1
      list="$list $work/$name.dksh"
   fi
done
for f in "$@"; do
   list="$list $f"
   [ -f "${f%.spv}.dksh" ] && list="$list ${f%.spv}.dksh"
done
mkdir "$work/out"
"$work/maxwell_test" -n "${RUNS:-300}" -o "$work/out" $list || exit 1
[ -n "$ENVYDIS" ] || exit 0
for f in "$work"/out/*; do
   # past the module's control section, the padding and the program header
   tail -c +385 "$f" > "$work/code"
   # the code ends at the branch to itself
   if "$ENVYDIS" -m gm107 -i -n "$work/code" | awk '/ bra 0x/ { n = $1; sub(":", "", n);
         sub("^0*", "", n); if ($0 ~ "bra 0x" n "$") exit } { print }' | grep -i unknown; then
      echo "$f: a word envydis does not know"
      exit 1
   fi
done
echo "envydis knows every word"
