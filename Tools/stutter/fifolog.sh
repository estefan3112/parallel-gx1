#!/bin/sh
# FIFO logs: fifolog.c makes some up, whole ones and ones with errors in them,
# the core plays each in single and in dual core, and what their frames put in
# RAM must be there. One without frames must be refused, not waited for.
#
#    Tools/stutter/fifolog.sh <core>
#
# Exits 0 and prints PASS when all is as it should be. By hand, for any change to
# Core/FifoPlayer, or to how the core starts and stops (Core/Core.c). CC, HOSTCC
# and RUN are as in fpurc.sh. A run gets SECONDS_EACH (60).

set -e

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
CORE=$1
OUT=${OUT:-$PWD/stutter-out}
CC=${CC:-cc}
HOSTCC=${HOSTCC:-cc}
RUN=${RUN:-}

if [ -z "$CORE" ]; then
   echo "usage: $0 <core>" >&2
   exit 2
fi
case "$CORE" in /*) ;; *) CORE=$PWD/$CORE ;; esac

mkdir -p "$OUT"
case "$(uname -s)" in
   MINGW*|MSYS*) EXE=.exe; LIBS= ;;
   *) EXE=; LIBS="-ldl -lpthread" ;;
esac
INC="-isystem $ROOT/Externals/libretro-common/include -isystem $ROOT/Externals/Vulkan-Headers/include"
$CC -std=c89 -pedantic -Wall -Wextra -Wno-long-long -O2 $INC -o "$OUT/stutter$EXE" \
   "$HERE/stutter.c" "$HERE/allocs.c" $LIBS
$HOSTCC -std=c89 -pedantic -Wall -Wextra -O2 -o "$OUT/fifolog$EXE" "$HERE/fifolog.c"

dir="$OUT/fifolog.d"
rm -rf "$dir"
mkdir -p "$dir/system/parallel-gx1" "$dir/save"
cp -r "$ROOT/Data/Sys" "$dir/system/parallel-gx1/Sys"

# the player is told to stop by the time it takes: some errors had it run for good
play() {
   timeout "${SECONDS_EACH:-60}" $RUN "$OUT/stutter$EXE" "$CORE" "$dir/$1.dff" \
      --backend software --frames 30 --system "$dir/system" --save "$dir/save" \
      --opt dolphin_main_cpu_thread="$2" --ram "$dir/$1.ram" > "$dir/$1-$2.txt" 2>&1
}

status=0
for log in plain direct cut empty outside none; do
   "$OUT/fifolog$EXE" make $log "$dir/$log.dff"
   for dual in disabled enabled; do
      rm -f "$dir/$log.ram"
      result=0
      play $log $dual || result=$?
      if [ $log = none ]; then
         if [ $result -ne 1 ]; then
            echo "fifolog $log, dual core $dual: FAIL (not refused; see $dir)"
            status=1
         fi
      elif [ $result -ne 0 ]; then
         echo "fifolog $log, dual core $dual: FAIL (the core stopped or did not end; see $dir)"
         status=1
      elif ! "$OUT/fifolog$EXE" check $log "$dir/$log.ram"; then
         echo "fifolog $log, dual core $dual: FAIL"
         status=1
      fi
   done
done
[ $status -eq 0 ] && echo "fifolog: PASS"
exit $status
