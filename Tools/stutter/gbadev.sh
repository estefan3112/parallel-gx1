#!/bin/sh
# A GBA on the link cable and in the GB Player, and commands that a
# controller does not know: gbadev.c writes the programs of both consoles
# and runs them on the core.
#
#    Tools/stutter/gbadev.sh <core> [reference core] [seeds]
#
# With a reference, what the GBAs answer, the GB Player's picture and sound,
# and the states have to be the same on both. Without one, or besides, the
# GBAs answer, no command stops the core, and a state of a GB Player that is
# on goes on where it is off.
#
# Exits 0 and prints PASS when every check holds, 1 and a FAIL line for
# each that does not. By hand, for any change to the serial interface, the
# high speed port or the emulated GBA.

set -e

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
CORE=$1
REFERENCE=$2
SEEDS=${3:-2}
OUT=${OUT:-$PWD/stutter-out}
CC=${CC:-cc}
ROUNDS=${ROUNDS:-150}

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
   -o "$OUT/gbadev$EXE" "$HERE/gbadev.c" $LIBS

DIR=$OUT/gbadev-run
rm -rf "$DIR"
mkdir -p "$DIR/system/parallel-gx1"
cp -r "$ROOT/Data/Sys" "$DIR/system/parallel-gx1/Sys"
"$OUT/gbadev$EXE" "$DIR/gbadev.dol" "$DIR/gbadev.gba"

status=0

# play <name> <core> <mode> [seed] [rounds] [state]: from a new save
# directory, what it prints in $DIR/<name>.txt
play() {
   name=$1
   core=$2
   shift 2
   rm -rf "$DIR/save"
   mkdir -p "$DIR/save/User/Config"
   cat > "$DIR/save/User/Config/Dolphin.ini" << END
[Core]
EnableCustomRTC = True
CustomRTCValue = 1000000000
[GBA]
Rom2 = $DIR/gbadev.gba
Rom3 = $DIR/gbadev.gba
END
   if ! (cd "$DIR" && "$OUT/gbadev$EXE" "$core" gbadev.dol "$DIR/gbadev.gba" "$DIR/system" \
         "$DIR/save" "$@") > "$DIR/$name.txt" 2> "$DIR/$name.log"; then
      echo "gbadev: FAIL ($name; see $DIR/$name.txt and .log)"
      status=1
   fi
}

play pad "$CORE" pad
seed=1
while [ "$seed" -le "$SEEDS" ]; do
   for mode in link player; do
      play "$mode-$seed" "$CORE" $mode "$seed" "$ROUNDS" "player-$seed.state"
      [ -n "$REFERENCE" ] || continue
      play "$mode-$seed-reference" "$REFERENCE" $mode "$seed" "$ROUNDS" reference.state
      # how much of the GBAs' sound a field has is up to their threads
      for run in "$mode-$seed" "$mode-$seed-reference"; do
         sed '/port/s/ sound [0-9a-f]*//' "$DIR/$run.txt" > "$DIR/$run.same"
      done
      if ! cmp -s "$DIR/$mode-$seed.same" "$DIR/$mode-$seed-reference.same"; then
         echo "gbadev: FAIL ($mode, seed $seed): not as the reference"
         status=1
      fi
   done
   play "resume-$seed" "$CORE" resume "$seed" 1 "player-$seed.state"
   seed=$((seed + 1))
done

[ $status -eq 0 ] && echo "gbadev: PASS"
exit $status
