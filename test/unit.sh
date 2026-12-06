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

# The parts of System 8's Paint and Write that need no window server are
# tested here too: the pictures and the documents themselves, and their
# files. Those are built with the compiler's checks for memory mistakes
# switched on, where it has them.
S8=$PROJ/system8
S8FLAGS=(-std=gnu11 -Wall -Wextra -Werror -Wno-unused-parameter
         -Wno-missing-field-initializers -Wno-format-truncation -O1 -g
         -I"$S8/include")
SAN=-fsanitize=address,undefined
echo 'int main(void) { return 0; }' |
  ${CC:-cc} $SAN -x c - -o "$PROJ/build/test/san_probe" 2>/dev/null ||
  SAN=-fsanitize=undefined

${CC:-cc} "${S8FLAGS[@]}" $SAN -o "$PROJ/build/test/paint_test" \
  "$PROJ/test/paint_test.c" "$S8/apps/paint/bitmap.c" \
  "$S8/apps/paint/file.c" "$S8/lib/rect.c"
"$PROJ/build/test/paint_test"

${CC:-cc} "${S8FLAGS[@]}" $SAN -o "$PROJ/build/test/write_test" \
  "$PROJ/test/write_test.c" "$S8/apps/write/text.c" "$S8/apps/write/rtf.c"
"$PROJ/build/test/write_test"

${CC:-cc} "${S8FLAGS[@]}" $SAN -o "$PROJ/build/test/sheets_test" \
  "$PROJ/test/sheets_test.c" "$S8/apps/sheets/sheet.c" \
  "$S8/apps/sheets/eval.c" "$S8/apps/sheets/file.c" -lm
"$PROJ/build/test/sheets_test"

${CC:-cc} -std=gnu11 -Wall -Wextra -Werror -O1 -g $SAN -I"$PROJ/boot" \
  -o "$PROJ/build/test/splash_test" "$PROJ/test/splash_test.c"
"$PROJ/build/test/splash_test"

${CC:-cc} "${S8FLAGS[@]}" $SAN -o "$PROJ/build/test/sound_unit_test" \
  "$PROJ/test/sound_unit_test.c" "$S8/lib/wav.c" -lm
"$PROJ/build/test/sound_unit_test" "$S8/sounds"

# Classic 68k CPU, guest Memory Manager, Resource Fork & Line-A trap unit test.
S8O="$PROJ/build/system8/host-san"
[ -f "$S8O/libs8.a" ] || S8O="$PROJ/build/system8/host"
if [ -f "$S8O/libs8.a" ] && [ -f "$S8O/libmacos.a" ]; then
  SAN_FLAGS=
  [ "$S8O" = "$PROJ/build/system8/host-san" ] && SAN_FLAGS="-fsanitize=address,undefined"
  ${CC:-cc} -std=gnu11 -Wall -Wextra -Werror -Wno-format-truncation -O1 $SAN_FLAGS \
    -I"$PROJ/system8/include" -I"$PROJ/system8/classic" -I"$S8O/gen" \
    "$PROJ/test/classic_unit_test.c" \
    "$PROJ/system8/classic/cpu68k.c" "$PROJ/system8/classic/mem.c" \
    "$PROJ/system8/classic/rsrc.c" "$PROJ/system8/classic/traps.c" \
    "$S8O/libmacos.a" "$S8O/libs8.a" \
    -o "$PROJ/build/test/classic_unit_test"
  "$PROJ/build/test/classic_unit_test"
fi
