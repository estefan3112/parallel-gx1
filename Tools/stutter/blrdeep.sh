#!/bin/sh
# Calls far deeper than the recompiler's host stack holds: blrdeep.c writes
# the program, the core runs it on its recompiler, on its own CPU thread and
# on the frontend's, and on the interpreter, and what each saved must match.
#
#    Tools/stutter/blrdeep.sh <core> [frames]
#
# Exits 0 and prints PASS when every run finishes and all agree, 1 and FAIL
# otherwise. CC and RUN are as in fpurc.sh. STACK, when set, is the
# frontend thread's stack in KiB (ulimit -s) for the run on it.

set -e

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
CORE=$1
FRAMES=${2:-60}
OUT=${OUT:-$PWD/stutter-out}
CC=${CC:-cc}
HOSTCC=${HOSTCC:-cc}
RUN=${RUN:-}

if [ -z "$CORE" ]; then
   echo "usage: $0 <core> [frames]" >&2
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
$HOSTCC -std=c89 -pedantic -Wall -Wextra -O2 -o "$OUT/blrdeep$EXE" "$HERE/blrdeep.c"
"$OUT/blrdeep$EXE" "$OUT/blrdeep.dol" > /dev/null

# the sums at 0x80 and the marker at 0x100 of 0x80500000, as hex
saved() {
   od -A n -t x1 -v -j $((0x500080)) -N $((0x84)) "$1" | tr -d ' \n'
}

status=0
for run in interpreter frontend-thread own-thread; do
   dir="$OUT/blrdeep-$run"
   rm -rf "$dir"
   mkdir -p "$dir/system/parallel-gx1" "$dir/save"
   cp -r "$ROOT/Data/Sys" "$dir/system/parallel-gx1/Sys"
   opt="--opt dolphin_main_cpu_thread=disabled"
   [ $run = interpreter ] && opt="$opt --opt dolphin_cpu_core=0"
   [ $run = own-thread ] && opt="--opt dolphin_main_cpu_thread=enabled"
   if ! (
      [ $run = frontend-thread ] && [ -n "$STACK" ] && ulimit -s "$STACK"
      $RUN "$OUT/stutter$EXE" "$CORE" "$OUT/blrdeep.dol" --backend software --frames "$FRAMES" \
         --system "$dir/system" --save "$dir/save" $opt $OPTS \
         --ram "$dir/ram.bin" > "$dir/run.txt" 2> "$dir/log.txt"); then
      echo "blrdeep $run: FAIL (the core stopped; see $dir)"
      status=1
      continue
   fi
   s=$(saved "$dir/ram.bin")
   case "$s" in
      *600df00d) echo "$s" > "$dir/saved.txt" ;;
      *) echo "blrdeep $run: FAIL (the program did not finish; see $dir)"; status=1; continue ;;
   esac
   if ! cmp -s "$dir/saved.txt" "$OUT/blrdeep-interpreter/saved.txt"; then
      echo "blrdeep $run: FAIL (differs from the interpreter; see $OUT/blrdeep-*/saved.txt)"
      status=1
   fi
done

[ $status -eq 0 ] && echo "blrdeep: PASS (recompiler and interpreter agree)"
exit $status
