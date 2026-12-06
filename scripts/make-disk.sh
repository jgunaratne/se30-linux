#!/bin/bash
# Build the boot loader and assemble a system's boot disks.
#
#   scripts/make-disk.sh [SYSTEM]
#
# SYSTEM is one of:
#
#   se30      (the default) out/linux-se30.dsk  1.44 MB floppy
#                           out/linux-se30.hda  SCSI disk image
#             with the kernel from build/linux
#   basilisk  out/linux-basilisk.dsk  1.44 MB floppy, which is what the
#             Basilisk II emulator starts from, with the kernel from
#             build/linux-basilisk. The loader on it starts that kernel in
#             Basilisk II only (and on Basilisk II, only that kernel).
#   system8   out/system8.hda  SCSI disk image with the kernel from
#             build/linux-system8, and with the disk's last partition
#             made into "Macintosh HD": the whole system, to run from.
#             That is the root filesystem the kernel also carries
#             (build/rootfs-system8) and the folders of System 8
#             (build/system8/volume, from scripts/build-system8.sh). There
#             is no floppy: System 8 is started from the disk it is on.
#
#   CMDLINE='console=ttyS0,9600 console=tty0' scripts/make-disk.sh
#   FLAGS=verbose,pause NAME=diag scripts/make-disk.sh      out/diag.dsk, .hda
#
# Needs the system's kernel built (scripts/build-kernel.sh): the image comes
# from its vmlinux, and stage 2 borrows the kernel's xz and gzip decoders
# and its console font, so it is compiled against the kernel's headers.
#
#   KERNEL   the kernel to put on the disks, as an ELF file linked to run at
#            KERNEL_ADDR (boot/layout.h) (default: the system's vmlinux)
#   CMDLINE  kernel command line (default: console=tty0, the Mac's screen)
#   FLAGS    comma-separated, for troubleshooting:
#            verbose  show what the loader found out about the machine
#            pause    wait for a mouse click or a key before starting Linux
#            probe    look for RAM beyond what the ROM reported
#   COMPRESS how the kernel is packed on the SCSI disk: gzip (default) or
#            xz. On the floppy it is always xz: nothing bigger fits.
#   NAME     base name of the images in out/ (default linux-SYSTEM, or
#            system8)
#   SCSI_MB  size of the SCSI disk image in MB (default 16; 32 for system8)
#   KINDS    which images to build, of "floppy scsi" (default: both for
#            se30, floppy for basilisk)
set -euo pipefail
. "$(dirname "$(readlink -f "$0")")/env.sh"

SYSTEM=${1:-se30}
case $SYSTEM in
  se30)
    K=$PROJ/src/linux
    KO=$PROJ/build/linux
    KINDS=${KINDS:-floppy scsi}
    DEFAULT_CMDLINE="console=tty0"
    ;;
  system8)
    K=$PROJ/src/linux
    KO=$PROJ/build/linux-system8
    KINDS=${KINDS:-scsi}
    # Keep kernel log lines off tty0 so the boot loader's "Welcome to
    # Macintosh" screen stays up until System 8 takes over the frame buffer;
    # the fallback shell on tty1 still triggers deferred console takeover.
    DEFAULT_CMDLINE="console=ttyS0,9600 quiet"
    FLAGS=${FLAGS:+$FLAGS,}splash
    NAME=${NAME:-system8}
    SCSI_MB=${SCSI_MB:-32}
    VOLUME=${VOLUME:-$PROJ/build/system8/volume}
    ;;
  basilisk)
    K=$PROJ/src/linux-mackerel
    KO=$PROJ/build/linux-basilisk
    KINDS=${KINDS:-floppy}
    FLAGS=${FLAGS:+$FLAGS,}basilisk
    # margin:1 keeps any leftover pixel rows/columns black on the inverted
    # 1-bit frame buffer; fonts.c picks 8x16 on 640x480+ (IIci) and
    # ProFont6x11 on 512x342 (SE/30).
    DEFAULT_CMDLINE="console=tty0 fbcon=margin:1"
    ;;
  *)
    echo "usage: scripts/make-disk.sh [se30|system8|basilisk]" >&2
    exit 1
    ;;
esac
B=$PROJ/build/boot
SRC=$PROJ/boot
CROSS=${CROSS:-$KCROSS}
KERNEL=${KERNEL:-$KO/vmlinux}
NAME=${NAME:-linux-$SYSTEM}
CMDLINE=${CMDLINE:-$DEFAULT_CMDLINE}
FLAGS=${FLAGS:-}
SCSI_MB=${SCSI_MB:-16}
COMPRESS=${COMPRESS:-gzip}
mkdir -p "$B" "$PROJ/out"

[ -f "$KERNEL" ] || { echo "no kernel at $KERNEL (run scripts/build-kernel.sh $SYSTEM)"; exit 1; }
[ -f "$KO/include/generated/autoconf.h" ] ||
  { echo "no configured kernel tree at $KO (run scripts/build-kernel.sh $SYSTEM)"; exit 1; }

# The first stage, for a floppy and for a SCSI disk. Plain 68000-safe code up
# to its CPU check, 68020 and cache instructions after it.
for variant in boot1 boot1-scsi; do
  def=; [ $variant = boot1-scsi ] && def=-DSCSI_BOOT
  "${CROSS}gcc" -m68030 $def -c -I"$SRC" -o "$B/$variant.o" "$SRC/boot1.S"
  "${CROSS}ld" -Ttext=0 --oformat binary -o "$B/$variant.bin" "$B/$variant.o"
done

# Stage 2. 68020 code so that it runs on both the 68030 and the 68040; no FPU
# instructions, since not every machine has one.
KINC=(-D__KERNEL__ -I"$K"
      -I"$K/include" -I"$K/arch/m68k/include"
      -I"$KO/include" -I"$KO/arch/m68k/include/generated"
      -I"$K/include/uapi" -I"$K/arch/m68k/include/uapi"
      -I"$KO/include/generated/uapi" -I"$KO/arch/m68k/include/generated/uapi"
      -include "$K/include/linux/compiler-version.h"
      -include "$K/include/linux/kconfig.h")
CFLAGS=(-m68020 -msoft-float -O2 -std=gnu11 -fms-extensions
        -ffreestanding -fno-builtin -nostdlib -fno-pic
        -fno-asynchronous-unwind-tables -fno-stack-protector
        -fno-strict-aliasing -fno-tree-loop-distribute-patterns
        -fno-delete-null-pointer-checks --param=min-pagesize=0
        -Wall -Wno-unused-function)
# Only build the graphical splash into stage 2 when requested (system8 SCSI
# disks); the 1.44 MB se30 floppy is too tight for the extra bitmap art.
case ",$FLAGS," in
  *,splash,*) CFLAGS+=(-DSTAGE2_SPLASH) ;;
esac
for unit in stage2 unpack_xz unpack_gzip; do
  "${CROSS}gcc" "${CFLAGS[@]}" "${KINC[@]}" -I"$SRC" -c -o "$B/$unit.o" "$SRC/$unit.c"
done
"${CROSS}gcc" -m68030 -c -I"$SRC" -o "$B/cpu030.o" "$SRC/cpu030.S"
"${CROSS}gcc" -m68040 -c -I"$SRC" -o "$B/cpu040.o" "$SRC/cpu040.S"
"${CROSS}gcc" -m68020 -c -I"$SRC" -o "$B/rom.o" "$SRC/rom.S"
"${CROSS}gcc" -E -P -x c -I"$SRC" -o "$B/stage2.ld" "$SRC/stage2.ld.S"
"${CROSS}ld" --no-warn-rwx-segments -T "$B/stage2.ld" -o "$B/stage2.elf" \
  "$B/stage2.o" "$B/unpack_xz.o" "$B/unpack_gzip.o" \
  "$B/cpu030.o" "$B/cpu040.o" "$B/rom.o" \
  "$("${CROSS}gcc" -m68020 -msoft-float -print-libgcc-file-name)"
"${CROSS}objcopy" -O binary "$B/stage2.elf" "$B/stage2.bin"

# The kernel image exactly as it sits in memory from its link address on.
"${CROSS}objcopy" -O binary "$KERNEL" "$B/vmlinux.bin"
kernel_end=0x$("${CROSS}nm" "$KERNEL" | awk '$3 == "_end" { print $1 }')
kernel_entry=$("${CROSS}readelf" -h "$KERNEL" | awk '/Entry point address/ { print $4 }')

# mkdisk.py puts a small HFS volume on the SCSI disk if it can import machfs.
export PYTHONPATH=$PROJ/tools/pylib${PYTHONPATH:+:$PYTHONPATH}
common=(stage2="$B/stage2.bin" image="$B/vmlinux.bin"
        kernel_end="$kernel_end" kernel_entry="$kernel_entry"
        cmdline="$CMDLINE" flags="$FLAGS")
for kind in $KINDS; do
  case $kind in
    floppy)
      python3 "$SRC/mkdisk.py" kind=floppy boot1="$B/boot1.bin" "${common[@]}" \
        compress=xz out="$PROJ/out/$NAME.dsk"
      ;;
    scsi)
      python3 "$SRC/mkdisk.py" kind=scsi boot1="$B/boot1-scsi.bin" "${common[@]}" \
        compress="$COMPRESS" size_mb="$SCSI_MB" out="$PROJ/out/$NAME.hda"
      # System 8 lives on the partition the other systems leave empty,
      # and the system moves there to run (system8/tools/ontodisk.c):
      # so it holds the root filesystem as well as System 8's folders.
      if [ $SYSTEM = system8 ]; then
        for dir in "$PROJ/build/rootfs-system8" "$VOLUME"; do
          [ -d "$dir" ] || { echo "no $dir (see scripts/build-system8.sh)"; exit 1; }
        done
        stage=$B/system8-disk
        rm -rf "$stage"
        mkdir -p "$stage"
        cp -a "$PROJ/build/rootfs-system8/." "$stage/"
        cp -a "$VOLUME/." "$stage/"
        rm -f "$stage/init"        # only the kernel's copy of it is run
        python3 "$PROJ/system8/tools/mkvolume.py" "$PROJ/out/$NAME.hda" "$stage"
      fi
      ;;
  esac
done
