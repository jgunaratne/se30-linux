#!/bin/bash
# Start System 8 in a window, on QEMU's emulated Quadra 800.
#
#   scripts/run-system8.sh          boot out/system8.hda the way a Mac would:
#                                   from the Quadra 800 ROM, through the boot
#                                   loader on the disk
#   scripts/run-system8.sh kernel   have QEMU load the kernel itself: no ROM
#                                   is needed, and the boot loader is not
#                                   involved
#
# A window opens with the Mac's screen in it. Click inside it and the window
# takes the mouse, which is then the Mac's; Ctrl+Alt+G gives it back. The
# desktop comes up a few seconds later. To leave, choose Shut Down from the
# Special menu, or use Machine > Quit in the window's own menu. The Mac's
# modem port, which has a root shell on it, is under View > serial0.
#
# The Command key is whichever key your keyboard and desktop pass through
# as "Super" or "Meta"; many do not. Control does the same in System 8, so
# Control-W closes a window and Control-N makes a folder.
#
# This is a Quadra 800 with a 68040, not an SE/30: QEMU has no 68030 Mac.
# docs/system8.md says what that does and does not prove.
#
#   DISK   image to boot (default out/system8.hda)
#   KEEP   set to 1 to have what you do written to the image, so that it is
#          there next time. By default the image is not changed: what System
#          8 writes to its disk is forgotten when the window closes.
#   ROM    Quadra 800 ROM image (default roms/qemu/quadra800.rom)
#   MEM    RAM (default 16M; the boot loader needs 8M)
#   SIZE   the screen, as WIDTHxHEIGHTxDEPTH (default 640x480x8). From the
#          ROM the Mac starts in 256 colors whatever depth is asked for, and
#          the one other size it takes is 1152x870x8. With "kernel" there
#          is 800x600x8 as well, and 640x480 can have 24 bits per pixel
#          (millions of colors), 4 or 2 (grays), or 1. That last is black
#          and white as an SE/30's screen is, but QEMU's window shows it
#          washed out, because no ROM has loaded the video card's palette:
#          to see that look, choose Black & White in Appearance instead.
#   AUDIO  QEMU audio backend (default auto: picks pipewire, pa, or sdl when
#          an audio session is available, else none). Pass AUDIO=none to mute.
set -euo pipefail
. "$(dirname "$(readlink -f "$0")")/env.sh"

MODE=${1:-disk}
DISK=${DISK:-$PROJ/out/system8.hda}
ROM=${ROM:-$PROJ/roms/qemu/quadra800.rom}
MEM=${MEM:-16M}
SIZE=${SIZE:-640x480x8}
KEEP=${KEEP:-}
AUDIO=${AUDIO:-auto}
# QEMU's window is a module, unpacked beside QEMU by setup-host-tools.sh.
MODULES=$PROJ/tools/host/usr/lib/x86_64-linux-gnu/qemu

die() { echo "run-system8.sh: $*" >&2; exit 1; }

[ -f "$MODULES/ui-gtk.so" ] ||
  die "QEMU's window support is not installed (run scripts/setup-host-tools.sh qemu)"
[ -n "${WAYLAND_DISPLAY:-}${DISPLAY:-}" ] ||
  die "there is no desktop session here to open a window on. Run this from
a terminal on the desktop; over ssh, test/system8_qemu_test.py boots the
same disk without a window and saves pictures of the screen."
[ -f "$DISK" ] || die "no disk image at $DISK (run scripts/make-disk.sh system8)"

if [ "$AUDIO" = auto ]; then
  if [ -f "$MODULES/audio-pipewire.so" ] && [ -S "${XDG_RUNTIME_DIR:-}/pipewire-0" ]; then
    AUDIO=pipewire
  elif [ -f "$MODULES/audio-pa.so" ] && { [ -n "${PULSE_SERVER:-}" ] || [ -S "${XDG_RUNTIME_DIR:-}/pulse/native" ]; }; then
    AUDIO=pa
  elif [ -f "$MODULES/audio-sdl.so" ]; then
    AUDIO=sdl
  else
    AUDIO=none
  fi
fi

snapshot=on
[ -z "$KEEP" ] || snapshot=off
args=(-M q800 -m "$MEM" -name "System 8 on QEMU's Quadra 800"
      -display gtk -audio "$AUDIO" -nic user,model=dp83932 -g "$SIZE"
      -drive "file=$DISK,format=raw,if=none,id=hd0,snapshot=$snapshot"
      -device scsi-hd,scsi-id=0,drive=hd0)
case $MODE in
  disk)
    [ -f "$ROM" ] || die "no ROM at $ROM (or: scripts/run-system8.sh kernel)"
    args+=(-bios "$ROM")
    ;;
  kernel)
    kernel=$PROJ/build/linux-system8/vmlinux
    [ -f "$kernel" ] || die "no kernel at $kernel (run scripts/build-kernel.sh system8)"
    args+=(-kernel "$kernel" -append "console=ttyS0,9600 quiet")
    ;;
  *)
    die "usage: scripts/run-system8.sh [disk|kernel]"
    ;;
esac

# Where the desktop offers both, ask for an X11 window rather than a Wayland
# one: that is the kind this script was tried with. Your own GDK_BACKEND
# overrides it.
export GDK_BACKEND=${GDK_BACKEND:-x11,*}

echo "Opening a window. To leave: Special > Shut Down, or Machine > Quit."
echo "Ctrl+Alt+G gives the mouse back if the window has taken it."
if [ -z "$KEEP" ]; then
  echo "What you change on the disk is forgotten afterwards (KEEP=1 keeps it)."
fi
QEMU_MODULE_DIR=$MODULES exec qemu-system-m68k "${args[@]}"
