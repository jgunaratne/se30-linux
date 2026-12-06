#!/usr/bin/env python3
"""Boots QEMU's Quadra 800 from a real ROM and records what happens.

  test/qemu_rom_run.py SECONDS [SHOT_AT...] -- [qemu args...]

e.g. test/qemu_rom_run.py 40 5 10 39 -- \\
       -drive file=out/linux-se30.hda,format=raw,if=none,id=hd0 \\
       -device scsi-hd,scsi-id=0,drive=hd0 -nic user,model=dp83932

For looking at a boot by eye. The machine starts from the Quadra 800 ROM
(ROM=..., default roms/qemu/quadra800.rom) and boots whatever disk the
arguments attach. The screen is saved as build/logs/qemu-rom-<t>.png at
each SHOT_AT second, and the serial port (the Mac's modem port) is logged
to build/logs/qemu-rom-serial.log.
"""

import os
import sys
import time

import emulators

LOGS = emulators.LOGS


def main(argv: list[str]) -> int:
  if "--" in argv:
    split = argv.index("--")
    head, qemu_args = argv[:split], argv[split + 1:]
  else:
    head, qemu_args = argv, []
  if not head:
    sys.exit(__doc__)
  seconds = float(head[0])
  shots = sorted(float(t) for t in head[1:])

  rom = os.environ.get("ROM", str(emulators.PROJ / "roms/qemu/quadra800.rom"))
  serial_log = LOGS / "qemu-rom-serial.log"
  with emulators.Qemu(qemu_args, rom=rom, mem=os.environ.get("MEM", "32M"),
                      log_path=serial_log) as qemu:
    start = time.time()
    for t in shots + [seconds]:
      qemu.console.quiet_for(max(0.0, start + t - time.time()))
      while time.time() < start + t:  # the guest spoke: keep logging it
        qemu.console.quiet_for(start + t - time.time())
      if t in shots:
        png = LOGS / f"qemu-rom-{t:g}.png"
        qemu.monitor.screenshot(png)
        print(f"screenshot at {t:g}s: {png}")

  text = serial_log.read_text(errors="replace").replace("\r", "")
  print(f"--- serial output ({len(text)} bytes): {serial_log} ---")
  print(text[-3000:])
  return 0


if __name__ == "__main__":
  sys.exit(main(sys.argv[1:]))
