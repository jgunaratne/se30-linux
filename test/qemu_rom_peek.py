#!/usr/bin/env python3
"""Boots QEMU's Quadra 800 from the ROM and inspects it with the monitor.

  test/qemu_rom_peek.py SECONDS 'monitor command' ... -- [qemu args...]

e.g. test/qemu_rom_peek.py 25 'info registers' 'xp /8xw 0x760000' -- \\
       -drive file=out/linux-se30.hda,format=raw,if=none,id=hd0 \\
       -device scsi-hd,scsi-id=0,drive=hd0

Runs the machine for SECONDS, stops it, then sends each command to QEMU's
human monitor and prints the reply. A debugging aid for the boot loader:
it shows where the CPU is and what is in memory.
"""

import os
import sys

import emulators


def main(argv: list[str]) -> int:
  if "--" in argv:
    split = argv.index("--")
    head, qemu_args = argv[:split], argv[split + 1:]
  else:
    head, qemu_args = argv, []
  if not head:
    sys.exit(__doc__)
  seconds = float(head[0])
  commands = head[1:]

  rom = os.environ.get("ROM", str(emulators.PROJ / "roms/qemu/quadra800.rom"))
  with emulators.Qemu(qemu_args, rom=rom,
                      mem=os.environ.get("MEM", "32M")) as qemu:
    qemu.console.quiet_for(seconds)
    qemu.monitor.command("stop")
    for text in commands:
      print(f"(qemu) {text}\n{qemu.monitor.command(text)}")
  return 0


if __name__ == "__main__":
  sys.exit(main(sys.argv[1:]))
