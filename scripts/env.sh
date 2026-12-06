# Source this file:  . scripts/env.sh
#
# Puts the project's private tools on PATH. Everything lives under tools/,
# which scripts/setup-host-tools.sh and scripts/build-toolchain.sh populate
# without root.

PROJ=$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/.." && pwd)
export PROJ
HOSTROOT=$PROJ/tools/host

# Cross toolchains.
#   KCROSS: Debian's m68k-linux-gnu GCC, unpacked from .debs. Used for the
#           kernel and the boot loader (neither links against a libc).
#   UCROSS: crosstool-ng m68k-mackerel-linux-musl, the same toolchain tuple
#           mackerel-linux uses for its 68030 board. Used for userland.
#   NCROSS: crosstool-ng m68k-mackerel-uclinux-uclibc, the tuple
#           mackerel-linux uses for its boards without an MMU. Used for the
#           userland of the Basilisk II system.
export KCROSS=m68k-linux-gnu-
export UCROSS=m68k-mackerel-linux-musl-
export NCROSS=m68k-mackerel-uclinux-uclibc-
XTOOLS=$PROJ/tools/x-tools

# tools/bin holds wrappers (written by setup-host-tools.sh) that set
# LD_LIBRARY_PATH for the unpacked binaries that need it. It is deliberately
# not exported here.
PATH=$PROJ/tools/bin:$XTOOLS/${UCROSS%-}/bin:$XTOOLS/${NCROSS%-}/bin:$PROJ/tools/ct-ng/bin:$HOSTROOT/usr/bin:$PATH
export PATH

# bison and texinfo look for their data relative to /usr unless told otherwise.
export BISON_PKGDATADIR=$HOSTROOT/usr/share/bison
export M4=${M4:-/usr/bin/m4}
export PERL5LIB=$HOSTROOT/usr/share/perl5${PERL5LIB:+:$PERL5LIB}
