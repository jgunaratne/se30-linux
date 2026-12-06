#!/usr/bin/env python3
"""Boots the kernel on QEMU's Quadra 800 and runs shell commands in it.

  test/qemu_shell.py 'uname -a' 'cat /proc/cpuinfo'

Each argument is one command line; its output and exit status are printed.
With no arguments it only reports how long the boot took. Settings (KERNEL,
MEM, LOG, BOOT_TIMEOUT) come from the environment; see emulators.py.
"""

import sys

import emulators


def main(commands: list[str]) -> int:
  status = 0
  with emulators.Qemu(["-nic", "user,model=dp83932"]) as qemu:
    try:
      seconds = qemu.wait_for_shell()
      print(f"[shell prompt after {seconds:.1f}s]")
      for cmd in commands:
        out, rc = qemu.console.run(cmd, timeout=60)
        print(f"$ {cmd}\n{out}\n[exit {rc}]")
        status = status or rc
    except TimeoutError as e:
      print(e, file=sys.stderr)
      return 1
  return status


if __name__ == "__main__":
  sys.exit(main(sys.argv[1:]))
