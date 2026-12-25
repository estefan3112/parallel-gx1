#!/bin/sh
# The functions the core emulates: hlefunc.c writes a program that has the
# ones a game prints with, and calls them, and those at fixed addresses.
#
#    Tools/stutter/hlefunc.sh <core> [reference core] [seeds]
#
# With a reference, random formats have to print the same with both.
#
# Exits 0 and prints PASS when every check holds, 1 and a FAIL line for
# each that does not. By hand, for any change to Core/HLE or to how the CPU
# cores call it.

set -e

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
CORE=$1
REFERENCE=$2
SEEDS=${3:-3}
OUT=${OUT:-$PWD/stutter-out}
CC=${CC:-cc}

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
   -o "$OUT/hlefunc$EXE" "$HERE/hlefunc.c" $LIBS

DIR=$OUT/hlefunc-run
rm -rf "$DIR"
mkdir -p "$DIR/system/parallel-gx1"
cp -r "$ROOT/Data/Sys" "$DIR/system/parallel-gx1/Sys"
"$OUT/hlefunc$EXE" "$DIR/functions.elf"

status=0

# play <name> <core> <mode> <cpu core> [seed]: from a new save directory
play() {
   rm -rf "$DIR/save"
   mkdir -p "$DIR/save/User/Config"
   printf '[Logs]\nOSREPORT_HLE = True\n[Options]\nVerbosity = 4\n' \
      > "$DIR/save/User/Config/Logger.ini"
   if ! (cd "$DIR" && "$OUT/hlefunc$EXE" "$2" functions.elf "$DIR/system" "$DIR/save" "$3" "$4" \
         "${5:-1}") > "$DIR/$1.txt" 2> "$DIR/$1.log"; then
      echo "hlefunc: FAIL ($1; see $DIR/$1.txt and .log)"
      status=1
   fi
}

play print "$CORE" print 0
# The interpreter, the cached one and the JIT there is
play fixed-interpreter "$CORE" fixed 0
play fixed-cached "$CORE" fixed 5
play fixed-jit "$CORE" fixed -

if [ -n "$REFERENCE" ]; then
   seed=1
   while [ "$seed" -le "$SEEDS" ]; do
      play new "$CORE" fuzz 0 "$seed"
      play old "$REFERENCE" fuzz 0 "$seed"
      if ! cmp -s "$DIR/new.txt" "$DIR/old.txt"; then
         echo "hlefunc: FAIL (seed $seed prints otherwise)"
         diff "$DIR/old.txt" "$DIR/new.txt" | head -n 6
         status=1
      fi
      seed=$((seed + 1))
   done
fi

[ $status -ne 0 ] || echo "hlefunc: PASS"
exit $status
