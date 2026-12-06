#!/usr/bin/env python3
"""Assembles a boot disk image: a floppy or a SCSI disk.

  mkdisk.py kind=floppy boot1=boot1.bin stage2=stage2.bin image=vmlinux.bin \
            kernel_end=0x316000 kernel_entry=0x2000 out=linux-se30.dsk \
            [cmdline='console=tty0'] [flags=verbose,pause,...] [compress=xz]

  mkdisk.py kind=scsi boot1=boot1-scsi.bin ... out=linux-se30.hda [size_mb=16]

Both carry the same payload: stage 2 (stage2.c) followed by the kernel
image, compressed. They differ in how the Mac ROM gets to it.

A floppy is not a file system. Sectors 0-1 are boot blocks, which the ROM
runs; the payload follows.

A SCSI disk has an Apple partition map, because that is where the ROM looks:
block 0 names a driver, the ROM loads it and calls it. The "driver" here is
the other build of the first stage, which never returns to the ROM. The map
lists it, the payload, a small HFS partition and the rest of the disk as a
partition for Linux.

What the ROM insists on before it calls the driver was found by watching a
Quadra 800 ROM under QEMU: the driver's partition type must start with
"Apple_Driver" and its name with "Maci", its checksum must match, and the
disk must have an "Apple_HFS" partition, whatever is in it.

The image is compressed with xz (compress=xz, the default on a floppy, where
nothing bigger fits) or gzip (the default on a SCSI disk: larger, but much
faster to unpack on a 68030). The xz stream uses a 1 MiB dictionary and a
CRC32 check, which is what the decoder in stage 2 has memory for and
understands. Offsets and field positions come from layout.h, the same header
the loader is built from.

Flags, for finding out why a Mac will not start (see layout.h):

  verbose  show what the loader found out about the machine
  pause    wait for a mouse click or a key before starting Linux
  probe    look for RAM beyond what the ROM reported

And flags that say what is on the disk or how to present start-up:

  basilisk  the kernel is the one for the Basilisk II emulator: the loader
            starts it there and nowhere else, and other kernels not there
  splash    show a "Welcome to Macintosh" startup screen with a progress
            bar instead of the diagnostic text console (ignored with
            verbose or pause)
"""

import gzip
import lzma
import pathlib
import re
import struct
import sys

try:
  # Optional: scripts/setup-host-tools.sh installs it into tools/pylib, and
  # scripts/make-disk.sh puts that on PYTHONPATH.
  import machfs
except ImportError:
  machfs = None

HERE = pathlib.Path(__file__).resolve().parent
FLAG_NAMES = {
    "verbose": "S2_FLAG_VERBOSE",
    "pause": "S2_FLAG_PAUSE",
    "probe": "S2_FLAG_PROBE",
    "basilisk": "S2_FLAG_BASILISK",
    "splash": "S2_FLAG_SPLASH",
}
XZ_DICT_SIZE = 1 << 20
SECTOR = 512

# Apple partition map: status bits of a partition entry.
PM_VALID = 0x01
PM_ALLOCATED = 0x02
PM_IN_USE = 0x04
PM_BOOT_VALID = 0x08
PM_READABLE = 0x10
PM_WRITABLE = 0x20
PM_BOOT_PIC = 0x40
PM_CHAIN_COMPATIBLE = 0x100
PM_REAL_DRIVER = 0x200
PM_PLAIN = PM_VALID | PM_ALLOCATED | PM_IN_USE | PM_READABLE | PM_WRITABLE
PM_DRIVER = (PM_PLAIN | PM_BOOT_VALID | PM_BOOT_PIC | PM_CHAIN_COMPATIBLE
             | PM_REAL_DRIVER)
DRIVER_TYPE_MAC_SCSI = 1
SCSI_DRIVER_SIGNATURE = 0x00010600
HFS_BLOCKS = 2048  # 1 MB: the HFS partition the ROM wants to see

HFS_NOTE = """\
This disk starts Linux on a 68030 or 68040 Macintosh.

The Mac's ROM loads the Linux boot loader from this disk where it would
normally find the disk's driver, so the disk cannot be used from Mac OS:
while it is connected, the Mac starts Linux.

This small volume is only here because the ROM will not load anything
from a disk that has no Macintosh (HFS) partition.
"""


def fail(message: str) -> None:
  """Exits with an error message."""
  sys.exit(f"mkdisk.py: {message}")


def read_layout() -> dict[str, int]:
  """Returns the numeric #defines of layout.h."""
  layout = {}
  pattern = re.compile(r"^#define\s+(\w+)\s+(0x[0-9A-Fa-f]+|\d+)\b")
  for line in (HERE / "layout.h").read_text().splitlines():
    m = pattern.match(line)
    if m:
      layout[m.group(1)] = int(m.group(2), 0)
  return layout


def parse_args(argv: list[str]) -> dict[str, str]:
  """Parses key=value arguments.

  Args:
    argv: The arguments after the program name.

  Returns:
    The values by key, with defaults for the optional ones.
  """
  args = {"cmdline": "console=tty0", "flags": "", "size_mb": "16",
          "compress": ""}
  for arg in argv:
    key, sep, value = arg.partition("=")
    if not sep:
      fail(f"expected key=value, got {arg!r}\n{__doc__}")
    args[key] = value
  required = ("kind", "boot1", "stage2", "image", "kernel_end",
              "kernel_entry", "out")
  missing = [key for key in required if key not in args]
  if missing:
    fail(f"missing {', '.join(missing)}\n{__doc__}")
  if args["kind"] not in ("floppy", "scsi"):
    fail("kind must be floppy or scsi")
  if not args["compress"]:
    args["compress"] = "xz" if args["kind"] == "floppy" else "gzip"
  if args["compress"] not in ("xz", "gzip"):
    fail("compress must be xz or gzip")
  return args


def compress(data: bytes, method: str) -> bytes:
  """Compresses data the way stage 2's decoders expect.

  Args:
    data: The kernel image.
    method: "xz" or "gzip".
  """
  if method == "gzip":
    # No file name and no time stamp: the same input gives the same disk.
    packed = gzip.compress(data, compresslevel=9, mtime=0)
    unpacked = gzip.decompress(packed)
  else:
    filters = [{
        "id": lzma.FILTER_LZMA2,
        "preset": 9 | lzma.PRESET_EXTREME,
        "dict_size": XZ_DICT_SIZE,
    }]
    packed = lzma.compress(
        data, format=lzma.FORMAT_XZ, check=lzma.CHECK_CRC32, filters=filters)
    unpacked = lzma.decompress(packed, format=lzma.FORMAT_XZ)
  if unpacked != data:
    fail("the compressed image does not unpack to the input")
  return packed


def pad_to(data: bytes, multiple: int) -> bytes:
  """Pads data with zero bytes to a multiple of the given size."""
  return data + bytes(-len(data) % multiple)


def build_payload(args: dict[str, str], layout: dict[str, int]) -> bytes:
  """Returns stage 2 with its header filled in, followed by the image."""
  stage2 = bytearray(pad_to(pathlib.Path(args["stage2"]).read_bytes(), SECTOR))
  if not stage2.startswith(b"SE30LinuxBoot\0"):
    fail("stage2 does not start with its header")
  if len(stage2) > layout["STAGE2_MAX"]:
    fail(f"stage 2 is {len(stage2)} bytes, over STAGE2_MAX")

  raw = pathlib.Path(args["image"]).read_bytes()
  kernel_end = int(args["kernel_end"], 0)
  kernel_entry = int(args["kernel_entry"], 0)
  if layout["KERNEL_ADDR"] + len(raw) > kernel_end:
    fail("the image runs past kernel_end")
  if kernel_end + 0x10000 > layout["KERNEL_LIMIT"]:
    fail(f"the kernel ends at {kernel_end:#x}, too close to KERNEL_LIMIT "
         f"({layout['KERNEL_LIMIT']:#x})")

  packed = compress(raw, args["compress"])
  if layout["COMP_ADDR"] + len(pad_to(packed, SECTOR)) > layout["COMP_LIMIT"]:
    fail("the compressed image does not fit its buffer")

  flags = 0
  for name in filter(None, args["flags"].split(",")):
    if name not in FLAG_NAMES:
      fail(f"unknown flag {name!r} (known: {', '.join(FLAG_NAMES)})")
    flags |= layout[FLAG_NAMES[name]]

  cmdline = args["cmdline"].encode("ascii") + b"\0"
  if len(cmdline) > layout["S2_CMDLINE_MAX"]:
    fail("the command line is too long")

  struct.pack_into(">6I", stage2, layout["S2_IMAGE_OFF"], len(stage2),
                   len(packed), len(raw), kernel_end, kernel_entry, flags)
  start = layout["S2_CMDLINE"]
  stage2[start:start + layout["S2_CMDLINE_MAX"]] = cmdline.ljust(
      layout["S2_CMDLINE_MAX"], b"\0")

  print(f"  stage 2      {len(stage2):8d} bytes")
  print(f"  kernel image {len(packed):8d} bytes ({args['compress']} of "
        f"{len(raw)}), "
        f"loads at {layout['KERNEL_ADDR']:#x}, ends at {kernel_end:#x}")
  return bytes(stage2) + packed, len(stage2)


def driver_checksum(code: bytes) -> int:
  """The checksum the ROM computes over a driver before running it."""
  total = 0
  for byte in code[:0x10000]:
    total = (total + byte) & 0xFFFF
    total = ((total << 1) | (total >> 15)) & 0xFFFF
  return total or 0xFFFF


def hfs_volume(blocks: int) -> bytes:
  """Returns a small HFS volume holding a note about the disk.

  Needs the machfs package; without it the partition is left blank, which
  the ROM does not mind.

  Args:
    blocks: Size of the volume in 512-byte blocks.
  """
  if machfs is None:
    print("  (machfs is not installed: the HFS partition is left blank)")
    return bytes(blocks * SECTOR)
  volume = machfs.Volume()
  volume.name = "Linux boot disk"
  note = machfs.File()
  note.type, note.creator = b"TEXT", b"ttxt"
  note.data = HFS_NOTE.replace("\n", "\r").encode("mac_roman")
  volume["Read Me"] = note
  return volume.write(size=blocks * SECTOR, align=SECTOR, desktopdb=False,
                      bootable=False)


def partition_entry(count: int, start: int, blocks: int, name: str, kind: str,
                    status: int, boot_size: int = 0, boot_checksum: int = 0,
                    processor: str = "", signature: int = 0) -> bytes:
  """Returns one 512-byte Apple partition map entry.

  Args:
    count: Number of entries in the whole map.
    start: First block of the partition.
    blocks: Its length in blocks.
    name: Partition name, up to 31 characters.
    kind: Partition type, up to 31 characters.
    status: PM_* bits.
    boot_size: For a driver, its length in bytes.
    boot_checksum: For a driver, its checksum.
    processor: For a driver, the CPU it is for.
    signature: For a driver, the driver signature.
  """
  entry = struct.pack(
      ">2sHIII32s32sIIIIIIIIII16sI",
      b"PM", 0, count, start, blocks, name.encode(), kind.encode(),
      0, blocks, status,      # logical data start, data count, status
      0, boot_size, 0, 0,     # boot start, boot size, load address (2 longs)
      0, 0, boot_checksum,    # entry point (2 longs), checksum
      processor.encode(), signature)
  return entry.ljust(SECTOR, b"\0")


def build_floppy(boot1: bytearray, payload: bytes, stage2_len: int,
                 layout: dict[str, int]) -> bytes:
  """Returns the floppy image: boot blocks, then the payload."""
  if boot1[:2] != b"LK":
    fail("boot1 is not a set of boot blocks (no 'LK' signature)")
  struct.pack_into(">I", boot1, layout["B1_STAGE2_LEN"], stage2_len)
  disk = bytes(boot1) + payload
  spare = layout["FLOPPY_SIZE"] - len(disk)
  if spare < 0:
    fail(f"{len(disk)} bytes do not fit a {layout['FLOPPY_SIZE']}-byte "
         f"floppy ({-spare} too many)")
  print(f"  free         {spare:8d} bytes of {layout['FLOPPY_SIZE']}")
  return disk + bytes(spare)


def build_scsi(boot1: bytearray, payload: bytes, stage2_len: int,
               size_mb: int, layout: dict[str, int]) -> bytes:
  """Returns the SCSI disk image.

  Block 0 is the driver descriptor map, blocks 1-63 the partition map, then
  the driver stand-in, the payload, the HFS partition and a partition for
  Linux to use.
  """
  if boot1[:2] == b"LK":
    fail("boot1 is the floppy build; a SCSI disk needs boot1-scsi.bin")
  driver_lba = layout["SCSI_DRIVER_LBA"]
  payload_lba = layout["SCSI_PAYLOAD_LBA"]
  driver_blocks = len(boot1) // SECTOR
  if driver_lba + driver_blocks != payload_lba:
    fail("layout.h: the payload does not follow the driver")
  struct.pack_into(">I", boot1, layout["B1S_STAGE2_LEN"], stage2_len)
  struct.pack_into(">I", boot1, layout["B1S_PAYLOAD_LBA"], payload_lba)

  total_blocks = size_mb * 1024 * 1024 // SECTOR
  # The partitions after the payload start on megabyte boundaries.
  payload_blocks = len(pad_to(payload, SECTOR)) // SECTOR
  hfs_lba = -(-(payload_lba + payload_blocks) // 2048) * 2048
  linux_lba = hfs_lba + HFS_BLOCKS
  if linux_lba >= total_blocks:
    fail(f"a {size_mb} MB disk is too small")

  block0 = struct.pack(
      ">2sHIHHIHIHH",
      b"ER", SECTOR, total_blocks,
      1, 1, 0,                # device type, device ID, reserved
      1,                      # one driver:
      driver_lba, driver_blocks, DRIVER_TYPE_MAC_SCSI).ljust(SECTOR, b"\0")

  entries = [
      partition_entry(5, 1, layout["SCSI_MAP_BLOCKS"], "Apple",
                      "Apple_partition_map", PM_PLAIN),
      partition_entry(5, driver_lba, driver_blocks, "Macintosh",
                      "Apple_Driver_Linux", PM_DRIVER,
                      boot_size=len(boot1),
                      boot_checksum=driver_checksum(bytes(boot1)),
                      processor="68000", signature=SCSI_DRIVER_SIGNATURE),
      partition_entry(5, payload_lba, hfs_lba - payload_lba, "Linux boot",
                      "Linux_Boot", PM_PLAIN),
      partition_entry(5, hfs_lba, HFS_BLOCKS, "Mac", "Apple_HFS", PM_PLAIN),
      partition_entry(5, linux_lba, total_blocks - linux_lba, "Linux",
                      "Apple_UNIX_SVR2", PM_PLAIN),
  ]
  disk = bytearray(total_blocks * SECTOR)
  disk[0:SECTOR] = block0
  disk[SECTOR:SECTOR * (1 + len(entries))] = b"".join(entries)
  disk[driver_lba * SECTOR:driver_lba * SECTOR + len(boot1)] = boot1
  disk[payload_lba * SECTOR:payload_lba * SECTOR + len(payload)] = payload
  disk[hfs_lba * SECTOR:linux_lba * SECTOR] = hfs_volume(HFS_BLOCKS)
  print(f"  partitions   driver at block {driver_lba}, payload at "
        f"{payload_lba}, HFS at {hfs_lba}, Linux at {linux_lba} "
        f"({(total_blocks - linux_lba) // 2048} MB, unformatted)")
  return bytes(disk)


def main(argv: list[str]) -> int:
  args = parse_args(argv)
  layout = read_layout()
  if layout["SECTOR_SIZE"] != SECTOR:
    fail("layout.h disagrees about the sector size")

  boot1 = bytearray(pathlib.Path(args["boot1"]).read_bytes())
  if len(boot1) != layout["BOOT1_SIZE"]:
    fail(f"boot1 must be {layout['BOOT1_SIZE']} bytes")

  print(f"{args['out']}:")
  print(f"  first stage  {len(boot1):8d} bytes ({args['kind']})")
  payload, stage2_len = build_payload(args, layout)
  if args["kind"] == "floppy":
    disk = build_floppy(boot1, payload, stage2_len, layout)
  else:
    disk = build_scsi(boot1, payload, stage2_len, int(args["size_mb"]), layout)
  pathlib.Path(args["out"]).write_bytes(disk)
  print(f"  command line {args['cmdline']!r}"
        + (f", flags {args['flags']}" if args["flags"] else ""))
  return 0


if __name__ == "__main__":
  sys.exit(main(sys.argv[1:]))
