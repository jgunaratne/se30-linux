#!/bin/bash
# Fetch the kernel sources this project builds, both from
# crmaykish/mackerel-linux, a Linux tree for the Mackerel 68k boards, at the
# revisions the build was developed against (Linux 7.3.5):
#
#   src/linux           branch "main": plain Linux. The SE/30 system is built
#                       from it with kernel/mac_se30_defconfig and no patches,
#                       since the Macintosh support it uses is all in mainline.
#   src/linux-mackerel  branch "mackerel": the same plus the Mackerel boards,
#                       among them the ones without an MMU. The system for
#                       Basilisk II, which emulates no MMU, is built from it
#                       with the Basilisk II platform in kernel/basilisk/
#                       laid over it.
#
#   scripts/fetch-sources.sh        clone both, or move existing clones to the
#                                   pinned revisions
#
# Only those two revisions are fetched, not the history; checked out they
# take about 2 GB each. BusyBox is fetched by scripts/build-userland.sh,
# which checks its checksum.
set -euo pipefail
. "$(dirname "$(readlink -f "$0")")/env.sh"

REPO=${LINUX_REPO:-https://github.com/crmaykish/mackerel-linux}

# fetch DEST REV
fetch() {
  local dest=$1 rev=$2
  if [ -d "$dest/.git" ]; then
    if [ "$(git -C "$dest" rev-parse HEAD)" = "$rev" ]; then
      echo "$dest is at $rev already"
      return
    fi
  else
    mkdir -p "$dest"
    git -C "$dest" init -q
    git -C "$dest" remote add origin "$REPO"
  fi
  git -C "$dest" fetch --depth 1 origin "$rev"
  git -C "$dest" checkout -q --detach FETCH_HEAD
  echo "$dest is at $(git -C "$dest" rev-parse HEAD)"
}

fetch "${LINUX_SRC:-$PROJ/src/linux}" \
  "${LINUX_REV:-4fa7985a3433f5815a558b7a099d6498aa5cef9b}"
fetch "${MACKEREL_SRC:-$PROJ/src/linux-mackerel}" \
  "${MACKEREL_REV:-dcf44ec5fa930fdf26dd379ea285865d5a67dde1}"
