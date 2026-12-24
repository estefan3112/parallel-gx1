#!/bin/sh
# Draws a FIFO log with the deko3d renderer on this machine and compares its
# pictures with the Vulkan renderer's:
#
#   DEKO3D_H=<deko3d.h> pictures.sh <log.dff> [stutter options ...]
#
# deko3d.h is deko3d's own header (github.com/devkitPro/deko3d, include/). The
# library is the mock here: it draws in software, by the Maxwell code of the
# shaders, and checks what is asked of deko3d as it goes. Vulkan needs a
# device; Mesa's lavapipe will do. The two do not round alike: a colour may be
# one step off (MOST). Environment: FRAMES (200), OUT (./deko3d-out, where the
# core is built and the pictures go), SANITIZE=1 for the mock and harness.
set -e
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
log=$1
[ -f "$log" ] && [ -f "$DEKO3D_H" ] || { sed -n '2,8p' "$0"; exit 2; }
shift
mkdir -p "${OUT:=deko3d-out}"
out=$(cd "$OUT" && pwd)
mkdir -p "$out/dk/include" "$out/dk/lib" "$out/obj" "$out/sys"
cp "$DEKO3D_H" "$out/dk/include/deko3d.h"
flags="-O3 -Wall -Wextra -Wshadow -Wdeclaration-after-statement"
[ -n "$SANITIZE" ] && flags="$flags -g -O1 -fsanitize=undefined"
include="-I$out/dk/include -I$here -I$root/Externals/libretro-common/include"
${CC:-cc} $flags -fPIC -shared $include -o "$out/dk/lib/libdeko3d.so" "$here/mock_api.c" \
   "$here/mock_draw.c" "$here/gm20b.c" -lm
${CC:-cc} $flags -DHAVE_DEKO3D $include -I"$root/Externals/Vulkan-Headers/include" \
   -o "$out/stutter" "$root/Tools/stutter/stutter.c" "$root/Tools/stutter/allocs.c" \
   -L"$out/dk/lib" -Wl,-rpath,"$out/dk/lib" -ldeko3d -ldl -lm -lpthread
${CC:-cc} -O2 -o "$out/picdiff" "$here/picdiff.c"
make -C "$root" -j"${JOBS:-2}" HAVE_DEKO3D=1 DEKO3D_DIR="$out/dk" OBJ_DIR="$out/obj" \
   TARGET="$out/core.so" > "$out/build.log" 2>&1 || { tail -20 "$out/build.log"; exit 1; }
for b in vulkan deko3d; do
   rm -rf "$out/$b" "$out/save-$b"
   mkdir -p "$out/$b" "$out/save-$b"
   "$out/stutter" "$out/core.so" "$log" --backend $b --frames "${FRAMES:-200}" --check \
      --pictures "$out/$b" --opt dolphin_main_cpu_thread=disabled --system "$out/sys" \
      --save "$out/save-$b" "$@" > "$out/$b.log" 2>&1 || { tail -20 "$out/$b.log"; exit 1; }
   grep '^frames\|^deko3d ' "$out/$b.log"
done
bad=0
n=0
for f in "$out"/vulkan/*; do
   n=$((n + 1))
   "$out/picdiff" "${MOST:-1}" "$f" "$out/deko3d/$(basename "$f")" || bad=$((bad + 1))
done
echo "$n pictures, $bad differ"
[ $n -gt 0 ] && [ $bad -eq 0 ]
