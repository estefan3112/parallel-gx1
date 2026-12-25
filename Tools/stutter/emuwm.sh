#!/bin/sh
# The emulated Wii Remote on its own: emuwm.c sends it reports as a title
# does, and looks at what it answers of its EEPROM, its bus, its camera, its
# speaker and what is attached to it, and at its savestates.
#
#    Tools/stutter/emuwm.sh [seeds]
#
# Exits 0 and prints PASS when every check holds. By hand, for any change to
# Core/HW/WiimoteEmu, Core/HW/WiimoteCommon or InputCommon/ControllerEmu. No
# core is needed. CFLAGS="-fsanitize=address,undefined" and the like work.

set -e

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
SEEDS=${1:-3}
OUT=${OUT:-$PWD/stutter-out}
CC=${CC:-cc}

mkdir -p "$OUT"
case "$(uname -s)" in
   MINGW*|MSYS*) EXE=.exe; LIBS= ;;
   *) EXE=; LIBS="-lpthread -lm" ;;
esac
case "$(uname -m)" in
   arm64|aarch64) ARCH="-D_M_ARM_64 -D_ARCH_64" ;;
   *) ARCH="-D_M_X86_64 -D_ARCH_64" ;;
esac
CORE=$ROOT/Source/Core
RETRO=$ROOT/Externals/libretro-common
$CC -std=gnu89 -Wall -O1 -g $ARCH $CFLAGS -DHAVE_THREADS -I"$CORE" -isystem "$RETRO/include" \
   -o "$OUT/emuwm$EXE" "$HERE/emuwm.c" "$CORE"/Core/HW/WiimoteEmu/*.c \
   "$CORE"/Core/HW/WiimoteEmu/Extension/*.c "$CORE/Core/HW/WiimoteCommon/DataReport.c" \
   "$CORE"/InputCommon/ControllerEmu/*.c "$CORE"/InputCommon/ControllerEmu/*/*.c \
   "$CORE"/InputCommon/ControlReference/*.c "$CORE/InputCommon/ControllerInterface/CoreDevice.c" \
   "$CORE/Common/FrameClock.c" "$CORE/Common/IniData.c" \
   "$CORE/Common/Matrix.c" "$CORE/Common/PointerWrap.c" "$CORE/Common/Quiesce.c" \
   "$CORE/Common/StringUtil.c" "$CORE/Common/ValueText.c" "$RETRO/rthreads/rthreads.c" \
   "$RETRO/rthreads/retro_eventcount.c" "$RETRO/compat/compat_strl.c" \
   "$RETRO/encodings/encoding_shiftjis.c" $LIBS

status=0
seed=1
while [ "$seed" -le "$SEEDS" ]; do
   "$OUT/emuwm$EXE" "$seed" || { echo "FAIL seed $seed"; status=1; }
   seed=$((seed + 1))
done

[ $status -eq 0 ] && echo "emuwm: PASS"
exit $status
