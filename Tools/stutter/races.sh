#!/bin/sh
# Data races between the core's threads: a core built with the thread
# sanitizer plays the corpus and a FIFO log in dual core, on the software
# renderer and on Vulkan (Mesa's lavapipe will do), with settings that change
# while it runs.
#
#    make SANITIZER=thread TARGET=stutter-out/tsan.so
#    Tools/stutter/races.sh stutter-out/tsan.so
#
# Exits 0 and prints PASS when nothing is reported in the core's code, 1 and
# the places otherwise. BACKENDS (software vulkan) and FRAMES (60) are what
# is run. Linux with GCC. By hand, for any change to what two threads share.

set -e

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
CORE=$1
FRAMES=${FRAMES:-60}
BACKENDS=${BACKENDS:-software vulkan}
OUT=${OUT:-$PWD/stutter-out}
CC=${CC:-cc}

if [ -z "$CORE" ]; then
   echo "usage: $0 <core built with SANITIZER=thread>" >&2
   exit 2
fi
case "$CORE" in /*) ;; *) CORE=$PWD/$CORE ;; esac

mkdir -p "$OUT"
INC="-isystem $ROOT/Externals/libretro-common/include -isystem $ROOT/Externals/Vulkan-Headers/include"
# the sanitizer has the heap to itself
$CC -std=c89 -pedantic -Wall -Wextra -Wno-long-long -O2 -DSTUTTER_NO_ALLOCS $INC \
   -o "$OUT/races" "$HERE/stutter.c" "$HERE/allocs.c" -ldl -lpthread
$CC -std=c89 -pedantic -Wall -Wextra -Wno-long-long -O2 -o "$OUT/gxgen" "$HERE/gxgen.c"
$CC -std=c89 -pedantic -Wall -Wextra -O2 -o "$OUT/fifolog" "$HERE/fifolog.c"

DIR=$OUT/races.d
rm -rf "$DIR"
mkdir -p "$DIR/system/parallel-gx1" "$DIR/save"
cp -r "$ROOT/Data/Sys" "$DIR/system/parallel-gx1/Sys"
"$OUT/gxgen" "$DIR/corpus.dff" 2 > /dev/null
"$OUT/fifolog" make plain "$DIR/plain.dff"

LIB=$($CC -print-file-name=libtsan.so)
# the memory accesses that fault are the core's own to handle
export TSAN_OPTIONS="handle_segv=0:allow_user_segv_handler=1:report_signal_unsafe=0:exitcode=0:history_size=4"

status=0
for backend in $BACKENDS; do
   for log in corpus plain; do
      name=$DIR/$log-$backend
      result=0
      LD_PRELOAD=$LIB timeout 600 "$OUT/races" "$CORE" "$DIR/$log.dff" --backend "$backend" \
         --frames "$FRAMES" --system "$DIR/system" --save "$DIR/save" \
         --opt dolphin_main_cpu_thread=enabled \
         --opt dolphin_efb_access_enable=enabled --turn dolphin_efb_access_enable=disabled \
         --opt dolphin_bbox_enabled=enabled --turn dolphin_bbox_enabled=disabled \
         --opt dolphin_efb_scale=1 --turn dolphin_efb_scale=2 \
         --opt dolphin_force_true_color=enabled --turn dolphin_force_true_color=disabled \
         --opt dolphin_immediate_xfb=disabled --turn dolphin_immediate_xfb=enabled \
         > "$name.txt" 2> "$name.log" || result=$?
      if [ $result -ne 0 ]; then
         echo "races: FAIL ($log, $backend: the core stopped; see $name.log)"
         status=1
      fi
      sed -n 's/ (BuildId.*//; s/^SUMMARY: ThreadSanitizer: //p' "$name.log" |
         grep -E 'Source/|libretro-common/' | sort | uniq -c > "$name.found" || true
      if [ -s "$name.found" ]; then
         echo "races: FAIL ($log, $backend; see $name.log)"
         cat "$name.found"
         status=1
      fi
   done
done

[ $status -ne 0 ] || echo "races: PASS"
exit $status
