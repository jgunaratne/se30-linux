#!/usr/bin/env python3
"""Tests the boot loader's flags, and the Mac's own console, on QEMU.

  test/qemu_loader_test.py

Builds a SCSI boot disk with the flags verbose, pause and probe, and with
the kernel packed with xz as it is on a floppy (scripts/make-disk.sh),
starts the machine from a real Quadra 800 ROM (ROM=..., default
roms/qemu/quadra800.rom) and checks that

  * the loader stops and waits, with its report on the screen (a screenshot
    is saved for a human to look at: build/logs/loader-qemu.png),
  * a mouse click makes it carry on, and Linux comes up,
  * looking for more RAM than the ROM reported (the probe flag) finds none:
    on this machine memory that is not there reads as zero whatever was
    written to it, and the loader must not mistake that for RAM,
  * a command typed on the Mac's keyboard reaches the shell on the Mac's
    screen (the other tests only ever use the serial port). The screen is
    saved once more: build/logs/shell-qemu.png.

Then it builds a disk marked as carrying the kernel for the Basilisk II
emulator (the flag basilisk) and checks that the loader, finding itself on
a Mac that is not Basilisk II, stops and says so.

MEM (default 32M) and BOOT_TIMEOUT come from the environment. Exit status
is 0 only if every check passed.
"""

import os
import re
import subprocess
import sys
import time

import emulators

PROJ = emulators.PROJ
NAME = "loader-test"
QUIET_SECONDS = 12
KEYBOARD_MARK = "kbd-ok"
# "echo kbd-ok >/dev/ttyS0" and Return, as keys for QEMU's sendkey.
KEYBOARD_KEYS = ("e c h o spc k b d minus o k spc shift-dot slash d e v "
                 "slash t t y shift-s 0 ret").split()
WRONG_MACHINE_NAME = "wrong-machine-test"
WRONG_MACHINE_SECONDS = 10
WRONG_MACHINE_MESSAGE = "this disk is for the Basilisk II emulator"


def loader_is_running(qemu: emulators.Qemu) -> tuple[bool, str]:
  """Returns whether the CPU is executing stage 2, and where it is."""
  values = emulators.layout()
  start = values["STAGE2_ADDR"]
  registers = qemu.monitor.command("info registers")
  m = re.search(r"PC = ([0-9a-fA-F]+)", registers)
  if not m:
    return False, "no PC in the monitor's reply"
  pc = int(m.group(1), 16)
  return start <= pc < start + values["STAGE2_MAX"], f"PC {pc:#010x}"


def loader_failure(qemu: emulators.Qemu) -> str:
  """Returns what stage 2 gave up with, or "" if it has not.

  It leaves the address of its message in its header (boot/layout.h,
  S2_FAILURE).
  """
  values = emulators.layout()
  where = values["STAGE2_ADDR"] + values["S2_FAILURE"]
  m = re.search(r"0x([0-9a-f]{8})",
                qemu.monitor.command(f"xp /1xw {where:#x}"))
  address = int(m.group(1), 16) if m else 0
  if not address:
    return ""
  dump = qemu.monitor.command(f"xp /64xb {address:#x}")
  text = bytes(int(b, 16) for b in re.findall(r"0x([0-9a-f]{2})\b", dump))
  return text.split(b"\0")[0].decode(errors="replace")


def wrong_machine_test(checks: emulators.Checks, rom: str, mem: str) -> None:
  """Offers the Mac a disk that says its kernel is for Basilisk II."""
  # Any kernel will do: the loader is to stop before it reads one.
  env = dict(os.environ, NAME=WRONG_MACHINE_NAME, FLAGS="basilisk",
             KINDS="scsi")
  subprocess.run([str(PROJ / "scripts/make-disk.sh")], env=env, check=True,
                 stdout=subprocess.DEVNULL)
  disk = PROJ / f"out/{WRONG_MACHINE_NAME}.hda"
  args = ["-drive", f"file={disk},format=raw,if=none,id=hd0,snapshot=on",
          "-device", "scsi-hd,scsi-id=0,drive=hd0"]
  with emulators.Qemu(args, rom=rom, mem=mem) as qemu:
    quiet = qemu.console.quiet_for(WRONG_MACHINE_SECONDS)
    message = loader_failure(qemu)
    checks.record("the loader turns a disk for Basilisk II away",
                  quiet and message == WRONG_MACHINE_MESSAGE,
                  f"it says: {message}" if message else "it did not stop")


def type_on_keyboard(qemu: emulators.Qemu, keys: list[str]) -> None:
  """Presses keys on the guest's keyboard, one after the other."""
  for key in keys:
    qemu.monitor.command(f"sendkey {key}")
    time.sleep(0.25)  # QEMU holds a key for 100 ms; let it come up again


def main() -> int:
  rom = os.environ.get("ROM", str(PROJ / "roms/qemu/quadra800.rom"))
  if not os.path.exists(rom):
    sys.exit(f"no ROM at {rom}")
  mem = os.environ.get("MEM", "32M")
  # xz, as on a floppy: the other test of this boot path, qemu_net_test.py
  # with DISK set, has a disk with the default gzip.
  env = dict(os.environ, NAME=NAME, FLAGS="verbose,pause,probe",
             CMDLINE="console=tty0", COMPRESS="xz")
  subprocess.run([str(PROJ / "scripts/make-disk.sh")], env=env, check=True,
                 stdout=subprocess.DEVNULL)
  disk = PROJ / f"out/{NAME}.hda"
  shot = emulators.LOGS / "loader-qemu.png"

  checks = emulators.Checks()
  args = ["-drive", f"file={disk},format=raw,if=none,id=hd0,snapshot=on",
          "-device", "scsi-hd,scsi-id=0,drive=hd0"]
  with emulators.Qemu(args, rom=rom, mem=mem) as qemu:
    try:
      # A boot that is not held up reaches the shell well within this.
      quiet = qemu.console.quiet_for(QUIET_SECONDS)
      in_loader, where = loader_is_running(qemu)
      qemu.monitor.screenshot(shot)
      checks.record("the loader waits when built with the pause flag",
                    quiet and in_loader, f"{where}; screen saved as {shot}")

      qemu.monitor.command("mouse_button 1")
      time.sleep(0.5)
      qemu.monitor.command("mouse_button 0")
      seconds = qemu.wait_for_shell()
      checks.record("a mouse click starts Linux", True, f"{seconds:.1f}s")

      out, _ = qemu.console.run("sed -n 1p /proc/meminfo")
      m = re.search(r"MemTotal:\s+(\d+)", out)
      total_kb = int(m.group(1)) if m else 0
      # The kernel keeps a few MB to itself; more RAM than the machine has
      # would mean the probe counted something that is not there.
      fitted_kb = int(mem.rstrip("M")) * 1024
      checks.record("the RAM probe found exactly the RAM there is",
                    fitted_kb - 6 * 1024 < total_kb <= fitted_kb,
                    f"MemTotal {total_kb} kB of {fitted_kb} kB fitted")

      # The shell on the screen is told to write to the serial port, which
      # is where this test can see it.
      type_on_keyboard(qemu, KEYBOARD_KEYS)
      try:
        qemu.console.wait_for(KEYBOARD_MARK.encode(), 20)
        typed = True
      except TimeoutError:
        typed = False
      screen = emulators.LOGS / "shell-qemu.png"
      qemu.monitor.screenshot(screen)
      checks.record("the keyboard types into the shell on the screen",
                    typed, f"screen saved as {screen}")
    except (TimeoutError, OSError) as e:
      checks.record("test ran to completion", False, str(e).splitlines()[0])
      print(str(e), file=sys.stderr)

  wrong_machine_test(checks, rom, mem)
  print(checks.summary())
  return 0 if checks.all_passed() else 1


if __name__ == "__main__":
  sys.exit(main())
