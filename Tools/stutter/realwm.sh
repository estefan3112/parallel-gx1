#!/bin/sh
# The real Wii Remotes with made up HID devices: realwm.c looks at what goes
# through a remote, at the slots and the pool, and at the core going while
# remotes are found, do not answer or do not open.
#
#    Tools/stutter/realwm.sh [seeds]
#
# Exits 0 and prints PASS when every check holds. One that does not end is
# stopped after two minutes. By hand, for any change to Core/HW/WiimoteReal.
# No core and no remote is needed. CFLAGS="-fsanitize=thread" and the like
# work.

set -e

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
SEEDS=${1:-2}
OUT=${OUT:-$PWD/stutter-out}
CC=${CC:-cc}

mkdir -p "$OUT"
case "$(uname -s)" in
   MINGW*|MSYS*) EXE=.exe; LIBS="-lwinmm" ;;
   *) EXE=; LIBS="-lpthread" ;;
esac
case "$(uname -m)" in
   arm64|aarch64) ARCH="-D_M_ARM_64 -D_ARCH_64" ;;
   *) ARCH="-D_M_X86_64 -D_ARCH_64" ;;
esac
CORE=$ROOT/Source/Core
RETRO=$ROOT/Externals/libretro-common
$CC -std=gnu89 -Wall -O1 -g $ARCH $CFLAGS -DHAVE_HIDAPI -DHAVE_THREADS \
   -I"$CORE" -isystem "$RETRO/include" -isystem "$ROOT/Externals/hidapi/hidapi-src/hidapi" \
   -o "$OUT/realwm$EXE" "$HERE/realwm.c" \
   "$CORE/Core/HW/WiimoteReal/WiimoteReal.c" "$CORE/Core/HW/WiimoteReal/IOhidapi.c" \
   "$CORE/Core/HW/WiimoteCommon/DataReport.c" "$CORE/Common/FrameClock.c" \
   "$CORE/Common/Quiesce.c" "$CORE/Common/Thread.c" "$RETRO/queues/retro_spsc.c" \
   "$RETRO/rthreads/rthreads.c" "$RETRO/rthreads/retro_eventcount.c" \
   "$RETRO/time/rtime.c" $LIBS

status=0
seed=1
while [ "$seed" -le "$SEEDS" ]; do
   timeout 120 "$OUT/realwm$EXE" "$seed" || { echo "FAIL seed $seed"; status=1; }
   seed=$((seed + 1))
done

[ $status -eq 0 ] && echo "realwm: PASS"
exit $status
