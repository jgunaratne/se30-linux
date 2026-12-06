#!/bin/bash
# Run every test there is a ROM for, one after the other, and say how each
# went.
#
#   test/all.sh
#
# The tests and what each needs are listed in the README. A test whose ROM
# image is not in roms/ is skipped and reported as such; the exit status is
# 0 only if none of those that ran failed. Takes about eight minutes.
set -u
PROJ=$(cd "$(dirname "$(readlink -f "$0")")/.." && pwd)
cd "$PROJ" || exit 1

# Each test has its own idea of what ROM means; here they all get their
# default.
unset ROM
QEMU_ROM=$PROJ/roms/qemu/quadra800.rom
IIFX_ROM=$PROJ/roms/maciifx/4147dd77.rom
BASILISK_ROM=$PROJ/roms/basilisk/maciici.rom

results=()
failed=0

# run NAME NEEDED_FILE COMMAND...: an empty NEEDED_FILE means nothing needed.
run() {
  local name=$1 needs=$2; shift 2
  echo
  echo "=== $name"
  if [ -n "$needs" ] && [ ! -f "$needs" ]; then
    echo "skipped: no ${needs#"$PROJ"/}"
    results+=("skipped  $name (no ${needs#"$PROJ"/})")
    return
  fi
  if "$@"; then
    results+=("passed   $name")
  else
    results+=("FAILED   $name")
    failed=1
  fi
}

run "unit tests" "" test/unit.sh
run "QEMU Quadra 800: kernel, userland, network" "" \
  python3 test/qemu_net_test.py
run "QEMU Quadra 800 from its ROM: SCSI disk, network" "$QEMU_ROM" \
  env DISK="$PROJ/out/linux-se30.hda" python3 test/qemu_net_test.py
run "QEMU Quadra 800 from its ROM: loader flags, screen, keyboard" \
  "$QEMU_ROM" python3 test/qemu_loader_test.py
run "MAME Macintosh IIfx (68030): SCSI disk" "$IIFX_ROM" \
  python3 test/mame_boot_test.py
run "MAME Macintosh IIfx (68030): floppy" "$IIFX_ROM" \
  env MEDIA=floppy python3 test/mame_boot_test.py

# System 8 is a separate build too (scripts/build-system8.sh and the three
# steps after it). On this machine it needs no more than a C compiler.
run "System 8 on this machine: window server, Finder, programs" "" \
  python3 test/system8_host_test.py
run "System 8 Classic Mac OS binary & API compatibility, control panel" "" \
  python3 test/system8_classic_test.py
run "System 8 Sound & control panel" "" \
  python3 test/system8_sound_test.py
run "System 8 on QEMU Quadra 800: its disk, screen, mouse, keyboard" \
  "$PROJ/out/system8.hda" python3 test/system8_qemu_test.py

# The Basilisk II system is a separate build, and the emulator a separate
# install: without either there is nothing to test.
BASILISK_BIN=${BASILISK:-/usr/bin/BasiliskII-nojit}
for profile in "iici:Macintosh IIci (16 MB, 640x480)" "se30:Macintosh SE/30 (8 MB, 512x342)"; do
  mach=${profile%%:*}
  desc=${profile#*:}
  name="Basilisk II $desc: Linux, shell, Ethernet, loader check"
  if [ ! -x "$BASILISK_BIN" ]; then
    results+=("skipped  $name (no $BASILISK_BIN)")
  elif [ ! -f out/linux-basilisk.dsk ]; then
    results+=("skipped  $name (no out/linux-basilisk.dsk)")
  else
    run "$name" "$BASILISK_ROM" env MACHINE="$mach" python3 test/basilisk_boot_test.py
  fi
done

echo
echo "=== summary"
printf '%s\n' "${results[@]}"
exit $failed
