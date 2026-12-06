#!/bin/bash
# Build System 8: the window server, the Finder and the programs that come
# with it, and lay out the disk they live on.
#
#   scripts/build-system8.sh          build for the Macintosh
#   scripts/build-system8.sh host     build for this machine, to try it and
#                                     to run test/system8_host_test.py
#   SAN=1 scripts/build-system8.sh host
#                                     the same, with the compiler's checks
#                                     for memory and arithmetic mistakes on
#
# For the Macintosh the result is build/system8/volume, a folder that
# scripts/make-disk.sh system8 turns into the disk "Macintosh HD":
#
#   System Folder/System      the window server
#   System Folder/Finder
#   System Folder/Apple Menu Items/...
#   System Folder/Sounds/...  alert sounds (22257 Hz 8-bit mono WAV)
#   Applications/...
#   Documents/, Read Me       from system8/volume
#
# The four steps for the whole system are, in order:
#
#   scripts/build-system8.sh
#   scripts/build-userland.sh system8
#   scripts/build-kernel.sh system8
#   scripts/make-disk.sh system8       out/system8.hda
set -euo pipefail
. "$(dirname "$(readlink -f "$0")")/env.sh"

SRC=$PROJ/system8
TARGET=${1:-m68k}
case $TARGET in
  m68k)
    O=$PROJ/build/system8/m68k
    CROSS=${CROSS:-$UCROSS}
    command -v "${CROSS}gcc" >/dev/null ||
      { echo "no ${CROSS}gcc on PATH (run scripts/build-toolchain.sh)"; exit 1; }
    ;;
  host)
    O=$PROJ/build/system8/host${SAN:+-san}
    CROSS=
    ;;
  *)
    echo "usage: scripts/build-system8.sh [m68k|host]" >&2
    exit 1
    ;;
esac

LOGF=$PROJ/build/logs/system8-$TARGET.log
mkdir -p "$(dirname "$LOGF")"
make -C "$SRC" -j"$(nproc)" O="$O" CROSS="$CROSS" SAN="${SAN:-}" >"$LOGF" 2>&1 ||
  { tail -30 "$LOGF"; exit 1; }

# The disk, as a folder.
V=$PROJ/build/system8/volume-$TARGET${SAN:+-san}
[ $TARGET = m68k ] && V=$PROJ/build/system8/volume
rm -rf "$V"
mkdir -p "$V/System Folder/Apple Menu Items" "$V/System Folder/Preferences" \
         "$V/System Folder/Sounds" "$V/Applications" "$V/Documents" "$V/.Trash"
cp -a "$SRC/volume/." "$V/"
if [ -d "$SRC/sounds" ]; then
  for wav in "$SRC"/sounds/*.wav; do
    [ -f "$wav" ] || continue
    install -m 644 "$wav" "$V/System Folder/Sounds/$(basename "$wav")"
  done
fi

install -m 755 "$O/bin/WindowServer" "$V/System Folder/System"
install -m 755 "$O/bin/Finder" "$V/System Folder/Finder"
install -m 755 "$O/bin/ClassicRunner" "$V/System Folder/Classic"
# Every directory under apps/ is a program for the Applications folder; one
# with a file "menu" is also listed under the system's menu, as an alias.
for dir in "$SRC"/apps/*/; do
  [ -f "$dir/name" ] || continue
  name=$(cat "$dir/name")
  install -m 755 "$O/bin/$name" "$V/Applications/$name"
  if [ -f "$dir/menu" ]; then
    ln -s "../../Applications/$name" "$V/System Folder/Apple Menu Items/$name"
  fi
done
if [ $TARGET = m68k ]; then
  find "$V" -type f -perm -100 -exec "${CROSS}strip" {} +
fi

# Genuine 68000 Classic Mac OS MacBinary II applications, built when a 68k
# cross-compiler is available. They are architecture-independent 68k Mac
# binaries and run identically under both the host and m68k Classic runners.
CLASSIC_CC=
for cand in "${KCROSS}gcc" "${UCROSS}gcc"; do
  if command -v "$cand" >/dev/null 2>&1; then
    CLASSIC_CC=$cand
    break
  fi
done
if [ -n "$CLASSIC_CC" ] && [ -d "$SRC/classic_apps" ]; then
  mkdir -p "$V/Applications/Classic Applications"
  for spec in "$SRC"/classic_apps/*.json; do
    [ -f "$spec" ] || continue
    cname=$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["name"])' "$spec")
    python3 "$SRC/tools/mkclassic.py" "$spec" \
      "$V/Applications/Classic Applications/$cname" "$CLASSIC_CC"
  done
fi

echo "System 8 for $TARGET, in $V:"
find "$V" -type f -perm -100 -printf '  %8s bytes  %P\n' | sort -k3
echo "  $(du -sk "$V" | cut -f1) KB in all"
