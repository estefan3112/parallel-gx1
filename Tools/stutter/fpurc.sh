#!/bin/sh
# Floating point and paired single instructions with the record bit set,
# each the last use of its result in its block: fpurc.c writes the
# program, the core runs it on its recompiler and on the interpreter, and
# what each saved (CR and every FPR) must be there and match.
#
#    Tools/stutter/fpurc.sh <core> [frames]
#
# Exits 0 and prints PASS when both runs finish and agree, 1 and FAIL
# otherwise. The recompiler is the core's own (Jit64 on x86-64, JitArm64
# on AArch64). CC builds the harness for the core's machine and RUN, when
# set, runs it there, for instance
#    CC=aarch64-linux-gnu-gcc RUN="qemu-aarch64-static -L /usr/aarch64-linux-gnu"

set -e

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
CORE=$1
FRAMES=${2:-10}
OUT=${OUT:-$PWD/stutter-out}
CC=${CC:-cc}
HOSTCC=${HOSTCC:-cc}
RUN=${RUN:-}

if [ -z "$CORE" ]; then
   echo "usage: $0 <core> [frames]" >&2
   exit 2
fi
case "$CORE" in /*) ;; *) CORE=$PWD/$CORE ;; esac

mkdir -p "$OUT"
case "$(uname -s)" in
   MINGW*|MSYS*) EXE=.exe; LIBS= ;;
   *) EXE=; LIBS="-ldl -lpthread" ;;
esac
INC="-isystem $ROOT/Externals/libretro-common/include -isystem $ROOT/Externals/Vulkan-Headers/include"
$CC -std=c89 -pedantic -Wall -Wextra -Wno-long-long -O2 $INC -o "$OUT/stutter$EXE" \
   "$HERE/stutter.c" "$HERE/allocs.c" $LIBS
$HOSTCC -std=c89 -pedantic -Wall -Wextra -O2 -o "$OUT/fpurc$EXE" "$HERE/fpurc.c"
"$OUT/fpurc$EXE" "$OUT/fpurc.dol" > /dev/null

# the saved block: CR at 0x80, the FPRs at 0x100, the marker at 0x300 of
# 0x80500000, as hex
saved() {
   od -A n -t x1 -v -j $((0x500080)) -N $((0x284)) "$1" | tr -d ' \n'
}

# the FPSCR's condition after each compare: the digit above its low 12 bits
conditions() {
   od -A n -t x1 -v -j $((0x500400)) -N 32 "$1" | tr -d ' \n' | sed 's/.\{12\}\(.\{4\}\)/\1/g' \
      | sed 's/\(.\).../\1/g'
}

status=0
for cpu in jit interpreter; do
   dir="$OUT/fpurc-$cpu"
   rm -rf "$dir"
   mkdir -p "$dir/system/parallel-gx1" "$dir/save"
   cp -r "$ROOT/Data/Sys" "$dir/system/parallel-gx1/Sys"
   opt=
   [ $cpu = interpreter ] && opt="--opt dolphin_cpu_core=0"
   if ! $RUN "$OUT/stutter$EXE" "$CORE" "$OUT/fpurc.dol" --backend software --frames "$FRAMES" \
      --system "$dir/system" --save "$dir/save" --opt dolphin_main_cpu_thread=disabled $opt \
      --ram "$dir/ram.bin" > "$dir/run.txt" 2> "$dir/log.txt"; then
      echo "fpurc $cpu: FAIL (the core stopped; see $dir)"
      status=1
      continue
   fi
   s=$(saved "$dir/ram.bin")
   case "$s" in
      *600df00d) echo "$s" > "$dir/saved.txt" ;;
      *) echo "fpurc $cpu: FAIL (the program did not finish; see $dir)"; status=1 ;;
   esac
   if [ $cpu = interpreter ] && [ "$(conditions "$dir/ram.bin")" != 8421 ]; then
      echo "fpurc $cpu: FAIL (compares left $(conditions "$dir/ram.bin") in the FPSCR, not 8421)"
      status=1
   fi
done

if [ $status -eq 0 ]; then
   if cmp -s "$OUT/fpurc-jit/saved.txt" "$OUT/fpurc-interpreter/saved.txt"; then
      echo "fpurc: PASS (recompiler and interpreter agree)"
   else
      echo "fpurc: FAIL (recompiler and interpreter differ; see $OUT/fpurc-*/saved.txt)"
      status=1
   fi
fi
exit $status
