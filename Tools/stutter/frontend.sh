#!/bin/sh
# What a frontend may do around a game besides running it: frontend.c loads
# nothing, half of what the Game Boy Player takes, a second game, changes
# the discs, and saves and loads states. Then it gives the options values
# by chance and changes them while the game runs.
#
#    Tools/stutter/frontend.sh <core> [<reference core> [<rounds>]]
#
# With a reference core, the settings the options come to and what the
# frontend is told have to be the same as that one's. CONTENT, when set, is
# the game to load instead of a made-up program: its whole path.
#
# Exits 0 and prints PASS when every check holds, 1 and a FAIL line for
# each that does not. By hand, for any change to DolphinLibretro/Main.c,
# Boot.c, Disks.c, Settings.c or Video.c.

set -e

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
CORE=$1
REFERENCE=$2
ROUNDS=${3:-10}
OUT=${OUT:-$PWD/stutter-out}
CC=${CC:-cc}
RUN=${RUN:-}
CONTENT=${CONTENT:-loop.dol}

if [ -z "$CORE" ]; then
   echo "usage: $0 <core> [<reference core> [<rounds>]]" >&2
   exit 2
fi
case "$CORE" in /*) ;; *) CORE=$PWD/$CORE ;; esac
case "$REFERENCE" in ''|/*) ;; *) REFERENCE=$PWD/$REFERENCE ;; esac

mkdir -p "$OUT"
case "$(uname -s)" in
   MINGW*|MSYS*) EXE=.exe; LIBS= ;;
   *) EXE=; LIBS="-ldl" ;;
esac
$CC -std=c89 -pedantic -Wall -Wextra -Wno-long-long -Wno-unused-function -O2 \
   -isystem "$ROOT/Externals/libretro-common/include" \
   -o "$OUT/frontend$EXE" "$HERE/frontend.c" $LIBS

DIR=$OUT/frontend-run
rm -rf "$DIR"
mkdir -p "$DIR/system/parallel-gx1"
cp -r "$ROOT/Data/Sys" "$DIR/system/parallel-gx1/Sys"
$RUN "$OUT/frontend$EXE" "$DIR/loop.dol"

status=0
fail() { echo "frontend: FAIL ($1)"; status=1; }

# One run in a save directory of its own, always of the same name, which
# the settings have in them
frontend() { # core, name, what
   rm -rf "$DIR/save"
   mkdir -p "$DIR/save"
   (cd "$DIR" && $RUN "$OUT/frontend$EXE" "$1" "$CONTENT" "$DIR/system" "$DIR/save" $3) \
      > "$DIR/$2.txt" 2> "$DIR/$2.log" || return 1
}

for check in no-content short-subsystem no-save-directory disks second-game states; do
   frontend "$CORE" "$check" "$check" || fail "$check; see $DIR/$check.txt"
done

# Round 0 has no values: the defaults of a frontend without options
i=0
while [ $i -le $ROUNDS ]; do
   frontend "$CORE" "options$i" "options $i" || fail "options $i; see $DIR/options$i.txt"
   if [ -n "$REFERENCE" ]; then
      rm -rf "$DIR/settings"
      mv "$DIR/save/User" "$DIR/settings"
      frontend "$REFERENCE" "reference$i" "options $i" || fail "options $i, the reference core"
      cmp "$DIR/options$i.txt" "$DIR/reference$i.txt" \
         || fail "options $i: what the frontend is told"
      # addresses and the Wii's serial number are made up anew
      diff -r -x setting.txt -I '^[A-Za-z_]*M[Aa][Cc] = ' "$DIR/settings" "$DIR/save/User" \
         > "$DIR/settings$i.diff" \
         || fail "options $i: the settings; see $DIR/settings$i.diff"
   fi
   i=$((i + 1))
done

[ $status -ne 0 ] || echo "frontend: PASS"
exit $status
