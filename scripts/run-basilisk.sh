#!/bin/bash
# Start Linux in a Basilisk II window.
#
#   scripts/run-basilisk.sh               boot as a Macintosh IIci (default):
#                                         68030 + FPU, model ID 5, 16 MB RAM,
#                                         640 x 480 screen (80 x 30 console)
#   scripts/run-basilisk.sh iici          same (explicit)
#   scripts/run-basilisk.sh se30          boot as a Macintosh SE/30:
#                                         68030 + FPU, model ID 3, 8 MB RAM,
#                                         512 x 342 screen (85 x 31, 2x window)
#   scripts/run-basilisk.sh loader        show the boot loader's report instead
#   scripts/run-basilisk.sh se30 loader   ...for the SE/30 profile
#
# Linux comes up to a root shell in the emulator's window. Click into it and
# type. To end it: type "poweroff" at the shell, or close the window, or press
# Enter in the terminal this was started from. (Closing the window is the
# Mac's power key to Basilisk II; Linux answers it by switching off, which
# quits the emulator. Enter in the terminal ends it whatever state it is in.)
#
# What runs here is the Basilisk II no-MMU system (out/linux-basilisk.dsk),
# not the real-Mac MMU kernel (out/linux-se30.*). Basilisk II runs a real
# Mac IIci ROM on an emulated 68030, but emulates neither an MMU nor Mac
# chips; the kernel uses the emulator's own services for its screen, keyboard,
# timer and network (kernel/basilisk/). The boot loader is the same one. To
# see the real-Mac MMU kernel run (on a 68040), use scripts/run-qemu.sh.
#
# Run it from a terminal on your desktop. Basilisk II gets a home directory
# of its own under build/, so a Basilisk II set-up of yours is left alone.
#
#   MACHINE   iici (default) or se30
#   ROM       a ROM Basilisk II supports (default roms/basilisk/maciici.rom,
#             a Macintosh IIci ROM; Basilisk II rejects the SE/30's own ROM)
#   SCREEN    width/height in pixels (default 640/480 for iici, 512/342 for se30)
#   MAG       window magnification factor (default 1 for iici, 2 for se30)
#   RAM_MB    the Mac's memory in MB (default 16 for iici, 8 for se30)
#   ETHER     the network Basilisk II gives the Mac: its "ether" setting.
#             Default slirp, a network it makes up itself, on which Linux
#             gets an address by DHCP and reaches what this machine can
#             reach (10.0.2.2 there is this machine). "none" for no network.
#   BASILISK  the emulator (default /usr/bin/BasiliskII-nojit)
set -euo pipefail
. "$(dirname "$(readlink -f "$0")")/env.sh"

die() { echo "run-basilisk.sh: $*" >&2; exit 1; }

MACHINE=${MACHINE:-iici}
case ${1:-} in
  iici|se30) MACHINE=$1; shift ;;
esac
MODE=${1:-linux}

case $MACHINE in
  iici)
    LABEL="Macintosh IIci"
    MODEL_ID=5
    DEFAULT_SCREEN=640/480
    DEFAULT_MAG=1
    DEFAULT_RAM_MB=16
    ;;
  se30)
    LABEL="Macintosh SE/30"
    MODEL_ID=3
    DEFAULT_SCREEN=512/342
    DEFAULT_MAG=2
    DEFAULT_RAM_MB=8
    ;;
  *)
    die "unknown MACHINE '$MACHINE' (use iici or se30)"
    ;;
esac

ROM=${ROM:-$PROJ/roms/basilisk/maciici.rom}
SCREEN=${SCREEN:-$DEFAULT_SCREEN}
MAG=${MAG:-$DEFAULT_MAG}
RAM_MB=${RAM_MB:-$DEFAULT_RAM_MB}
ETHER=${ETHER:-slirp}
BIN=${BASILISK:-/usr/bin/BasiliskII-nojit}
W=$PROJ/build/basilisk-window

[ -x "$BIN" ] || die "Basilisk II is not installed at $BIN (BASILISK=... for another place)"
[ -f "$ROM" ] || die "no ROM at $ROM"
[ -n "${WAYLAND_DISPLAY:-}${DISPLAY:-}" ] ||
  die "there is no desktop session here to open a window on. Run this from
a terminal on the desktop; test/basilisk_boot_test.py runs without one."

case $MODE in
  linux)
    disk=$PROJ/out/linux-basilisk.dsk
    [ -f "$disk" ] || die "no floppy image at $disk (run scripts/make-disk.sh basilisk)"
    title="se30-linux ($LABEL in Basilisk II)"
    ;;
  loader)
    NAME=basilisk-loader FLAGS=verbose,pause "$PROJ/scripts/make-disk.sh" basilisk >/dev/null
    disk=$PROJ/out/basilisk-loader.dsk
    title="se30-linux boot loader ($LABEL in Basilisk II)"
    ;;
  *)
    die "usage: scripts/run-basilisk.sh [iici|se30] [linux|loader]"
    ;;
esac

# Basilisk II starts the Mac in 1-bit black and white, and Linux leaves it so.
# On 640x480+ (IIci) Linux picks VGA 8x16 (80x30); on 512x342 (SE/30) it picks
# ProFont6x11 (85x31).
mkdir -p "$W/home"
cat > "$W/prefs" <<EOF
rom $ROM
floppy $disk
ramsize $((RAM_MB * 1024 * 1024))
cpu 3
fpu true
modelid $MODEL_ID
screen win/$SCREEN
mag_rate $MAG
scale_nearest true
title $title
nogui true
nosound true
nocdrom true
ignoresegv true
frameskip 1
EOF
[ "$ETHER" = none ] || echo "ether $ETHER" >> "$W/prefs"

# Where the desktop offers both, ask for X11 windows rather than Wayland
# ones: that is what this script was tried with.
x11=()
[ -z "${DISPLAY:-}" ] || x11=(SDL_VIDEODRIVER=x11 GDK_BACKEND=x11)
env HOME="$W/home" SDL_AUDIODRIVER=dummy NO_AT_BRIDGE=1 "${x11[@]}" \
  "$BIN" --config "$W/prefs" >"$W/basilisk.log" 2>&1 </dev/null &
pid=$!
trap 'kill -KILL $pid 2>/dev/null || true' EXIT
trap 'exit 0' INT TERM

if [ -t 0 ]; then
  echo "Basilisk II ($LABEL, 68030, ${RAM_MB} MB, ${SCREEN/\//x}) is running in a window of its own."
  if [ "$MODE" = linux ]; then
    echo "Linux starts there: click into the window and type."
    echo "To end it, type poweroff there, close the window, or press Enter here."
  else
    echo "Press Enter here to end it."
  fi
  while kill -0 $pid 2>/dev/null; do
    # Status 0: a line was typed. 1: end of input. Above 128: a second passed.
    read -r -t 1 _ && break
    [ $? -gt 128 ] || break
  done
else
  wait $pid || true
fi
