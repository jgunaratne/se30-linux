#!/bin/bash
# Build a userland cross toolchain with crosstool-ng, without root.
#
#   scripts/build-toolchain.sh           m68k-mackerel-linux-musl
#   scripts/build-toolchain.sh uclinux   m68k-mackerel-uclinux-uclibc
#
# These are the two toolchain tuples mackerel-linux uses: GCC with musl for
# its 68030 board, which has an MMU (here: the SE/30 system), and GCC with
# uClibc-ng producing "flat" binaries for its boards without one (here: the
# system for Basilisk II, which emulates no MMU). They are built into
# tools/x-tools instead of ~/x-tools so the project stays self-contained.
#
# The first took 12 minutes on a 64-core machine, and 10 GB of disk for its
# work directory, which is removed at the end; the second, 10 minutes.
# Re-running skips whatever is already built.
set -euo pipefail
. "$(dirname "$(readlink -f "$0")")/env.sh"

KIND=${1:-linux}
case $KIND in
  linux)
    TUPLE=m68k-mackerel-linux-musl
    SAMPLE=m68k-unknown-linux-gnu      # the stock MMU m68k Linux sample...
    read -r -d '' CONFIG <<'CFG' || true
CT_ARCH_USE_MMU=y
CT_ARCH_CPU="68030"
# CT_LIBC_GLIBC is not set
CT_LIBC_MUSL=y
CFG
    CHECK='^CT_LIBC_MUSL=y'
    ;;
  uclinux)
    TUPLE=m68k-mackerel-uclinux-uclibc
    SAMPLE=m68k-unknown-uclinux-uclibc # ...and the stock no-MMU one
    # 68000 code runs on every 68k CPU, which is what mackerel-linux needs of
    # this toolchain (it serves a 68008 board too).
    read -r -d '' CONFIG <<'CFG' || true
# CT_ARCH_USE_MMU is not set
CT_ARCH_BINFMT_FLAT=y
CT_ARCH_CPU="68000"
# Flat binaries are linked statically. Left on, this also builds a dynamic
# loader, whose m68k assembly a 68000 cannot run.
# CT_SHARED_LIBS is not set
# With its support for stack protection, uClibc-ng has every program read
# /dev/urandom as it starts, protected or not (nothing built here is). On
# a machine with nothing to seed the kernel's random numbers from, each of
# those reads draws a warning on the console.
# CT_LIBC_UCLIBC_HAS_SSP is not set
CFG
    CHECK='^CT_ARCH_BINFMT_FLAT=y'
    # Two of uClibc-ng's defaults do not suit this target:
    #   - It assumes a 68881 FPU, which a 68000 does not have, and
    #     crosstool-ng has no floating-point setting for m68k to say so.
    #   - It builds its static library as position-independent code. Here
    #     that is code which expects a register to point at the program's
    #     data, which the library's own start-up code neither is nor sets
    #     up; and elf2flt, on finding such code in a program, leaves out the
    #     relocations that all the other code needs. The programs crashed
    #     on their first call.
    UCLIBC_OPTIONS=$'# UCLIBC_HAS_FPU is not set\n# DOPIC is not set'
    ;;
  *)
    echo "usage: scripts/build-toolchain.sh [linux|uclinux]" >&2
    exit 1
    ;;
esac

CTNG_SRC=$PROJ/tools/src/crosstool-ng
CTNG=$PROJ/tools/ct-ng
WORK=$PROJ/tools/src/ct-build-$KIND
TARBALLS=$PROJ/tools/src/tarballs
mkdir -p "$PROJ/tools/src" "$TARBALLS" "$WORK"

# crosstool-ng refuses to run with these set, and they would leak host paths
# into the target libraries anyway.
unset LD_LIBRARY_PATH LIBRARY_PATH CPATH C_INCLUDE_PATH CPLUS_INCLUDE_PATH CFLAGS CXXFLAGS

if [ ! -x "$CTNG/bin/ct-ng" ]; then
  echo "== building crosstool-ng"
  [ -d "$CTNG_SRC/.git" ] || git clone --quiet https://github.com/crosstool-ng/crosstool-ng.git "$CTNG_SRC"
  cd "$CTNG_SRC"
  git checkout --quiet "$(git describe --tags --abbrev=0)"
  echo "   version: $(git describe --tags)"
  ./bootstrap >/dev/null
  ./configure --prefix="$CTNG" >/dev/null
  make -j"$(nproc)" >/dev/null
  make install >/dev/null
fi
echo "== $("$CTNG/bin/ct-ng" version 2>/dev/null | head -1)"

# crosstool-ng 1.29.0 gives every m68k toolchain an MMU, so that even its own
# m68k-unknown-uclinux-uclibc sample comes out as a Linux toolchain. Make the
# MMU a choice again; each kind above then says which it wants.
sed -i '/^config ARCH_M68K$/,/^config ARCH_MICROBLAZE$/ s/select ARCH_USE_MMU$/select ARCH_SUPPORTS_BOTH_MMU/' \
  "$CTNG/share/crosstool-ng/config/gen/arch.in"

if [ -x "$PROJ/tools/x-tools/$TUPLE/bin/$TUPLE-gcc" ]; then
  echo "== $TUPLE already built"; "$PROJ/tools/x-tools/$TUPLE/bin/$TUPLE-gcc" --version | head -1
  exit 0
fi

cd "$WORK"
rm -rf .build .config
# Start from the stock sample and change what differs.
ct-ng "$SAMPLE" >/dev/null
if [ -n "${UCLIBC_OPTIONS:-}" ]; then
  # crosstool-ng's own uClibc-ng configuration, plus our options.
  { cat "$CTNG/share/crosstool-ng/packages/uClibc-ng/config"; echo "$UCLIBC_OPTIONS"; } > uclibc.config
  CONFIG+=$'\n'"CT_LIBC_UCLIBC_CONFIG_FILE=\"$WORK/uclibc.config\""
fi
cat >> .config <<CFG
CT_EXPERIMENTAL=y
CT_TARGET_VENDOR="mackerel"
$CONFIG
# CT_CC_LANG_CXX is not set
# Graphite needs isl, whose only download site (libisl.sourceforge.io) refuses
# connections from some networks. Nothing here needs loop-nest optimisation.
# CT_CC_GCC_USE_GRAPHITE is not set
# CT_DEBUG_GDB is not set
# CT_DEBUG_STRACE is not set
# CT_DEBUG_LTRACE is not set
# CT_DEBUG_DUMA is not set
CT_PREFIX_DIR="$PROJ/tools/x-tools/\${CT_TARGET}"
# CT_PREFIX_DIR_RO is not set
CT_LOCAL_TARBALLS_DIR="$TARBALLS"
CT_SAVE_TARBALLS=y
CT_LOG_PROGRESS_BAR=n
# CT_LOG_TO_FILE is not set
CFG
ct-ng olddefconfig >/dev/null
echo "== toolchain configuration"
grep -E '^CT_(TARGET_VENDOR|ARCH_CPU|LIBC=|LIBC_MUSL=|LIBC_UCLIBC_NG=|ARCH_BINFMT_FLAT=|GCC_VERSION|BINUTILS_VERSION|MUSL_VERSION|UCLIBC_NG_VERSION|LINUX_VERSION|ARCH_FLOAT=)' .config
grep -q "$CHECK" .config || { echo "the configuration asked for did not take"; exit 1; }

echo "== building"
ct-ng build."$(nproc)"
"$PROJ/tools/x-tools/$TUPLE/bin/$TUPLE-gcc" --version | head -1
# The work directory has served its purpose. The downloaded sources stay in
# tools/src/tarballs for a rebuild.
rm -rf "$WORK/.build"
