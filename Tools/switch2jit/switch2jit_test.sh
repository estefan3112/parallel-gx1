#!/bin/sh
# Builds switch2jit_test and runs it by every way the system may have code
# memory. SANITIZE=1 builds it with the address and undefined behaviour
# sanitizers.
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
work=$(mktemp -d) || exit 1
trap 'rm -rf "$work"' EXIT
flags="-O1 -Wall -Wextra -Wdeclaration-after-statement -D__SWITCH__ -D__SWITCH2__"
[ -n "$SANITIZE" ] && flags="$flags -g -fsanitize=address,undefined"
${CC:-cc} $flags -I"$here/sdk" -I"$root/Source/Core" -I"$root/Externals/libretro-common/include" \
   -o "$work/test" "$here/switch2jit_test.c" "$root/Source/Core/Common/MemoryUtilSwitch.c" || exit 1
for way in 0 1 2; do
   ASAN_OPTIONS=detect_leaks=0 "$work/test" $way || exit 1
done
