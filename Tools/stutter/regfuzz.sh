#!/bin/sh
# Random instructions over every register: regfuzz.c writes a program for
# each seed, the core runs it on its recompiler and on the interpreter, and
# every register after every case must match, and memory too.
#
#    Tools/stutter/regfuzz.sh <core> [seeds] [frames]
#
# Exits 0 and prints PASS when every run finishes and all agree, 1 and FAIL
# otherwise. CC and RUN are as in fpurc.sh. FIRST is the first seed. Each
# seed's program, RAM and logs stay in stutter-out/regfuzz.

set -e

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
CORE=$1
SEEDS=${2:-8}
FRAMES=${3:-10}
FIRST=${FIRST:-1}
OUT=${OUT:-$PWD/stutter-out}
CC=${CC:-cc}
HOSTCC=${HOSTCC:-cc}
RUN=${RUN:-}

if [ -z "$CORE" ]; then
   echo "usage: $0 <core> [seeds] [frames]" >&2
   exit 2
fi
case "$CORE" in /*) ;; *) CORE=$PWD/$CORE ;; esac

DIR="$OUT/regfuzz"
mkdir -p "$DIR/system/parallel-gx1" "$DIR/save"
case "$(uname -s)" in
   MINGW*|MSYS*) EXE=.exe; LIBS= ;;
   *) EXE=; LIBS="-ldl -lpthread" ;;
esac
INC="-isystem $ROOT/Externals/libretro-common/include -isystem $ROOT/Externals/Vulkan-Headers/include"
$CC -std=c89 -pedantic -Wall -Wextra -Wno-long-long -O2 $INC -o "$OUT/stutter$EXE" \
   "$HERE/stutter.c" "$HERE/allocs.c" $LIBS
$HOSTCC -std=c89 -pedantic -Wall -Wextra -O2 -o "$DIR/regfuzz$EXE" "$HERE/regfuzz.c"
[ -d "$DIR/system/parallel-gx1/Sys" ] || cp -r "$ROOT/Data/Sys" "$DIR/system/parallel-gx1/Sys"

status=0
seed=$FIRST
while [ "$seed" -lt $((FIRST + SEEDS)) ]; do
   "$DIR/regfuzz$EXE" "$DIR/$seed.dol" "$seed" > /dev/null
   ran=1
   for cpu in interpreter jit; do
      opt=
      [ $cpu = interpreter ] && opt="--opt dolphin_cpu_core=0"
      if ! $RUN "$OUT/stutter$EXE" "$CORE" "$DIR/$seed.dol" --backend software \
         --frames "$FRAMES" --system "$DIR/system" --save "$DIR/save" \
         --opt dolphin_main_cpu_thread=disabled $opt \
         --ram "$DIR/$seed-$cpu.bin" > "$DIR/$seed-$cpu.txt" 2> "$DIR/$seed-$cpu.log"; then
         echo "regfuzz seed $seed $cpu: FAIL (the core stopped; see $DIR/$seed-$cpu.log)"
         ran=0
         status=1
      fi
   done
   if [ $ran -eq 1 ] &&
      ! "$DIR/regfuzz$EXE" -c "$DIR/$seed-interpreter.bin" "$DIR/$seed-jit.bin"; then
      echo "regfuzz seed $seed: FAIL (interpreter, recompiler above; see $DIR)"
      status=1
   fi
   seed=$((seed + 1))
done

[ $status -eq 0 ] && echo "regfuzz: PASS (recompiler and interpreter agree, $SEEDS seeds)"
exit $status
