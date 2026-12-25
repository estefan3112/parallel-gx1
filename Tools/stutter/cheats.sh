#!/bin/sh
# The Action Replay and Gecko codes and the patches of a game's INI file:
# cheats.c writes a program and an INI file with a code for each thing they
# do, and turns them on and off as a frontend does.
#
#    Tools/stutter/cheats.sh <core>
#
# The cheat file the core writes for the frontend is looked at too.
#
# Exits 0 and prints PASS when every check holds, 1 and a FAIL line for
# each that does not. By hand, for any change to Core/ActionReplay.c,
# ARDecrypt.c, CheatCodes.c, GeckoCode.c or PatchEngine.c, or to
# DolphinLibretro/Cheats.c.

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
   -o "$OUT/cheats$EXE" "$HERE/cheats.c" $LIBS

DIR=$OUT/cheats-run
CHT=$DIR/cheats/dolphin-emu/counter.cht
rm -rf "$DIR"
mkdir -p "$DIR/system/parallel-gx1"
cp -r "$ROOT/Data/Sys" "$DIR/system/parallel-gx1/Sys"
"$OUT/cheats$EXE" "$DIR/counter.dol" "$DIR/codes.ini"

status=0
fail() { echo "cheats: FAIL ($1)"; status=1; }

# The interpreter, the cached one and the JIT there is
for cpu in 0 5 -; do
   rm -rf "$DIR/save"
   mkdir -p "$DIR/save/User/GameSettings"
   cp "$DIR/codes.ini" "$DIR/save/User/GameSettings/ID-counter.ini"
   (cd "$DIR" && "$OUT/cheats$EXE" "$CORE" counter.dol "$DIR/system" "$DIR/save" "$cpu") \
      > "$DIR/cpu$cpu.txt" 2> "$DIR/cpu$cpu.log" || fail "CPU core $cpu; see $DIR/cpu$cpu.txt"
done

has() { tr -d '\r' < "$CHT" 2> /dev/null | grep -Fqx "$1" || fail "no '$1' in the cheat file"; }
has 'cheats = 19'
has 'cheat0_desc = "on"'
has 'cheat0_enable = true'
has 'cheat1_code = "00600001 000003AB+02600010 00021234+04600020 DEADBEEF"'
has 'cheat13_code = "04600900 CAFE0001+04600904 CAFE0002"'
has 'cheat16_desc = "gecko spaces"'
has 'cheat16_code = "04600520  87654321 a comment"'
has 'cheat17_code = "04600528 00000001+04600534 00000002"'

[ $status -ne 0 ] || echo "cheats: PASS"
exit $status
