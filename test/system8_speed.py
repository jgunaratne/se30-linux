#!/usr/bin/env python3
"""How long System 8 takes over things at something like an SE/30's pace.

  test/system8_speed.py [SHIFT]

QEMU runs its 68040 as fast as this machine can, which says nothing about a
16 MHz 68030. Asked to (-icount shift=SHIFT), it will instead have the
emulated clock advance 2^SHIFT ns for every instruction: SHIFT 9, the
default, is 1.95 million instructions a second, and 8 is 3.9 million. An
SE/30 is somewhere between the two. This is a rough measure and not a
model of one: every instruction counts alike, memory is as fast as the
processor, and the disk answers at once.

The machine is the Quadra 800 with 8 MB, started from out/system8.hda with
the kernel loaded by QEMU. Its own screen is 640 by 480, so the measuring
is done on a second window server, one that draws into memory laid out as
an SE/30's screen, 512 by 342 in black and white: the amount of drawing is
then an SE/30's. Times are the window server's own ("s8ctl time ..."):
from the click or the key until every program has caught up and nothing on
the screen is moving. Finding that out is itself work, three times round
every program: the first line says how much, and the others have it in
them. Opening and closing a window also include the rectangles that fly
out and in, which take a fifth of a second by themselves.

This is not a test: nothing passes or fails. docs/system8.md has what it
printed when it was last run.
"""

import re
import sys
import time

import emulators
import system8

PROJ = emulators.PROJ
LOGS = emulators.LOGS
DISK = PROJ / "out/system8.hda"
KERNEL = PROJ / "build/linux-system8/vmlinux"
SOCKET = "/tmp/.system8-speed"
SCREEN = (512, 342)


def main(argv: list[str]) -> int:
  shift = int(argv[0]) if argv else 9
  for path in (DISK, KERNEL):
    if not path.exists():
      sys.exit(f"no file at {path} (see scripts/build-system8.sh)")
  mips = 1000 / (1 << shift)
  print(f"System 8 at {mips:.2f} million instructions a second "
        f"(QEMU's -icount shift={shift}),\non a screen of "
        f"{SCREEN[0]} by {SCREEN[1]} in black and white:")
  args = ["-nic", "user,model=dp83932",
          "-drive", f"file={DISK},format=raw,if=none,id=hd0,snapshot=on",
          "-device", "scsi-hd,scsi-id=0,drive=hd0",
          "-g", "640x480x1", "-icount", f"shift={shift}"]
  rows = []

  def note(what: str, ms: float) -> None:
    rows.append((what, ms))
    print(f"  {what:<44}{ms / 1000:6.2f} s")
    sys.stdout.flush()

  with emulators.Qemu(args, kernel=str(KERNEL), mem="8M",
                      log_path=LOGS / "system8-speed-serial.log") as qemu:
    qemu.wait_for_shell(600)
    con = qemu.console
    # The session on the Mac's own screen says when its desktop was up.
    up = None
    for _ in range(240):
      log, _ = con.run("cat /var/log/system8.log")
      up = re.search(r"desktop is up, ([\d.]+) s", log)
      if up:
        break
      time.sleep(1)
    if not up:
      sys.exit("the desktop did not come up:\n" + log)
    note("from the kernel starting to the desktop", float(up.group(1)) * 1000)

    # The second window server, and from here on s8ctl talks to it.
    con.run(f"export S8_SOCKET={SOCKET}")
    con.run(f"(\"/System Folder/System\" -fb mem:{SCREEN[0]}x{SCREEN[1]}x1 "
            ">/tmp/speed.log 2>&1 &)")
    s8 = system8.QemuSystem8(qemu)
    s8.wait_until_up(240)

    def names(folder: str) -> list[str]:
      out, _ = con.run(f"ls -1 '{folder}'")
      return system8.shown(out.split("\n"), top=folder == "/")

    disk_icon = s8.desktop_icon(0)
    note("nothing at all (what the asking costs)", s8.timed("sync"))
    note("open the disk's window", s8.timed(f"click {disk_icon[0]} "
                                            f"{disk_icon[1]} 2"))
    disk = s8.window("Macintosh HD")
    icon = s8.icon_in(disk, names("/"), "Applications")
    note("select an icon in it", s8.timed(f"click {icon[0]} {icon[1]}"))
    menu = next(m for m in s8._menu_lines()
                if m["what"] == "menu" and m["title"] == "File")
    at = system8.pair(menu["at"])
    note("open the File menu", s8.timed(f"click {at[0] + 8} {at[1] + 10}"))
    note("close it again", s8.timed("key esc"))

    # Moving a window: held by its title bar, and five steps of the hand.
    x, y = s8.title_bar(disk)
    s8.ctl(f"move {x} {y}")
    s8.ctl("down")
    steps = [s8.timed(f"move {x + 12 * n} {y + 8 * n}") for n in range(1, 6)]
    note("move the window: each step of the hand", sum(steps) / len(steps))
    note("let go of it", s8.timed("up"))

    disk = s8.window("Macintosh HD")
    zoom = s8.zoom_box(disk)
    note("zoom it to fill the screen", s8.timed(f"click {zoom[0]} {zoom[1]}"))
    note("close the window", s8.timed("key cmd+w"))

    s8.click(*disk_icon, times=2)
    disk = s8.window("Macintosh HD")
    icon = s8.icon_in(disk, names("/"), "Read Me")
    note("open Read Me, which starts SimpleText",
         s8.timed(f"click {icon[0]} {icon[1]} 2"))
    note("type a character into it", s8.timed("key x"))
    note("a page down", s8.timed("key pagedown"))
    note("another window of SimpleText (New)", s8.timed("key cmd+n"))
    note("bring the Finder to the front",
         s8.timed(f"click {disk_icon[0]} {disk_icon[1]}"))

    # Paint and Write, started from Applications and worked briefly.
    s8.click(*disk_icon, times=2)
    disk = s8.window("Macintosh HD")
    s8.click(*s8.icon_in(disk, names("/"), "Applications"), times=2)
    apps = s8.window("Applications")
    app_names = names("/Applications")
    icon = s8.icon_in(apps, app_names, "Paint")
    note("start Paint", s8.timed(f"click {icon[0]} {icon[1]} 2"))
    paint = system8.PaintWindow(s8, "untitled")
    paint.tool("rect")
    p0, p1 = paint.at(30, 20), paint.at(130, 80)
    note("Paint: draw a rectangle",
         s8.timed(f"drag {p0[0]} {p0[1]} {p1[0]} {p1[1]}"))
    paint.pattern(5)
    paint.tool("bucket")
    mid = paint.at(80, 50)
    note("Paint: pour a pattern into it", s8.timed(f"click {mid[0]} {mid[1]}"))
    s8.key("cmd+s")
    s8.type("SpeedPic")
    s8.key("return")
    s8.key("cmd+q")
    while s8.app("Paint"):
      time.sleep(0.5)
    s8.sync()

    apps = s8.window("Applications")
    icon = s8.icon_in(apps, app_names, "Write")
    note("start Write", s8.timed(f"click {icon[0]} {icon[1]} 2"))
    s8.write("A paragraph of words to set out in lines, so that a key "
             "has a line or two to lay out again beside itself.")
    note("Write: type a character", s8.timed("key x"))
    for _ in range(6):
      s8.key("shift+left")
    note("Write: make a word bold", s8.timed("key cmd+b"))
    s8.key("cmd+s")
    s8.type("SpeedDoc")
    s8.key("return")
    s8.key("cmd+q")
    while s8.app("Write"):
      time.sleep(0.5)
    s8.sync()
    s8.key("cmd+w")                   # Applications

    # Copying comes last: a small file there and then, a folder behind the
    # scenes. What a copy has written goes on reaching the disk for a while
    # after it is over, which would count against whatever came next.
    s8.click(*disk_icon, times=2)
    disk = s8.window("Macintosh HD")
    s8.click(*s8.icon_in(disk, names("/"), "Read Me"))
    note("duplicate Read Me (3 K)", s8.timed("key cmd+d"))
    size, _ = con.run("du -sk /Applications")
    s8.click(*s8.icon_in(disk, names("/"), "Applications"))
    note(f"duplicate the folder Applications ({size.split()[0]} K)",
         s8.timed("key cmd+d"))

    speed = s8.ctl("screen").split("\n")[-1]
    memory, _ = con.run("grep -E 'MemTotal|MemAvailable' /proc/meminfo")
    print(f"the window server reckons its {speed}")
    print("with the Finder and SimpleText running twice over (two window "
          "servers): " + " ".join(memory.split()))
  return 0


if __name__ == "__main__":
  sys.exit(main(sys.argv[1:]))
