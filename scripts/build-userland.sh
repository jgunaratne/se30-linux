#!/bin/bash
# Build BusyBox and assemble a root filesystem.
#
#   scripts/build-userland.sh [SYSTEM]
#
# SYSTEM is one of:
#
#   se30      (the default) For the Macintosh SE/30 kernel. BusyBox from
#             userland/busybox.config, built with the musl toolchain; scripts
#             from userland/rootfs; result in build/rootfs.
#   system8   The same, for the kernel that starts System 8: the files in
#             userland/rootfs-system8 are laid over it, and three small
#             programs are added that scripts/build-system8.sh builds (run
#             it first): ontodisk, which as /init finds the disk System 8
#             is on and moves the system onto it; volumes, which mounts
#             the other disks; and s8ctl, with which the tests work System
#             8. Result in build/rootfs-system8, which is both what the
#             kernel carries and, with System 8's own folders, what goes
#             on its disk.
#   basilisk  For the Basilisk II kernel, which has no MMU. BusyBox from
#             userland/busybox-basilisk.config, built with the uClibc-ng
#             toolchain as a "flat" binary; scripts from
#             userland/rootfs-basilisk; result in build/rootfs-basilisk.
#
# Both also get the files in userland/rootfs-common.
#
# BusyBox is configured from the system's file on top of allnoconfig and
# linked statically, so the whole userland is one binary plus scripts.
# scripts/build-kernel.sh then embeds the result in the kernel as its
# initramfs.
#
# CROSS selects the compiler prefix (default: the system's toolchain from
# scripts/build-toolchain.sh).
set -euo pipefail
. "$(dirname "$(readlink -f "$0")")/env.sh"

BB_VER=1.36.1
BB_SHA256=b8cc24c9574d809e7279c3be349795c5d5ceb6fdf19ca709f80cde50e47de314
SRC=$PROJ/src/busybox-$BB_VER

DB_VER=2026.94
DB_SHA256=e098034a843699200c8c977a991fff73159735bf795d5f72ef672c41a6b1ae81
DB_SRC=$PROJ/src/dropbear-$DB_VER

SYSTEM=${1:-se30}
OVERLAY=
case $SYSTEM in
  se30|system8)
    CROSS=${CROSS:-$UCROSS}
    O=$PROJ/build/busybox
    DB_O=$PROJ/build/dropbear
    DB_HOST=m68k-linux-musl
    DB_PROGS="dropbear dbclient scp dropbearkey"
    DB_CFLAGS="-Os -ffunction-sections -fdata-sections"
    DB_LTM_CFLAGS="-Os"
    DB_LDFLAGS="-static -Wl,--gc-sections"
    DB_CONF=(--disable-zlib --disable-lastlog --disable-utmp --disable-utmpx
             --disable-wtmp --disable-wtmpx --disable-loginfunc --disable-syslog
             --disable-harden)
    ROOT=$PROJ/build/rootfs
    FRAG=$PROJ/userland/busybox.config
    FILES=$PROJ/userland/rootfs
    BINARY=busybox
    TOOLCHAIN=linux
    if [ $SYSTEM = system8 ]; then
      ROOT=$PROJ/build/rootfs-system8
      OVERLAY=$PROJ/userland/rootfs-system8
      S8BIN=$PROJ/build/system8/m68k/bin
      [ -f "$S8BIN/s8ctl" ] || { echo "no $S8BIN/s8ctl (run scripts/build-system8.sh)"; exit 1; }
    fi
    ;;
  basilisk)
    CROSS=${CROSS:-$NCROSS}
    O=$PROJ/build/busybox-basilisk
    DB_O=$PROJ/build/dropbear-basilisk
    DB_HOST=m68k-uclinux
    DB_PROGS="dbclient scp dropbearkey"
    DB_CFLAGS="-Os -m68000 -fno-common -ffunction-sections -fdata-sections"
    DB_LTM_CFLAGS="-Os -m68000 -fno-common"
    # 16 KB stack for Dropbear crypto on NOMMU (still fits in one 256 KiB block).
    DB_LDFLAGS="-static -Wl,-elf2flt=-s16384 -Wl,--gc-sections"
    DB_CONF=(--disable-zlib --disable-lastlog --disable-utmp --disable-utmpx
             --disable-wtmp --disable-wtmpx --disable-loginfunc --disable-shadow
             --disable-syslog --disable-harden)
    ROOT=$PROJ/build/rootfs-basilisk
    FRAG=$PROJ/userland/busybox-basilisk.config
    FILES=$PROJ/userland/rootfs-basilisk
    # BusyBox's "busybox" is this run through strip, which does not
    # understand flat binaries. They carry no symbols to strip anyway.
    BINARY=busybox_unstripped
    TOOLCHAIN=uclinux
    ;;
  *)
    echo "usage: scripts/build-userland.sh [se30|system8|basilisk]" >&2
    exit 1
    ;;
esac

command -v "${CROSS}gcc" >/dev/null || { echo "no ${CROSS}gcc on PATH (run scripts/build-toolchain.sh $TOOLCHAIN)"; exit 1; }

if [ ! -d "$SRC" ]; then
  TB=$PROJ/src/busybox-$BB_VER.tar.bz2
  [ -f "$TB" ] || curl -fsSL -o "$TB" "https://busybox.net/downloads/busybox-$BB_VER.tar.bz2"
  echo "$BB_SHA256  $TB" | sha256sum -c --quiet
  tar xf "$TB" -C "$PROJ/src"
fi

# BusyBox 1.36's host-side kconfig sources are pre-C23; newer host compilers
# default to C23 and reject them.
HOSTCC="gcc -std=gnu17"
MAKE=(make -C "$SRC" O="$O" ARCH=m68k CROSS_COMPILE="$CROSS" HOSTCC="$HOSTCC")
mkdir -p "$O"

# Start from allnoconfig, then apply the fragment. Options the fragment turns
# on can reveal sub-options that default to "y"; oldconfig takes those
# defaults, and the check below then insists the fragment names them too, so
# the fragment stays the complete list of what is in the binary.
"${MAKE[@]}" allnoconfig >/dev/null
while IFS= read -r line; do
  case "$line" in CONFIG_*=*) ;; *) continue ;; esac
  key=${line%%=*}; val=${line#*=}
  sed -i -e "/^$key=/d" -e "/^# $key is not set/d" "$O/.config"
  if [ "$val" = n ]; then echo "# $key is not set"; else echo "$line"; fi >> "$O/.config"
done < "$FRAG"
( yes "" || true ) | "${MAKE[@]}" oldconfig >/dev/null

# The fragment and the result must agree in both directions: everything asked
# for is there (else: a typo or an unmet dependency), and nothing is switched
# on that the fragment does not name (else: a default-y sub-option crept in).
missing=0
while IFS= read -r line; do
  case "$line" in CONFIG_*=n|"") continue ;; CONFIG_*=*) ;; *) continue ;; esac
  grep -qxF "$line" "$O/.config" || { echo "  not applied: $line"; missing=1; }
done < "$FRAG"
[ $missing -eq 0 ] || { echo "$(basename "$FRAG") has options BusyBox $BB_VER did not accept"; exit 1; }
extra=$(grep -E '^CONFIG_[A-Z0-9_]+=y$' "$O/.config" | grep -vxF -f <(grep -E '^CONFIG_' "$FRAG") \
        | grep -vE '^CONFIG_(HAVE_DOT_CONFIG|PLATFORM_LINUX)=y$' || true)
if [ -n "$extra" ]; then
  echo "enabled by default but not named in $(basename "$FRAG") (add as =y or =n):"
  echo "$extra" | sed 's/^/  /'
  exit 1
fi

# The compiler warnings BusyBox 1.36 draws from a current GCC go to the log.
LOGF=$PROJ/build/logs/$(basename "$O").log
mkdir -p "$(dirname "$LOGF")"
"${MAKE[@]}" -j"$(nproc)" "$BINARY" >"$LOGF" 2>&1 || { tail -30 "$LOGF"; exit 1; }
"${MAKE[@]}" busybox.links >>"$LOGF" 2>&1

# Dropbear SSH: modern fast crypto (Curve25519 + Ed25519 + ChaCha20/AES-CTR).
if [ ! -d "$DB_SRC" ]; then
  DB_TB=$PROJ/src/dropbear-$DB_VER.tar.bz2
  [ -f "$DB_TB" ] || curl -fsSL -o "$DB_TB" "https://matt.ucc.asn.au/dropbear/releases/dropbear-$DB_VER.tar.bz2"
  echo "$DB_SHA256  $DB_TB" | sha256sum -c --quiet
  tar xf "$DB_TB" -C "$PROJ/src"
fi
mkdir -p "$DB_O"
if [ ! -f "$DB_O/Makefile" ] || ! cmp -s "$PROJ/userland/dropbear-localoptions.h" "$DB_O/localoptions.h"; then
  rm -rf "$DB_O" && mkdir -p "$DB_O"
  cp "$PROJ/userland/dropbear-localoptions.h" "$DB_O/localoptions.h"
  (cd "$DB_O" && \
    CC="${CROSS}gcc" AR="${CROSS}ar" RANLIB="${CROSS}ranlib" \
    CFLAGS="$DB_CFLAGS" LTM_CFLAGS="$DB_LTM_CFLAGS" LDFLAGS="$DB_LDFLAGS" \
    "$DB_SRC/configure" --host="$DB_HOST" "${DB_CONF[@]}" >"$PROJ/build/logs/$(basename "$DB_O")-configure.log" 2>&1)
fi
DB_LOG=$PROJ/build/logs/$(basename "$DB_O").log
make -C "$DB_O" -j"$(nproc)" PROGRAMS="$DB_PROGS" MULTI=1 STATIC=1 dropbearmulti >"$DB_LOG" 2>&1 || { tail -30 "$DB_LOG"; exit 1; }

rm -rf "$ROOT"
mkdir -p "$ROOT"/{bin,sbin,usr/bin,usr/sbin,etc,etc/dropbear,proc,sys,dev,tmp,root,root/.ssh,mnt,var/run}
chmod 700 "$ROOT/root/.ssh"
install -m 755 "$O/$BINARY" "$ROOT/bin/busybox"
install -m 755 "$DB_O/dropbearmulti" "$ROOT/usr/bin/dropbearmulti"
if [ $SYSTEM = basilisk ]; then
  [ "$(head -c 4 "$ROOT/bin/busybox")" = bFLT ] ||
    { echo "$O/$BINARY is not a flat binary"; exit 1; }
  [ "$(head -c 4 "$ROOT/usr/bin/dropbearmulti")" = bFLT ] ||
    { echo "$DB_O/dropbearmulti is not a flat binary"; exit 1; }
else
  "${CROSS}strip" "$ROOT/bin/busybox" "$ROOT/usr/bin/dropbearmulti"
fi
for link in ssh dbclient scp dropbearkey ssh-keygen; do
  ln -sf dropbearmulti "$ROOT/usr/bin/$link"
done
if [ $SYSTEM != basilisk ]; then
  ln -sf ../bin/dropbearmulti "$ROOT/usr/sbin/dropbear"
fi
while IFS= read -r path; do
  [ "$path" = /bin/busybox ] && continue
  mkdir -p "$ROOT$(dirname "$path")"
  ln -sf /bin/busybox "$ROOT$path"
done < "$O/busybox.links"
ln -sf /bin/busybox "$ROOT/init"          # what the kernel runs from an initramfs
cp -a "$PROJ/userland/rootfs-common/." "$ROOT/"
cp -a "$FILES/." "$ROOT/"
if [ -n "$OVERLAY" ]; then
  cp -a "$OVERLAY/." "$ROOT/"
  mkdir -p "$ROOT/Volumes"
  # Its /init is a program of its own. The link goes first, or the program
  # would be written through it, to wherever it points on this machine.
  rm -f "$ROOT/init"
  install -m 755 "$S8BIN/ontodisk" "$ROOT/init"
  install -m 755 "$S8BIN/volumes" "$ROOT/sbin/volumes"
  install -m 755 "$S8BIN/s8ctl" "$ROOT/usr/bin/s8ctl"
  "${CROSS}strip" "$ROOT/init" "$ROOT/sbin/volumes" "$ROOT/usr/bin/s8ctl"
fi

applets=$(wc -l < "$O/busybox.links")
echo "busybox $BB_VER: $(stat -c %s "$ROOT/bin/busybox") bytes, $applets applets, $("${CROSS}gcc" -dumpmachine)"
echo "dropbear $DB_VER: $(stat -c %s "$ROOT/usr/bin/dropbearmulti") bytes ($DB_PROGS)"
echo "rootfs: $(du -sk "$ROOT" | cut -f1) KB in $ROOT, about $(cd "$ROOT" && find . | cpio -o -H newc 2>/dev/null | gzip -9 | wc -c) bytes as a gzip cpio"
