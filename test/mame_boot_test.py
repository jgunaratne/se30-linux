#!/usr/bin/env python3
"""Boots a Linux boot disk on one of MAME's 68030 Macintoshes.

  test/mame_boot_test.py                 the SCSI image, on a Macintosh IIfx
  MEDIA=floppy test/mame_boot_test.py    the floppy image
  MACHINE=macse30 test/mame_boot_test.py

MAME runs the Mac's own ROM on an emulated 68030 with its MMU, so this is
the test of everything QEMU's 68040 Quadra cannot show: the ROM loading the
boot loader from a disk, the loader checking and then switching off the
ROM's address translation on a 68030, and the kernel and userland starting
up on that CPU. It builds a disk whose kernel console is the serial port
(scripts/make-disk.sh), boots it, and follows the boot from the outside:
through a script inside MAME that watches the loader and the CPU's MMU
registers (mame_watch.lua), and through what arrives on the serial port.

What it needs. MAME wants the ROM of every chip it emulates, as files under
roms/<set>/ (the README says where each goes):

  maciifx  only the IIfx ROM itself, since the video card can be left out.
           This is the machine to use when no other ROMs are at hand, with
           three things to know about it:
           * It has no screen then.
           * Kernel messages come out of its serial port, but a shell there
             does not get going: its output arrives a character or two at a
             time and then stops. That is what a serial driver waiting for
             interrupts that never come looks like, and MAME's source has
             its IIfx serial controller raise none in the mode Linux needs
             it in; this was not looked into further. The test therefore
             goes by a line that the start-up script writes to the kernel
             log.
           * Left to look for SCSI disks, the kernel finds the boot disk
             and then gets no further (it was given several minutes,
             twice). Why was not found out; it may be MAME's emulation of
             the IIfx's SCSI chip, Linux's driver for it, or something this
             loader leaves behind. Since the system runs from memory once
             it is loaded, the test tells the kernel not to look
             (scsi_mod.scan=none), and so says nothing about SCSI disks
             under Linux on this machine.
  macse30  the SE/30: besides the ROM, MAME needs the SE/30's video ROM and
           the ADB controller's ROM. With those, the shell is exercised too.

MAME itself is not quite dependable here. With its null modem on the IIfx's
serial port, MAME 0.287 dies of a segmentation fault about one start in
eight (and every time under a debugger), in the first seconds of the
emulation, before the Mac has touched the boot disk; with nothing on the
port it does not. The test starts MAME again when that happens, and says so.

Settings come from the environment:

  MACHINE       MAME machine (default maciifx)
  MEDIA         scsi (default) or floppy
  MEM           RAM (default 8M)
  BOOT_TIMEOUT  seconds of real time to wait for userland (default 900)
  MAME_ARGS     more MAME arguments, e.g. '-pds030 ethermac30'

Exit status is 0 only if every check passed.
"""

import os
import pathlib
import re
import shlex
import subprocess
import sys
import time

import emulators

PROJ = emulators.PROJ
NAME = "mame-test"
USERLAND_UP = b"init: userland up: "

# Arguments each machine needs to start with the ROMs that are to be had.
MACHINE_ARGS = {
    "maciifx": ["-nb9", ""],  # no video card: its ROM is a separate file
    "maciix": ["-nb9", ""],
    "maciicx": ["-nb9", ""],
    "macse30": [],
}
# The slot the machine's hard disk is in, to empty it for a floppy boot.
HARD_DISK_SLOT = {"maciifx": "scsidma:scsi:6"}
# More for the kernel's command line; see the top of this file for why.
MACHINE_CMDLINE = {"maciifx": "scsi_mod.scan=none"}

# How often to start MAME before giving up, should it crash at the start.
MAME_STARTS = 3

# Seconds to wait for a shell on the serial port once userland is up. Short
# where none has ever come.
SHELL_WAIT = {"maciifx": 20}
SHELL_WAIT_DEFAULT = 120

TC_ENABLE = 0x80000000  # 68030 TC register: translation is on
TT_ENABLE = 0x00008000  # ...and the same for TT0 and TT1


def media_args(machine: str, disk: pathlib.Path) -> list[str]:
  """Returns the MAME arguments that put the image in a drive.

  MAME goes by the file's extension, so the image gets a link with one that
  MAME knows.

  Args:
    machine: MAME's name for the machine.
    disk: The image; a name ending in .dsk means a floppy.
  """
  work = PROJ / "build/mame"
  work.mkdir(parents=True, exist_ok=True)
  floppy = disk.suffix == ".dsk"
  link = work / ("boot.img" if floppy else "boot.hd")
  link.unlink(missing_ok=True)
  link.symlink_to(disk.resolve())
  if not floppy:
    return ["-hard", str(link)]
  args = ["-flop1", str(link)]
  if machine in HARD_DISK_SLOT:
    args += [f"-{HARD_DISK_SLOT[machine]}", ""]
  return args


def mmu_registers(state: str) -> dict[str, int]:
  """Returns the MMU registers named in a line of mame_watch.lua's log."""
  return {name: int(value, 16) for name, value in
          re.findall(r"\b(tc|tt0|tt1)=([0-9A-F]{8})", state)}


def check_translation(checks: emulators.Checks, states: list[str]) -> None:
  """Checks that the loader met address translation and turned it off.

  Args:
    checks: Where the result is recorded.
    states: What mame_watch.lua reported, oldest first.
  """
  name = "the ROM had address translation on, and the loader turned it off"
  under_rom = [mmu_registers(s).get("tc", 0)
               for s in states if s.startswith("loader")]
  handover = mmu_registers(
      next((s for s in states if s.startswith("handover")), ""))
  was_on = [tc for tc in under_rom if tc & TC_ENABLE]
  if not handover:
    checks.record(name, False, "the handover to the kernel was not seen")
  elif not was_on:
    checks.record(name, False, "translation was off under the ROM, so this "
                  "machine does not exercise the loader's handling of it")
  else:
    is_off = not (handover["tc"] & TC_ENABLE or handover["tt0"] & TT_ENABLE
                  or handover["tt1"] & TT_ENABLE)
    checks.record(name, is_off, f"TC {was_on[0]:08X} under the ROM, "
                  f"{handover['tc']:08X} at the handover")


def wait_for_userland(mame: emulators.Mame,
                      timeout: float) -> tuple[str, str]:
  """Follows the boot until userland reports in, a failure or the timeout.

  Args:
    mame: The running emulator.
    timeout: Seconds of real time to allow.

  Returns:
    The start-up script's report (empty if it never came), and if it did
    not come, why.
  """
  shown = 0
  deadline = time.time() + timeout
  while time.time() < deadline:
    try:
      mame.console.wait_for(USERLAND_UP, 2)
      report = mame.console.wait_for(b"\n", 10)
      return report.decode(errors="replace").strip(), ""
    except TimeoutError:
      pass
    status = mame.loader_status()
    for seconds, state in status[shown:]:
      print(f"        {seconds:6.1f}s  {state}", flush=True)
    shown = len(status)
    if status and status[-1][1].startswith("failed:"):
      return "", "the boot loader stopped: " + status[-1][1][8:]
    if not mame.running():
      return "", (f"MAME exited by itself, status {mame.exit_status()}; "
                  f"see {mame.output_path}")
  return "", f"no word from userland within {timeout:.0f}s"


def check_boot(checks: emulators.Checks, mame: emulators.Mame, machine: str,
               report: str, why: str, seconds: float) -> None:
  """Records what a run of the machine showed.

  Args:
    checks: Where results are recorded.
    mame: The emulator, still running if the boot got anywhere.
    machine: MAME's name for the machine.
    report: The start-up script's report from the guest, empty if none came.
    why: If none came, the reason.
    seconds: How long the run took, in real time.
  """
  states = [state for _, state in mame.loader_status()]
  checks.record("the ROM loaded the boot loader from the disk",
                any(s.startswith(("loader", "failed:")) for s in states))
  check_translation(checks, states)
  checks.record("the loader started the kernel", "kernel" in states,
                "" if "kernel" in states else why)
  checks.record("the kernel brought up userland", bool(report),
                f"{report}; {seconds:.0f}s of real time" if report else why)
  checks.record("on a 68030, using its MMU",
                "CPU 68030" in report and "MMU 68030" in report)
  if not report:
    return

  # A shell on the serial port needs the serial chip's interrupts.
  try:
    mame.console.wait_for_shell(SHELL_WAIT.get(machine, SHELL_WAIT_DEFAULT))
    out, _ = mame.console.run("uname -rm; cat /proc/cpuinfo", timeout=120)
    checks.record("a shell answers on the serial port", True,
                  " ".join(out.split()))
  except TimeoutError:
    if machine == "maciifx":
      checks.note("no shell on the serial port, as on every run on MAME's "
                  "IIfx (see the top of this file)")
    else:
      checks.record("a shell answers on the serial port", False)


def crashed_at_start(mame: emulators.Mame) -> bool:
  """Returns whether MAME died of a signal before the Mac got anywhere."""
  status = mame.exit_status()
  return (status is not None and status < 0
          and all(state == "rom" for _, state in mame.loader_status()))


def main() -> int:
  machine = os.environ.get("MACHINE", "maciifx")
  media = os.environ.get("MEDIA", "scsi")
  if media not in ("scsi", "floppy"):
    sys.exit("MEDIA must be scsi or floppy")
  timeout = float(os.environ.get("BOOT_TIMEOUT", "900"))

  cmdline = " ".join(
      filter(None, ["console=ttyS0,9600", MACHINE_CMDLINE.get(machine)]))
  env = dict(os.environ, NAME=NAME, FLAGS="", CMDLINE=cmdline)
  subprocess.run([str(PROJ / "scripts/make-disk.sh")], env=env, check=True,
                 stdout=subprocess.DEVNULL)
  disk = PROJ / f"out/{NAME}.{'dsk' if media == 'floppy' else 'hda'}"
  args = (MACHINE_ARGS.get(machine, []) + media_args(machine, disk)
          + shlex.split(os.environ.get("MAME_ARGS", "")))
  ram = os.environ.get("MEM", "8M")
  print(f"{machine}, {ram}, {media} (times are the emulated machine's):")

  checks = emulators.Checks()
  for start in range(1, MAME_STARTS + 1):
    with emulators.Mame(machine, args, ram=ram) as mame:
      log_path = mame.log_path
      started = time.time()
      report, why = wait_for_userland(mame, timeout)
      if crashed_at_start(mame) and start < MAME_STARTS:
        checks.note(f"MAME itself crashed (signal {-mame.exit_status()}) "
                    "before the Mac got to its boot disk; starting it again")
        continue
      check_boot(checks, mame, machine, report, why, time.time() - started)
    break

  log = log_path.read_text(errors="replace").replace("\r", "")
  for pattern in (r"^Apple Macintosh .*", r"^Memory: \S+ available",
                  r"^scsi host\d+: [^,]*", r"^ sd[a-z]: .*",
                  r"^eth\d+: .*|^\S+ slot \S+: .*"):
    for m in re.finditer(pattern, log, re.MULTILINE):
      checks.note(m.group(0))

  print(f"{checks.summary()}; serial log: {log_path}")
  return 0 if checks.all_passed() else 1


if __name__ == "__main__":
  sys.exit(main())
