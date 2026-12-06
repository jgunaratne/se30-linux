#!/usr/bin/env python3
"""Puts System 8's disk, "Macintosh HD", into a SCSI disk image.

  mkvolume.py DISK.hda FOLDER [NAME]

DISK.hda is an image made by boot/mkdisk.py: its last partition, the one for
Linux, is empty. This fills that partition with a Linux (ext2) filesystem
called NAME that holds what is in FOLDER, with everything owned by root.

It needs mke2fs and debugfs, from e2fsprogs, and no privileges: the
filesystem is made in a file of its own and copied into place.
"""

import os
import pathlib
import shutil
import struct
import subprocess
import sys
import tempfile

SECTOR = 512
LINUX_TYPE = "Apple_UNIX_SVR2"
# Where e2fsprogs is on a system that keeps it from ordinary users' PATH.
SBIN = ("/sbin", "/usr/sbin")


def fail(message: str) -> None:
  print(f"mkvolume: {message}", file=sys.stderr)
  sys.exit(1)


def tool(name: str) -> str:
  """Returns the path of one of e2fsprogs' programs."""
  found = shutil.which(name)
  if found:
    return found
  for directory in SBIN:
    path = os.path.join(directory, name)
    if os.access(path, os.X_OK):
      return path
  fail(f"{name} is needed and was not found (it is part of e2fsprogs)")


def linux_partition(disk: pathlib.Path) -> tuple[int, int]:
  """Returns the first block and the length of the partition for Linux.

  Reads the Apple partition map, which starts in block 1.
  """
  with open(disk, "rb") as f:
    f.seek(SECTOR)
    first = f.read(SECTOR)
    if first[:2] != b"PM":
      fail(f"{disk} has no Apple partition map")
    (count,) = struct.unpack_from(">I", first, 4)
    for n in range(count):
      f.seek(SECTOR * (1 + n))
      entry = f.read(SECTOR)
      if entry[:2] != b"PM":
        break
      start, blocks = struct.unpack_from(">II", entry, 8)
      kind = entry[48:80].split(b"\0")[0].decode("ascii", "replace")
      if kind == LINUX_TYPE:
        return start, blocks
  fail(f"{disk} has no {LINUX_TYPE} partition")


def owned_by_root(image: str, folder: pathlib.Path) -> None:
  """Makes root the owner of every file in the filesystem in image.

  mke2fs copies the owner along with each file, and the owner of the files
  in the build is whoever built them.
  """
  commands = []
  for directory, dirs, files in os.walk(folder):
    for name in dirs + files:
      path = "/" + os.path.relpath(os.path.join(directory, name), folder)
      if '"' in path:
        fail(f'a name with a " in it cannot go on the disk: {path}')
      commands.append(f'set_inode_field "{path}" uid 0')
      commands.append(f'set_inode_field "{path}" gid 0')
  with tempfile.NamedTemporaryFile("w", suffix=".debugfs") as script:
    script.write("\n".join(commands) + "\n")
    script.flush()
    result = subprocess.run([tool("debugfs"), "-w", "-f", script.name, image],
                            capture_output=True, text=True, check=False)
  problems = [line for line in result.stderr.splitlines()
              if line and not line.startswith("debugfs ")]
  if result.returncode or problems:
    fail("debugfs could not set the owners:\n" + "\n".join(problems[:10]))


def main(argv: list[str]) -> int:
  if len(argv) not in (2, 3):
    print(__doc__, file=sys.stderr)
    return 2
  disk = pathlib.Path(argv[0])
  folder = pathlib.Path(argv[1])
  name = argv[2] if len(argv) == 3 else "Macintosh HD"
  if not folder.is_dir():
    fail(f"no folder at {folder} (run scripts/build-system8.sh)")
  if len(name.encode()) > 16:
    fail("an ext2 filesystem's name is at most 16 bytes")

  start, blocks = linux_partition(disk)
  fs_blocks = blocks * SECTOR // 4096
  with tempfile.NamedTemporaryFile(suffix=".ext2", dir=disk.parent) as image:
    # Plain ext2 as the kernel's ext2 driver knows it: 4 KB blocks match
    # m68k PAGE_SIZE so sparse ELF gaps never split a page across two
    # mac_esp scatter-gather reads, and no space is kept back for root.
    result = subprocess.run(
        [tool("mke2fs"), "-q", "-F", "-t", "ext2", "-b", "4096", "-m", "0",
         "-I", "128", "-O", "^resize_inode,^dir_index,^ext_attr",
         "-E", "root_owner=0:0", "-L", name, "-d", str(folder),
         image.name, str(fs_blocks)],
        capture_output=True, text=True, check=False)
    if result.returncode:
      fail(f"mke2fs failed:\n{result.stderr.strip()}")
    owned_by_root(image.name, folder)
    data = pathlib.Path(image.name).read_bytes()
  if len(data) > blocks * SECTOR:
    fail("the filesystem came out bigger than its partition")
  with open(disk, "r+b") as f:
    f.seek(start * SECTOR)
    f.write(data)

  # Not through links: the ones for BusyBox lead out of the folder.
  used = sum(p.lstat().st_size for p in folder.rglob("*")
             if p.is_file() and not p.is_symlink())
  print(f"  \"{name}\"    ext2, {fs_blocks * 4 // 1024} MB at block {start}, "
        f"{used // 1024} KB of files from {folder.name}/")
  return 0


if __name__ == "__main__":
  sys.exit(main(sys.argv[1:]))
