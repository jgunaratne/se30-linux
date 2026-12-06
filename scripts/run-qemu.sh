#!/bin/bash
# Start the system in a window, on QEMU's emulated Quadra 800.
#
#   scripts/run-qemu.sh          boot out/linux-se30.hda the way a Mac would:
#                                from the Quadra 800 ROM, through the boot
#                                loader on the disk
#   scripts/run-qemu.sh kernel   have QEMU load the kernel itself: no ROM is
#                                needed, and the boot loader is not involved
#
# A window opens with the Mac's screen in it. Give it the keyboard and type:
# Linux has a root shell there once it is up. To leave, type poweroff, or
# use Machine > Quit in the window's menu. If you click inside the screen
# the window takes the mouse; Ctrl+Alt+G gives it back. The Mac's modem
# port, which has a second shell on it, is under View > serial0.
#
# This is a Quadra 800 with a 68040, not an SE/30: QEMU has no 68030 Mac.
# It shows the boot loader, the kernel and the userland at work, on a
# machine the kernel image also supports. The README says what that does
# and does not prove.
#
# Run it from a terminal on your desktop: the window opens on the session
# the terminal belongs to.
#
#   DISK       image to boot (default out/linux-se30.hda). It is not changed:
#              what Linux writes to it is forgotten when the window closes.
#   ROM        Quadra 800 ROM image (default roms/qemu/quadra800.rom)
#   MEM        RAM (default 16M; the boot loader needs 8M)
#   HTTP_PORT  if set, this port on this machine leads to the Mac's port 80:
#              run "httpd -h /www" in the Mac and open http://localhost:PORT/
set -euo pipefail
. "$(dirname "$(readlink -f "$0")")/env.sh"

MODE=${1:-disk}
DISK=${DISK:-$PROJ/out/linux-se30.hda}
ROM=${ROM:-$PROJ/roms/qemu/quadra800.rom}
MEM=${MEM:-16M}
# QEMU's window is a module, unpacked beside QEMU by setup-host-tools.sh.
MODULES=$PROJ/tools/host/usr/lib/x86_64-linux-gnu/qemu

die() { echo "run-qemu.sh: $*" >&2; exit 1; }

[ -f "$MODULES/ui-gtk.so" ] ||
  die "QEMU's window support is not installed (run scripts/setup-host-tools.sh qemu)"
[ -n "${WAYLAND_DISPLAY:-}${DISPLAY:-}" ] ||
  die "there is no desktop session here to open a window on. Run this from
a terminal on the desktop; over ssh, test/qemu_shell.py and
test/qemu_rom_run.py show the same boot without a window."

nic=user,model=dp83932${HTTP_PORT:+,hostfwd=tcp:127.0.0.1:$HTTP_PORT-:80}
args=(-M q800 -m "$MEM" -name "se30-linux on QEMU's Quadra 800"
      -display gtk -audio none -nic "$nic")
case $MODE in
  disk)
    [ -f "$ROM" ] || die "no ROM at $ROM (or: scripts/run-qemu.sh kernel)"
    [ -f "$DISK" ] || die "no disk image at $DISK (run scripts/make-disk.sh)"
    args+=(-bios "$ROM"
           -drive "file=$DISK,format=raw,if=none,id=hd0,snapshot=on"
           -device scsi-hd,scsi-id=0,drive=hd0)
    ;;
  kernel)
    kernel=$PROJ/build/linux/vmlinux
    [ -f "$kernel" ] || die "no kernel at $kernel (run scripts/build-kernel.sh)"
    # Without -g, this QEMU (11.1.3) hands the kernel a screen that is zero
    # lines high, and Linux then has no console on it.
    args+=(-g 640x480x8 -kernel "$kernel" -append console=tty0)
    ;;
  *)
    die "usage: scripts/run-qemu.sh [disk|kernel]"
    ;;
esac

# Where the desktop offers both, ask for an X11 window rather than a Wayland
# one: that is the kind this script was tried with. Your own GDK_BACKEND
# overrides it.
export GDK_BACKEND=${GDK_BACKEND:-x11,*}

echo "Opening a window. To leave: type poweroff in it, or Machine > Quit."
echo "Ctrl+Alt+G gives the mouse back if the window has taken it."
QEMU_MODULE_DIR=$MODULES exec qemu-system-m68k "${args[@]}"
