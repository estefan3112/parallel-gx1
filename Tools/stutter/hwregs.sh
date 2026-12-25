#!/bin/sh
# The processor and audio interfaces, the gather pipe, the GPU's FIFO, the IPC
# with IOS, the video interface, the DSP interface and the decrementer:
# hwregs.c writes a GameCube and a Wii program that use them and runs them on
# the core.
#
#    Tools/stutter/hwregs.sh <core> [reference core] [seeds]
#
# With a reference, random accesses have to read the same on both, and leave
# the same FIFO and states. Without one, or besides, they do not stop the
# core, the GPU takes all of its FIFO, on its own thread too, states save and
# load, the frontend keeps its signal stack and handler, and the decrementer
# counts down as long as it is to. A core built with -fsanitize=thread shows
# races between the CPU's and the GPU's threads in fifo-dual and vi-dual.
#
# Exits 0 and prints PASS when every check holds, 1 and a FAIL line for
# each that does not. By hand, for any change to those, to the command
# processor and the FIFO, or to the timing.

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
# prints in $DIR/<name>.txt. A reference is there to compare with: its own
# faults are not counted.
play() {
   rm -rf "$DIR/save"
   mkdir -p "$DIR/save/User/Config"
   printf '[Core]\nEnableCustomRTC = True\nCustomRTCValue = 1000000000\n' \
      > "$DIR/save/User/Config/Dolphin.ini"
   if ! (cd "$DIR" && "$OUT/hwregs$EXE" "$2" "$3" "$DIR/system" "$DIR/save" "$4" "${5:-1}" \
         "$ROUNDS") > "$DIR/$1.txt" 2> "$DIR/$1.log" && [ "$2" != "$REFERENCE" ]; then
      echo "hwregs: FAIL ($1; see $DIR/$1.txt and .log)"
      status=1
   fi
}

play decrementer "$CORE" gc.dol decrementer
play vi-modes "$CORE" gc.dol vi-modes
seed=1
while [ "$seed" -le "$SEEDS" ]; do
   for set in "gc fuzz" "wii fuzz-wii" "gc fifo" "wii fifo-wii" "gc fifo-dual" \
         "gc vi" "wii vi-wii" "gc vi-dual" "gc dsp" "wii dsp-wii"; do
      console=${set% *}
      mode=${set#* }
      play "$mode-$seed" "$CORE" "$console.dol" "$mode" "$seed"
      [ -n "$REFERENCE" ] || continue
      play "$mode-$seed-reference" "$REFERENCE" "$console.dol" "$mode" "$seed"
      if ! cmp -s "$DIR/$mode-$seed.txt" "$DIR/$mode-$seed-reference.txt"; then
         echo "hwregs: FAIL ($mode, seed $seed): not as the reference"
         status=1
      fi
   done
   seed=$((seed + 1))
done

[ $status -eq 0 ] && echo "hwregs: PASS"
exit $status
