#!/bin/sh
# The processor and audio interfaces, the gather pipe, the IPC with IOS and
# the decrementer: hwregs.c writes a GameCube and a Wii program that use
# them and runs them on the core.
#
#    Tools/stutter/hwregs.sh <core> [reference core] [seeds]
#
# With a reference, random accesses have to read the same on both, and leave
# the same FIFO and states. Without one, or besides, they do not stop the
# core, and the decrementer counts down as long as it is to.
#
# Exits 0 and prints PASS when every check holds, 1 and a FAIL line for
# each that does not. By hand, for any change to those or to the system
# timers.

set -e

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
CORE=$1
REFERENCE=$2
SEEDS=${3:-3}
OUT=${OUT:-$PWD/stutter-out}
CC=${CC:-cc}
ROUNDS=${ROUNDS:-300}

if [ -z "$CORE" ]; then
   echo "usage: $0 <core> [reference core] [seeds]" >&2
   exit 2
fi
case "$CORE" in /*) ;; *) CORE=$PWD/$CORE ;; esac
case "$REFERENCE" in /*|"") ;; *) REFERENCE=$PWD/$REFERENCE ;; esac

mkdir -p "$OUT"
case "$(uname -s)" in
   MINGW*|MSYS*) EXE=.exe; LIBS= ;;
   *) EXE=; LIBS="-ldl" ;;
esac
$CC -std=c89 -pedantic -Wall -Wextra -Wno-long-long -O2 \
   -isystem "$ROOT/Externals/libretro-common/include" \
   -o "$OUT/hwregs$EXE" "$HERE/hwregs.c" $LIBS

DIR=$OUT/hwregs-run
rm -rf "$DIR"
mkdir -p "$DIR/system/parallel-gx1"
cp -r "$ROOT/Data/Sys" "$DIR/system/parallel-gx1/Sys"
"$OUT/hwregs$EXE" "$DIR/gc.dol" gc
"$OUT/hwregs$EXE" "$DIR/wii.dol" wii

status=0

# play <name> <core> <dol> <mode> [seed]: from a new save directory, what it
# prints in $DIR/<name>.txt
play() {
   rm -rf "$DIR/save"
   mkdir -p "$DIR/save/User/Config"
   printf '[Core]\nEnableCustomRTC = True\nCustomRTCValue = 1000000000\n' \
      > "$DIR/save/User/Config/Dolphin.ini"
   if ! (cd "$DIR" && "$OUT/hwregs$EXE" "$2" "$3" "$DIR/system" "$DIR/save" "$4" "${5:-1}" \
         "$ROUNDS") > "$DIR/$1.txt" 2> "$DIR/$1.log"; then
      echo "hwregs: FAIL ($1; see $DIR/$1.txt and .log)"
      status=1
   fi
}

play decrementer "$CORE" gc.dol decrementer
seed=1
while [ "$seed" -le "$SEEDS" ]; do
   for set in "gc fuzz" "wii fuzz-wii"; do
      console=${set% *}
      play "$console-$seed" "$CORE" "$console.dol" "${set#* }" "$seed"
      [ -n "$REFERENCE" ] || continue
      play "$console-$seed-reference" "$REFERENCE" "$console.dol" "${set#* }" "$seed"
      if ! cmp -s "$DIR/$console-$seed.txt" "$DIR/$console-$seed-reference.txt"; then
         echo "hwregs: FAIL ($console, seed $seed): not as the reference"
         status=1
      fi
   done
   seed=$((seed + 1))
done

[ $status -eq 0 ] && echo "hwregs: PASS"
exit $status
