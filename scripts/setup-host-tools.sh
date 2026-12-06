#!/bin/bash
# Install the host-side build tools into tools/host without root.
#
# Every package is fetched with `apt-get download` (no privileges needed) and
# unpacked with `dpkg -x` into a private prefix. Nothing outside this project
# directory is touched. Source scripts/env.sh afterwards to use the tools.
#
#   scripts/setup-host-tools.sh [group...]
#
# Groups (default: all of them): build cross qemu mame basilisk python. The
# python group is one PyPI package, installed with pip into tools/pylib.
# Basilisk II itself is not fetched: the basilisk group is what its test
# needs besides, and the emulator is expected in /usr/bin (the Debian
# package basilisk2).
set -euo pipefail
PROJ=$(cd "$(dirname "$(readlink -f "$0")")/.." && pwd)
DEBS=$PROJ/tools/debs
HOST=$PROJ/tools/host
mkdir -p "$DEBS" "$HOST"

# What each group needs. Shared libraries are only listed when the stock
# gLinux install does not already provide them (checked with ldd).
PKGS_build="flex bison texinfo texinfo-lib help2man libtool-bin gperf
            libintl-perl libtext-unidecode-perl"
PKGS_cross="gcc-15-m68k-linux-gnu cpp-15-m68k-linux-gnu gcc-15-m68k-linux-gnu-base
            binutils-m68k-linux-gnu libgcc-15-dev-m68k-cross libgcc-s2-m68k-cross
            libatomic1-m68k-cross libc6-m68k-cross libc6-dev-m68k-cross
            linux-libc-dev-m68k-cross"
PKGS_qemu="qemu-system-misc libcapstone5 librdmacm1t64 libibverbs1 libslirp0 libpmem1
           libndctl6 libdaxctl1
           qemu-system-gui qemu-system-modules-opengl"
PKGS_mame="mame mame-data libpugixml1v5 libportaudio2 libportmidi2 libsdl2-ttf-2.0-0"
PKGS_basilisk="xdotool libxdo3"

fetch() {
  local pkg=$1
  # Already unpacked?  One marker file per package.
  [ -e "$HOST/.unpacked-$pkg" ] && return 0
  ( cd "$DEBS" && apt-get download "$pkg" >/dev/null 2>&1 ) || {
    echo "  !! could not download $pkg" >&2; return 1; }
  local deb
  deb=$(ls -t "$DEBS"/"${pkg}"_*.deb 2>/dev/null | head -1)
  [ -n "$deb" ] || { echo "  !! no .deb found for $pkg" >&2; return 1; }
  dpkg -x "$deb" "$HOST"
  touch "$HOST/.unpacked-$pkg"
  echo "  $pkg  ($(basename "$deb"))"
}

groups=("$@"); [ ${#groups[@]} -gt 0 ] || groups=(build cross qemu mame basilisk python)
for g in "${groups[@]}"; do
  if [ "$g" = python ]; then
    # machfs writes the small HFS volume on the SCSI boot disk.
    echo "[python]"
    python3 -m pip install --quiet --upgrade --target "$PROJ/tools/pylib" machfs
    echo "  machfs  (PyPI, into tools/pylib)"
    continue
  fi
  var=PKGS_$g
  [ -n "${!var:-}" ] || { echo "unknown group: $g" >&2; exit 1; }
  echo "[$g]"
  for p in ${!var}; do fetch "$p"; done
done

# Extra packages can be added ad hoc:  EXTRA="libfoo1 libbar2" scripts/setup-host-tools.sh build
for p in ${EXTRA:-}; do fetch "$p"; done

# Wrappers in tools/bin. The unpacked binaries need libraries that live under
# tools/host (libbfd for the m68k binutils, libslirp for QEMU, ...). Setting
# LD_LIBRARY_PATH only inside these wrappers keeps it out of the general
# environment, where it would upset crosstool-ng and could shadow system
# libraries for unrelated programs.
BIN=$PROJ/tools/bin
LIBS=$HOST/usr/lib/x86_64-linux-gnu
mkdir -p "$BIN"
wrap() {  # wrap NAME REAL_BINARY
  [ -x "$2" ] || return 0
  printf '#!/bin/sh\nLD_LIBRARY_PATH=%s${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH} exec %s "$@"\n' \
    "$LIBS" "$2" > "$BIN/$1"
  chmod +x "$BIN/$1"
}
for t in addr2line ar as ld ld.bfd nm objcopy objdump ranlib readelf size strings strip; do
  wrap m68k-linux-gnu-$t "$HOST/usr/bin/m68k-linux-gnu-$t"
done
wrap m68k-linux-gnu-gcc "$HOST/usr/bin/m68k-linux-gnu-gcc-15"
wrap m68k-linux-gnu-cpp "$HOST/usr/bin/m68k-linux-gnu-cpp-15"
# QEMU's window and sound come as modules (qemu-system-gui), which QEMU only
# finds when QEMU_MODULE_DIR points at them. This wrapper leaves that to
# scripts/run-qemu.sh: started any other way, by the tests for one, QEMU
# cannot open a window or make a sound on the desktop.
wrap qemu-system-m68k   "$HOST/usr/bin/qemu-system-m68k"
wrap mame               "$HOST/usr/games/mame"
wrap xdotool            "$HOST/usr/bin/xdotool"

echo "done: $(du -sh "$HOST" | cut -f1) in $HOST"
