#!/bin/bash
# Unit tests that run on the build machine, no emulator needed.
#
#   test/unit.sh
#
# With the SE/30's ROM at roms/macse30/97221136.rom (ROM=... for another
# place), the test of the boot loader's MMU model also walks the translation
# tables in that ROM.
set -euo pipefail
PROJ=$(cd "$(dirname "$(readlink -f "$0")")/.." && pwd)
ROM=${ROM:-$PROJ/roms/macse30/97221136.rom}
mkdir -p "$PROJ/build/test"

${CC:-cc} -std=gnu11 -Wall -Wextra -Werror -O1 -fsanitize=undefined \
  -o "$PROJ/build/test/mmu030_test" "$PROJ/test/mmu030_test.c"
if [ -f "$ROM" ]; then
  extra=()
  for r in "$PROJ/roms/basilisk/maciici.rom" \
           "$PROJ/roms/qemu/quadra800.rom" \
           "$PROJ/roms/mame/maciifx/4147dd77.rom"; do
    [ -f "$r" ] && extra+=("$r")
  done
  "$PROJ/build/test/mmu030_test" "$ROM" "${extra[@]}"
else
  "$PROJ/build/test/mmu030_test"
fi
