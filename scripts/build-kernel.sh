#!/bin/bash
# Configure and build a kernel.
#
#   scripts/build-kernel.sh [SYSTEM]     build vmlinux with the system's root
#                                        filesystem embedded as its initramfs
#   INITRAMFS=none scripts/build-kernel.sh [SYSTEM]   build without an initramfs
#   scripts/build-kernel.sh [SYSTEM] menuconfig       any other make target is
#                                                     passed through
#
# SYSTEM is one of:
#
#   se30      (the default) The kernel for the Macintosh SE/30 and its
#             relatives, with an MMU. Source: src/linux, plain Linux 7.3.5,
#             with kernel/mac_se30_defconfig. Objects in build/linux, root
#             filesystem from build/rootfs.
#   system8   The same kernel with what System 8 needs added: the SE/30's
#             configuration followed by kernel/system8.config. Objects in
#             build/linux-system8, root filesystem from
#             build/rootfs-system8 (scripts/build-userland.sh system8).
#   basilisk  The kernel for the Basilisk II emulator, which has no MMU and
#             no Macintosh hardware. Source: src/linux-mackerel, with the
#             platform in kernel/basilisk/ laid over it, and
#             kernel/basilisk_defconfig. Objects in build/linux-basilisk,
#             root filesystem from build/rootfs-basilisk.
#
# scripts/fetch-sources.sh fetches both source trees.
set -euo pipefail
. "$(dirname "$(readlink -f "$0")")/env.sh"

SYSTEM=se30
case ${1:-} in se30|system8|basilisk) SYSTEM=$1; shift ;; esac
case $SYSTEM in
  se30)
    SRC=$PROJ/src/linux
    O=$PROJ/build/linux
    DEFCONFIG=mac_se30_defconfig
    ROOTFS=$PROJ/build/rootfs
    ;;
  system8)
    SRC=$PROJ/src/linux
    O=$PROJ/build/linux-system8
    DEFCONFIG=system8_defconfig
    ROOTFS=$PROJ/build/rootfs-system8
    ;;
  basilisk)
    SRC=$PROJ/src/linux-mackerel
    O=$PROJ/build/linux-basilisk
    DEFCONFIG=basilisk_defconfig
    ROOTFS=$PROJ/build/rootfs-basilisk
    ;;
esac
CROSS=${CROSS:-$KCROSS}
MAKE=(make -C "$SRC" O="$O" ARCH=m68k CROSS_COMPILE="$CROSS")
# Pass LOCALVERSION explicitly so patched trees do not acquire a "+"/"-dirty"
# suffix in uname -r.
if [ $SYSTEM = basilisk ]; then
  MAKE+=(LOCALVERSION=-basilisk)
else
  MAKE+=(LOCALVERSION=)
fi
[ -f "$SRC/Makefile" ] || { echo "no kernel source at $SRC (run scripts/fetch-sources.sh)"; exit 1; }
mkdir -p "$O"

if [ $SYSTEM = se30 ] || [ $SYSTEM = system8 ]; then
  if ! git -C "$SRC" apply --reverse --check "$PROJ/kernel/mac_asc_irq.patch" 2>/dev/null; then
    git -C "$SRC" apply "$PROJ/kernel/mac_asc_irq.patch"
  fi
elif [ $SYSTEM = basilisk ]; then
  # The platform: new files, copied in, and a patch to the files that have
  # to know about it, applied unless it already is.
  cp -a "$PROJ/kernel/basilisk/overlay/." "$SRC/"
  if ! git -C "$SRC" apply --reverse --check "$PROJ/kernel/basilisk/hooks.patch" 2>/dev/null; then
    git -C "$SRC" apply "$PROJ/kernel/basilisk/hooks.patch"
  fi
fi

# Our defconfigs live in this repository, not in the kernel tree. System 8's
# is put together here: the SE/30's, then the lines it adds.
CONFIG_IN=$PROJ/kernel/$DEFCONFIG
if [ $SYSTEM = system8 ]; then
  # Keep the assembled file under a different name from the make target
  # ($DEFCONFIG): otherwise make in $O sees an existing file and skips it.
  rm -f "$O/$DEFCONFIG"
  CONFIG_IN=$O/$DEFCONFIG.in
  cat "$PROJ/kernel/mac_se30_defconfig" "$PROJ/kernel/system8.config" > "$CONFIG_IN.new"
  if cmp -s "$CONFIG_IN.new" "$CONFIG_IN"; then
    rm "$CONFIG_IN.new"
  else
    mv "$CONFIG_IN.new" "$CONFIG_IN"
  fi
fi
install -m 644 "$CONFIG_IN" "$SRC/arch/m68k/configs/$DEFCONFIG"
if [ ! -f "$O/.config" ] || [ "$CONFIG_IN" -nt "$O/.config" ]; then
  "${MAKE[@]}" "$DEFCONFIG" >/dev/null
fi

# Embed the root filesystem. usr/gen_init_cpio takes a directory plus a list
# of device nodes, so no root (and no fakeroot) is needed to build it.
ROOTFS=${INITRAMFS:-$ROOTFS}
if [ "$ROOTFS" = none ]; then
  "$SRC/scripts/config" --file "$O/.config" --set-str INITRAMFS_SOURCE ""
else
  [ -d "$ROOTFS" ] || { echo "no root filesystem at $ROOTFS (run scripts/build-userland.sh $SYSTEM)"; exit 1; }
  "$SRC/scripts/config" --file "$O/.config" \
    --set-str INITRAMFS_SOURCE "$ROOTFS $PROJ/userland/initramfs-devices.list" \
    --set-val INITRAMFS_ROOT_UID "$(id -u)" --set-val INITRAMFS_ROOT_GID "$(id -g)" \
    --enable INITRAMFS_COMPRESSION_NONE
fi
"${MAKE[@]}" olddefconfig >/dev/null

if [ $# -gt 0 ]; then
  exec "${MAKE[@]}" "$@"
fi
"${MAKE[@]}" -j"$(nproc)" vmlinux

echo
"${CROSS}size" "$O/vmlinux"
"${CROSS}nm" "$O/vmlinux" | awk '$3=="_stext"||$3=="_end"||$3=="__bss_start"{printf "  %-12s 0x%s\n",$3,$1}'
