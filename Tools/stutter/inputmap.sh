#!/bin/sh
# What the core maps to its controllers: inputmap.c sets the ports and the
# options for them as a frontend does, and the files the core writes and
# the ports it reads are looked at.
#
#    Tools/stutter/inputmap.sh <core> [reference core]
#
# With a reference, every kind of controller has to get the same mappings
# from both, with the options at random.
#
# Exits 0 and prints PASS when every check holds, 1 and a FAIL line for
# each that does not. By hand, for any change to DolphinLibretro/Input.c or
# InputCommon.

set -e

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
CORE=$1
REFERENCE=$2
OUT=${OUT:-$PWD/stutter-out}
CC=${CC:-cc}

if [ -z "$CORE" ]; then
   echo "usage: $0 <core> [reference core]" >&2
   exit 2
fi
case "$CORE" in /*) ;; *) CORE=$PWD/$CORE ;; esac
case "$REFERENCE" in /*|"") ;; *) REFERENCE=$PWD/$REFERENCE ;; esac

mkdir -p "$OUT"
case "$(uname -s)" in
   MINGW*|MSYS*) EXE=.exe; LIBS= ;;
   *) EXE=; LIBS="-ldl" ;;
esac
for program in inputmap hwregs; do
   $CC -std=c89 -pedantic -Wall -Wextra -Wno-long-long -O2 \
      -isystem "$ROOT/Externals/libretro-common/include" \
      -o "$OUT/$program$EXE" "$HERE/$program.c" $LIBS
done

DIR=$OUT/inputmap-run
CONFIG=$DIR/save/User/Config
rm -rf "$DIR"
mkdir -p "$DIR/system/parallel-gx1"
cp -r "$ROOT/Data/Sys" "$DIR/system/parallel-gx1/Sys"
"$OUT/hwregs$EXE" "$DIR/gc.dol" gc
"$OUT/hwregs$EXE" "$DIR/wii.dol" wii

status=0
fail() { echo "inputmap: FAIL ($1)"; status=1; }

# play <name> <core> <dol> <step>...: from a new save directory, with
# $DIR/mappings.ini as the remotes' file where it is there
play() {
   name=$1; core=$2; dol=$3
   shift 3
   rm -rf "$DIR/save"
   mkdir -p "$CONFIG"
   printf '[Logs]\nCI = True\n' > "$CONFIG/Logger.ini" # the devices it lists
   [ ! -f "$DIR/mappings.ini" ] || cp "$DIR/mappings.ini" "$CONFIG/WiimoteNew.ini"
   (cd "$DIR" && "$OUT/inputmap$EXE" "$core" "$dol" "$DIR/system" "$DIR/save" "$@") \
      > "$DIR/$name.txt" 2> "$DIR/$name.log" || fail "$name ended"
}

# has <what> <file> <section> <line>
has() {
   awk -v section="[$3]" -v line="$4" '{ sub(/\r$/, "") } /^\[/ { inside = $0 == section }
      inside && $0 == line { found = 1 } END { exit !found }' "$CONFIG/$2.ini" || fail "$1"
}
has_not() {
   if ! awk -v section="[$3]" -v key="$4 =" '{ sub(/\r$/, "") } /^\[/ { inside = $0 == section }
      inside && index($0, key) == 1 { found = 1 } END { exit found }' "$CONFIG/$2.ini"; then
      fail "$1"
   fi
}
says() { grep -qx "$3" "$DIR/$2.txt" || fail "$1"; }

# Each option changed alone, while the game runs
play upright "$CORE" wii.dol port1=513 load run dolphin_hotkey_upright_toggle=R1 run unload
has "the upright button" WiimoteNew Wiimote1 "Hotkeys/Upright Toggle = R1"
play sideways "$CORE" wii.dol port1=513 load run dolphin_hotkey_sideways_toggle=X run unload
has "the sideways button" WiimoteNew Wiimote1 "Hotkeys/Sideways Toggle = X"
for device in 513 1025; do
   play rumble "$CORE" wii.dol port1=$device load run run unload
   has "a remote rumbles ($device)" WiimoteNew Wiimote1 "Rumble/Motor = Rumble"
   play no-rumble "$CORE" wii.dol port1=$device load run dolphin_enable_rumble=disabled run unload
   has_not "a remote's rumble is turned off ($device)" WiimoteNew Wiimote1 "Rumble/Motor"
   play rumble-again "$CORE" wii.dol dolphin_enable_rumble=disabled port1=$device load run \
      dolphin_enable_rumble=enabled run unload
   has "and on ($device)" WiimoteNew Wiimote1 "Rumble/Motor = Rumble"
done
play no-pad-rumble "$CORE" gc.dol port1=1 load run dolphin_enable_rumble=disabled run unload
has_not "a controller's rumble is turned off" GCPadNew GCPad1 "Rumble/Motor"
has "and the rest is as it was" GCPadNew GCPad1 "Buttons/A = A"

# The mouse's buttons, in one game and not in the next
play mouse "$CORE" wii.dol port1=1 load run unload \
   dolphin_default_mouse_bindings_enabled=disabled load run unload
has "a game without the mouse after one with it" WiimoteNew Wiimote1 "Buttons/A = A"

# GameCube controllers on ports 5 to 8 of a Wii
play ports "$CORE" wii.dol port1=513 load run unload
says "a Wii has four ports" ports "offers 12 12 12 12"
says "which are read" ports "read 1 2 3 4"
play alt-ports "$CORE" wii.dol dolphin_alt_gc_ports_on_wii=enabled port1=513 port6=1 load run \
   unload load run unload
says "or eight" alt-ports "offers 11 11 11 11 1 1 1 1"
says "which are read too" alt-ports "read 1 2 3 4 5 6 7 8"
has "port 6 is the second controller" GCPadNew GCPad2 "Device = Libretro/5/Joypad"
has "with its stick" GCPadNew GCPad2 "Main Stick/Up = \`Libretro/5/Analog:Y0-\`"
play gc-ports "$CORE" gc.dol dolphin_alt_gc_ports_on_wii=enabled port1=1 load run unload
says "a GameCube has four either way" gc-ports "offers 2 2 2 2"

# A frontend that unloads a game that is not there
play no-game "$CORE" gc.dol unload load run unload unload

# Sensors, which each game has anew
play sensors "$CORE" wii.dol sensors=3 port1=513 load run unload sensors=0 load run sensors=1 \
   port1=513 run unload
[ "$(grep -c '^sensors 1$' "$DIR/sensors.txt")" -eq 2 ] \
   || fail "sensors turned on in the second game"
has "the accelerometer" WiimoteNew Wiimote1 "IMUAccelerometer/Up = \`Libretro/0/Sensor:AccelZ+\`"

# The user's own mappings: kept, and the remote is connected
printf '[Wiimote2]\nButtons/A = `Libretro/1/Joypad:R2`\n' > "$DIR/mappings.ini"
play saved "$CORE" wii.dol dolphin_save_load_settings=enabled port2=513 load run unload
rm "$DIR/mappings.ini"
has "the user's mappings are kept" WiimoteNew Wiimote2 "Buttons/A = \`Libretro/1/Joypad:R2\`"
has "their remote is connected" WiimoteNew Wiimote2 "Source = 1"

if [ -n "$REFERENCE" ]; then
   # The lines with their sections, as their order says nothing
   lines() {
      awk '{ sub(/\r$/, "") } /^\[/ { section = $0; next } NF { print section, $0 }' \
         "$CONFIG/WiimoteNew.ini" "$CONFIG/GCPadNew.ini" | sort
   }
   compare() {
      play new "$CORE" "$@"
      lines > "$DIR/new.ini"
      play old "$REFERENCE" "$@"
      lines > "$DIR/old.ini"
      cmp -s "$DIR/new.ini" "$DIR/old.ini" || fail "the mappings of $*"
   }
   for device in 0 1536 1537 513 769 1025 1281 1793 2049 2305 2561 2817; do
      compare wii.dol port1=$device port2=1 port3=$device port4=1 load run unload
   done
   for device in 0 1 3073; do
      compare gc.dol port1=$device port2=1 port3=1 port4=$device load run unload
   done
   for n in 1 2 3 4 5 6 7 8 9; do
      compare wii.dol sensors=$((n % 4)) port1=$((n % 3 * 256 + 513)) port2=2305 port3=1 \
         port4=513 \
         dolphin_ir_mode=$((n % 3)) dolphin_ir_yaw=$((n * 5)) load run \
         dolphin_swing_modifier=$(echo None L3 Disabled B | cut -d ' ' -f $((n % 4 + 1))) \
         dolphin_ir_modifier=$(echo L3 None R1 | cut -d ' ' -f $((n % 3 + 1))) run \
         dolphin_ir_passthrough=$(echo enabled disabled | cut -d ' ' -f $((n % 2 + 1))) \
         dolphin_ir_mode=$((n / 3 % 3)) dolphin_swing_angle=$((n * 5)) run unload
   done
fi

[ $status -ne 0 ] || echo "inputmap: PASS"
exit $status
