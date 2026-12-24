#!/bin/sh
# A memory card for each game, across sessions and states: memcard.c
# writes a GameCube program that writes and reads the card in slot A, and
# runs it on the core step by step.
#
#    Tools/stutter/memcard.sh <core>
#
# Exits 0 and prints PASS when every check holds, 1 and a FAIL line for
# each that does not. By hand, for any change to the memory cards, the EXI
# channels' savestates or the core's folders.

set -e

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
CORE=$1
OUT=${OUT:-$PWD/stutter-out}
CC=${CC:-cc}

if [ -z "$CORE" ]; then
   echo "usage: $0 <core>" >&2
   exit 2
fi
case "$CORE" in /*) ;; *) CORE=$PWD/$CORE ;; esac

mkdir -p "$OUT"
case "$(uname -s)" in
   MINGW*|MSYS*) EXE=.exe; LIBS= ;;
   *) EXE=; LIBS="-ldl" ;;
esac
$CC -std=c89 -pedantic -Wall -Wextra -Wno-long-long -O2 \
   -isystem "$ROOT/Externals/libretro-common/include" \
   -o "$OUT/memcard$EXE" "$HERE/memcard.c" $LIBS

DIR=$OUT/memcard-run
rm -rf "$DIR"
mkdir -p "$DIR"
"$OUT/memcard$EXE" "$DIR/card.dol"

status=0

# play <folder> <shared> [step]...: a session, its output in $got
play() {
   home=$DIR/$1
   shared=$2
   shift 2
   if [ ! -d "$home" ]; then
      mkdir -p "$home/system/parallel-gx1" "$home/save"
      cp -r "$ROOT/Data/Sys" "$home/system/parallel-gx1/Sys"
   fi
   got=$(cd "$DIR" && "$OUT/memcard$EXE" "$CORE" "$DIR/card.dol" "$home/system" \
      "$home/save" "$shared" "$@" 2>> "$DIR/log.txt") || got="$got (stopped)"
   got=$(echo "$got" | tr -d '\r')
}

# A new card's serial number is made from the clock, in seconds
later() { sleep 1; }

check() { # <what> <is> <should be>
   if [ "$2" != "$3" ]; then
      echo "memcard: FAIL ($1): $2, not $3"
      status=1
   fi
}

cards() { ls "$DIR/$1/save" | grep -c '\.raw$' || true; }
page() { # <folder> <address> the byte there in the card's file
   od -A n -t x1 -j $(($2)) -N 1 "$DIR/$1"/save/card.*.raw | tr -d ' \n'
}

# A card that is only read makes no file, one a state remembers does, and
# User stays in the save directory
play a disabled read=0 run=5
check "files of a card only read" "$(cards a)" 0
check "User in the save directory" "$(ls -d "$DIR/a/save/User" 2> /dev/null)" "$DIR/a/save/User"
check "User's saves in the system directory" \
   "$(ls -d "$DIR/a/system/parallel-gx1/User/Wii" 2> /dev/null)" ""
play a disabled read=0 save=one
serial=$got
check "files of a card in a state" "$(cards a)" 1
check "size" "$(cat "$DIR"/a/save/card.*.raw | wc -c | tr -d " ")" 16777216

# It is the same card in a later session, which a state of an earlier one
# leaves in the slot
later
play a disabled read=0 save=two load=one run=5 slot run=70 slot load=two run=5 slot
check "states of one card" "$got" "$(printf '%s\nslot card\nslot card\nslot card' "$serial")"

# Without its file, the blank card becomes the state's, once out of the slot
later
play b disabled load=one run=5 slot save=out run=70 slot read=0 run=5
check "a state's card" "$got" "$(printf 'slot empty\nslot card\n%s' "$serial")"
play b disabled load=out run=5 slot run=70 slot read=0 write=a000,5a
check "a state made with the card out" "$got" "$(printf 'slot empty\nslot card\n%s' "$serial")"
check "the page it wrote" "$(page b 0xa000)" 5a

# What is written stays, whatever states are loaded around it: another
# card's state twice, the second while the slot is empty, then one made then
later
play c disabled write=a000,11
play c disabled load=one run=5 slot save=out2 load=one run=70 write=a000,22 load=out2 run=70 \
   read=a000 write=c000,33
check "the card after its slot was empty" "$got" \
   "$(printf 'slot empty\nread a000 22222222222222222222222222222222')"
check "the file's first page" "$(page c 0xa000)" 22
check "the file's second page" "$(page c 0xc000)" 33

# Pages written for longer than the card waits between writes to its file
# are all in it at the end, and in what the next session reads
play d disabled fill=a000,1200
bad=0
i=0
while [ $i -lt 1200 ]; do
   [ "$(page d $((0xa000 + i * 128)))" = "$(printf %02x $((i & 255)))" ] || bad=$((bad + 1))
   i=$((i + 37))
done
check "pages the file lacks" $bad 0
play d disabled read=2f780
check "the last page read back" "$got" "read 2f780 afafafafafafafafafafafafafafafaf"

# The shared card stays apart
play a enabled read=0
check "files with shared cards" "$(cards a)" 1
check "the shared card is another" "$([ "$got" != "$serial" ] && echo yes)" yes

[ $status -ne 0 ] || echo "memcard: PASS"
exit $status
