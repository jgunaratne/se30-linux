#!/usr/bin/env python3
"""Boots System 8 on QEMU's Quadra 800 and tests it end to end.

  test/system8_qemu_test.py

The machine is given out/system8.hda (scripts/make-disk.sh system8) as its
SCSI disk and is started several ways.

  With the kernel loaded by QEMU (build/linux-system8/vmlinux), which needs
  no ROM, on a screen of 256 colors:

  * the first program the kernel runs finds the disk "Macintosh HD" and
    moves the system onto it, out of memory,
  * the window server takes the frame buffer and the Finder draws the
    desktop,
  * the mouse and the keyboard work: QEMU's emulated ADB mouse is moved to
    the disk's icon and double-clicked, and Command-W is pressed on its
    keyboard; so the path from ADB through the kernel to a window is real,
  * the Finder copies a file by way of a process of its own,
  * a program started from the Finder runs: Terminal gets a shell, and what
    is typed into its window is carried out; Paint draws and saves a
    picture; Write sets styled text and saves Rich Text,
  * a program that never stops to listen does not stop the others, which is
    what Copland's "preemptive multitasking" was to be,
  * Shut Down, from the Special menu, powers the machine off.

  From the Quadra 800's ROM (ROM=..., default roms/qemu/quadra800.rom),
  through the boot loader on the disk, with 8 MB of memory, which is what
  an SE/30 would have at the least: that the whole way from switching on
  to the desktop works, and how much memory is left once it has.

  With the other kinds of screen QEMU's Quadra has, millions of colors (four
  bytes for each pixel), 16 grays and 4: that QEMU's own picture of the
  screen has the colors the window server drew.

  With one bit per pixel, as on an SE/30's own screen: that everything on
  the real frame buffer is black or white.

Pictures of the screen are left in build/logs/system8-qemu*.png.

What this does not cover: a 68030, or any hardware that is an SE/30's and
not a Quadra's. Exit status is 0 only if every check passed.
"""

import math
import os
import pathlib
import re
import subprocess
import sys
import time

import emulators
import system8

PROJ = emulators.PROJ
LOGS = emulators.LOGS
DISK = pathlib.Path(os.environ.get("DISK", str(PROJ / "out/system8.hda")))
KERNEL = PROJ / "build/linux-system8/vmlinux"


def disk_args() -> list[str]:
  # snapshot=on: whatever the guest writes, the image file stays as built.
  return ["-nic", "user,model=dp83932",
          "-drive", f"file={DISK},format=raw,if=none,id=hd0,snapshot=on",
          "-device", "scsi-hd,scsi-id=0,drive=hd0"]


def guest_names(qemu: emulators.Qemu, folder: str) -> list[str]:
  """What the Finder shows of a folder on the guest's disk."""
  out, _ = qemu.console.run(f"ls -1 '{folder}'")
  return system8.shown(out.split("\n"), top=folder == "/")


def start(qemu: emulators.Qemu, checks: emulators.Checks,
          how: str) -> system8.QemuSystem8:
  """Waits for the desktop; records how the start went."""
  seconds = qemu.wait_for_shell()
  con = qemu.console
  s8 = system8.QemuSystem8(qemu)
  root, _ = con.run("grep ' / ext2 ' /proc/mounts")
  left, _ = con.run("ls /System\\ Folder && ls -d /Volumes")
  checks.record(f"{how}: the system has moved from memory onto the disk "
                "with System 8 on it",
                root.startswith("/dev/sd") and "System" in left.split(),
                f"{root.split()[0] if root else 'no disk'} is /, shell "
                f"after {seconds:.1f}s")
  try:
    s8.wait_until_up(60)
  except TimeoutError:
    log, _ = con.run("cat /var/log/system8.log; dmesg | tail -20")
    print(log, file=sys.stderr)
    raise
  finder = s8.app("Finder")
  checks.record(f"{how}: the window server has the frame buffer and the "
                "Finder the desktop",
                "frame buffer" in s8.screen() and finder is not None and
                finder["path"] == "/System Folder/Finder", s8.screen())
  return s8


def color_run(checks: emulators.Checks) -> None:
  """Kernel loaded by QEMU, 256 colors: the main run."""
  qemu_wav = LOGS / "system8-qemu-audio.wav"
  qemu_wav.unlink(missing_ok=True)
  with emulators.Qemu(disk_args() + ["-g", "640x480x8",
                                     "-audio", f"wav,id=snd0,path={qemu_wav}"],
                      kernel=str(KERNEL),
                      log_path=LOGS / "system8-qemu-serial.log") as qemu:
    con = qemu.console
    s8 = start(qemu, checks, "kernel")

    # The real mouse, to the first disk on the desktop.
    target = s8.desktop_icon(0)
    reached = s8.walk_mouse_to(*target)
    s8.press_mouse(times=2)
    disk = s8.window("Macintosh HD")
    checks.record("the mouse: moved to the disk and double-clicked, it "
                  "opens the disk's window",
                  reached == target and disk is not None,
                  f"pointer at {reached[0]},{reached[1]}")
    s8.press_keys("meta_l-w")
    checks.record("the keyboard: Command-W closes it",
                  s8.window("Macintosh HD") is None)

    # A copy too big for the Finder to make there and then: it goes to a
    # process of its own, which is the Finder itself split in two.
    con.run("head -c 300000 /dev/urandom >/Documents/Big")
    s8.click(*target, times=2)
    disk = s8.window("Macintosh HD")
    s8.click(*s8.icon_in(disk, guest_names(qemu, "/"), "Documents"),
             times=2)
    docs = s8.window("Documents")
    s8.click(*s8.icon_in(docs, guest_names(qemu, "/Documents"), "Big"))
    s8.key("cmd+d")
    same, _ = con.run("cmp /Documents/Big '/Documents/Big copy' && "
                      "echo the same")
    left, _ = con.run("ls -a1 /Documents")
    checks.record("the Finder duplicates a file of 300 KB by way of a "
                  "process that does nothing else",
                  same.strip() == "the same" and ".copy-" not in left,
                  "in Documents: " + ", ".join(
                      n for n in left.split("\n") if n.strip(". ")))
    s8.key("cmd+w")

    # A program of its own: Terminal, by way of the Finder.
    s8.click(*target, times=2)
    disk = s8.window("Macintosh HD")
    s8.click(*s8.icon_in(disk, guest_names(qemu, "/"), "Applications"),
             times=2)
    apps = s8.window("Applications")
    s8.click(*s8.icon_in(apps, guest_names(qemu, "/Applications"),
                         "Terminal"), times=2)
    deadline = time.time() + 20
    while not s8.window("Terminal") and time.time() < deadline:
      time.sleep(0.5)
    s8.sync()
    s8.type("echo typed-in-a-window >/tmp/proof")
    s8.key("return")
    proof, _ = con.run("cat /tmp/proof")
    checks.record("Terminal, started from the Finder, runs what is typed "
                  "into its window", proof.strip() == "typed-in-a-window")

    # A shell that spins for ever in that window; the rest carries on.
    s8.type("while :; do :; done")
    s8.key("return")
    time.sleep(1)
    spinning, _ = con.run(
        'for p in $(pidof sh); do cut -d" " -f3 /proc/$p/stat; done '
        '| grep -c R')
    s8.choose("(programs)", "Finder")
    s8.choose("(system)", "About This Computer")
    about = s8.window("About This Computer")
    checks.record("a program that never pauses does not stop the others",
                  spinning.strip() == "1" and about is not None and
                  about["front"] == "1",
                  f"{spinning.strip()} shell spinning; the Finder answers "
                  "its menus")
    s8.choose("(programs)", "Terminal")
    s8.key("ctrl+c")
    s8.type("echo stopped >/tmp/stopped")
    s8.key("return")
    stopped, _ = con.run("cat /tmp/stopped")
    checks.record("Control-C in the Terminal's window stops it",
                  stopped.strip() == "stopped")

    # Paint, on the 68k build: draw a rectangle, pour a pattern into it,
    # save, and read the file back over the serial port to compare every
    # pixel. Close About This Computer first, which sits over Applications.
    s8.choose("(programs)", "Finder")
    s8.key("cmd+w")
    apps = s8.window("Applications")
    app_names = guest_names(qemu, "/Applications")
    s8.click(*s8.icon_in(apps, app_names, "Paint"), times=2)
    deadline = time.time() + 30
    while not s8.window("untitled") and time.time() < deadline:
      time.sleep(0.5)
    s8.sync()
    if s8.window("untitled"):
      paint = system8.PaintWindow(s8, "untitled")
      paint.tool("rect")
      s8.drag(*paint.at(40, 30), *paint.at(139, 89))
      paint.pattern(5)
      paint.tool("bucket")
      s8.click(*paint.at(90, 60))
      s8.key("cmd+s")
      s8.type("QemuPic")
      s8.key("return")
      got = system8.Painting.from_bytes(s8.read_file("/Documents/QemuPic"))
      want = system8.Painting()
      want.frame(40, 30, 100, 60)
      for y in range(31, 89):
        for x in range(41, 139):
          want.put(x, y, got.pattern_bit(5, x, y))
      diff = want.differences(got)
      checks.record("Paint, started from the Finder, paints and saves a "
                    "picture", not diff,
                    "" if not diff else f"{len(diff)} pixels wrong")
      s8.key("cmd+q")
      deadline = time.time() + 15
      while s8.app("Paint") and time.time() < deadline:
        time.sleep(0.3)
      s8.sync()
    else:
      checks.record("Paint, started from the Finder, paints and saves a "
                    "picture", False, "no window called untitled")

    # Write, on the 68k build: styled text and paragraph formatting saved
    # as Rich Text and read back here.
    s8.click(*s8.icon_in(apps, app_names, "Write"), times=2)
    deadline = time.time() + 30
    while not s8.window("untitled") and time.time() < deadline:
      time.sleep(0.5)
    s8.sync()
    if s8.window("untitled"):
      s8.choose("Font", "System")
      s8.choose("Style", "Double Size")
      s8.choose("Format", "Center")
      s8.write("On 68k\n")
      s8.choose("Font", "Small")
      s8.choose("Style", "Regular Size")
      s8.choose("Format", "Align Left")
      s8.choose("Style", "Bold")
      s8.write("Bold")
      s8.choose("Style", "Bold")
      s8.write(" plain.")
      s8.key("cmd+s")
      s8.type("QemuDoc")
      s8.key("return")
      doc = system8.RichText(s8.read_file("/Documents/QemuDoc"))
      checks.record("Write, started from the Finder, sets styled text and "
                    "saves Rich Text",
                    doc.text == "On 68k\nBold plain." and
                    doc.looks_of("On 68k") ==
                    {system8.Look("System", 24.0, frozenset())} and
                    doc.looks_of("Bold") ==
                    {system8.Look("Small", 9.0, frozenset({"bold"}))} and
                    [p["align"] for p in doc.paragraphs] == ["center", "left"],
                    repr(doc.text))
      s8.key("cmd+q")
      deadline = time.time() + 15
      while s8.app("Write") and time.time() < deadline:
        time.sleep(0.3)
      s8.sync()
    else:
      checks.record("Write, started from the Finder, sets styled text and "
                    "saves Rich Text", False, "no window called untitled")

    # Sheets, on the 68k build: numbers, formula and Currency format saved as
    # SYLK and read back here.
    s8.click(*s8.icon_in(apps, app_names, "Sheets"), times=2)
    deadline = time.time() + 30
    while not s8.window("untitled") and time.time() < deadline:
      time.sleep(0.5)
    s8.sync()
    if s8.window("untitled"):
      s8.write("12")
      s8.key("return")
      s8.write("30")
      s8.key("return")
      s8.write("=SUM(A1:A2)")
      s8.key("return")
      s8.key("up")
      s8.choose("Format", "Currency")
      s8.key("cmd+s")
      s8.type("QemuSheet")
      s8.key("return")
      sh = system8.Sylk(s8.read_file("/Documents/QemuSheet"))
      checks.record("Sheets, started from the Finder, evaluates formulas and "
                    "saves SYLK",
                    sh.cells[(0, 0)]["value"] == "12" and
                    sh.cells[(1, 0)]["value"] == "30" and
                    sh.cells[(2, 0)]["value"] == "42" and
                    sh.cells[(2, 0)]["formula"] == "SUM(R[-2]C:R[-1]C)" and
                    sh.formats[(2, 0)]["fmt"].startswith("$2"),
                    repr(sh.cells))
      s8.key("cmd+q")
      deadline = time.time() + 15
      while s8.app("Sheets") and time.time() < deadline:
        time.sleep(0.3)
      s8.sync()
    else:
      checks.record("Sheets, started from the Finder, evaluates formulas and "
                    "saves SYLK", False, "no window called untitled")

    # Classic 68k Mac OS compatibility + Classic control panel toggle on m68k.
    classic_check, _ = con.run("test -f '/Applications/Classic Applications/Mac Info 68k' && echo yes")
    if classic_check.strip() == "yes":
      con.run("s8ctl classic on 1024 0x0755")
      s8.choose("(programs)", "Finder")
      apps = s8.window("Applications")
      s8.click(*s8.icon_in(apps, guest_names(qemu, "/Applications"),
                           "Classic Applications"), times=2)
      cwin = s8.window("Classic Applications")
      s8.click(*s8.icon_in(cwin,
                           guest_names(qemu, "/Applications/Classic Applications"),
                           "Mac Info 68k"), times=2)
      deadline = time.time() + 25
      while not s8.window("Mac Info 68k") and time.time() < deadline:
        time.sleep(0.5)
      s8.sync()
      mapp = s8.app("Mac Info 68k")
      checks.record("Classic 68000 MacBinary app runs on m68k QEMU Quadra 800",
                    s8.window("Mac Info 68k") is not None and mapp is not None and
                    mapp.get("classic") == "1")
      s8.choose("(system)", "Classic")
      deadline = time.time() + 15
      while not s8.window("Classic") and time.time() < deadline:
        time.sleep(0.5)
      s8.sync()
      cp = s8.window("Classic")
      cpat = system8.pair(cp["at"])
      # Toggle Enable checkbox OFF -> running 68000 app quits immediately.
      s8.click(cpat[0] + 30, cpat[1] + 63)
      deadline = time.time() + 15
      while s8.app("Mac Info 68k") is not None and time.time() < deadline:
        time.sleep(0.5)
      st = system8.fields(s8.ctl("classic"))
      checks.record("Classic control panel turns compatibility OFF and quits 68k app on m68k",
                    st.get("enabled") == "0" and s8.app("Mac Info 68k") is None,
                    str(st))
      s8.click(cpat[0] + 30, cpat[1] + 63)
      s8.key("cmd+q")

    # Sound control panel & real Apple Sound Chip (EASC) audio output on m68k.
    s8.choose("(system)", "Sound")
    deadline = time.time() + 15
    while not s8.window("Sound") and time.time() < deadline:
      time.sleep(0.5)
    s8.sync()
    snd_win = s8.window("Sound")
    if snd_win:
      sx, sy = system8.pair(snd_win["at"])
      # Select Marimba (row 3) and set volume to 7 -> triggers real ASC FIFO.
      s8.click(sx + 190, sy + 94 + 3 * 17 + 8)
      s8.click(sx + 53, sy + 104)
      s8.sync()
      time.sleep(0.8)
      snd_st = system8.fields(s8.ctl("sound"))
      s8.key("cmd+q")
      deadline = time.time() + 10
      while s8.app("Sound") and time.time() < deadline:
        time.sleep(0.3)
      s8.sync()
    else:
      snd_st = {}

    colors = s8.census()
    seen = s8.picture(LOGS / "system8-qemu.png")
    checks.record("the screen is in color, in the Platinum gray, and QEMU's "
                  "picture of it has the colors that were drawn",
                  colors["colors"] > 8 and "dddddd" in colors and
                  system8.same_colors(colors, seen),
                  f"{colors['colors']} colors; picture in "
                  f"{LOGS}/system8-qemu.png")
    memory, _ = con.run("grep -E 'MemTotal|MemAvailable' /proc/meminfo")
    checks.note(" ".join(memory.split()) + ", with the Finder and Terminal "
                "running")

    # Shut Down. The kernel's last words come out of the serial port.
    s8.choose("(programs)", "Finder")
    try:
      s8.choose("Special", "Shut Down")
    except (RuntimeError, TimeoutError):
      pass    # it was on its way down when asked whether it had caught up
    shut_out = b""
    try:
      shut_out = con.wait_for(b"Power down", 30)
      down = True
    except TimeoutError:
      down = False
    ro_clean = b"all disks unmounted, root is read-only" in shut_out
    safe_msg = b"It's now safe to turn off this Macintosh." in shut_out
    checks.record("Special > Shut Down remounts disks read-only, shows safe "
                  "power-off screen, and powers the machine off",
                  down and ro_clean and safe_msg,
                  f"power_down={down} ro_clean={ro_clean} safe_msg={safe_msg}")
    try:
      qemu.monitor.command("quit")
      qemu._proc.wait(5)
    except (OSError, subprocess.TimeoutExpired):
      pass

  # Parse QEMU's recorded WAV (patching chunk sizes if QEMU exited via signal).
  audio_frames = 0
  audio_peak = 0
  audio_nonzero = 0
  if qemu_wav.exists() and qemu_wav.stat().st_size > 44:
    import struct
    raw_file = qemu_wav.read_bytes()
    if raw_file[:4] == b"RIFF" and raw_file[8:12] == b"WAVE":
      channels, rate = struct.unpack_from("<HI", raw_file, 22)
      bits = struct.unpack_from("<H", raw_file, 34)[0]
      sw = bits // 8
      pcm = raw_file[44:]
      if sw in (1, 2) and channels > 0 and pcm:
        audio_frames = len(pcm) // (sw * channels)
        if sw == 1:
          vals = [abs(b - 128) for b in pcm]
        else:
          ns = len(pcm) // 2
          vals = [abs(v) for v in struct.unpack(f"<{ns}h", pcm[:ns * 2])]
        audio_peak = max(vals)
        thresh = 8 if sw == 1 else 256
        audio_nonzero = sum(1 for v in vals if v >= thresh)
  checks.record("Sound control panel drives QEMU's Apple Sound Chip (EASC) audio",
                snd_win is not None and
                snd_st.get("alert") == "Marimba" and
                snd_st.get("volume") == "7" and
                "asc" in snd_st.get("backend", "") and
                audio_frames > 4000 and audio_nonzero > 2000 and
                audio_peak > 1000,
                f"backend={snd_st.get('backend')} frames={audio_frames} "
                f"nonzero={audio_nonzero} peak={audio_peak}")


def rom_run(checks: emulators.Checks, rom: str) -> None:
  """From the ROM, through the boot loader, with an SE/30's 8 MB."""
  rom_wav = LOGS / "system8-qemu-rom-audio.wav"
  rom_wav.unlink(missing_ok=True)
  with emulators.Qemu(disk_args() + ["-audio", f"wav,id=snd0,path={rom_wav}"],
                      rom=rom, mem="8M",
                      log_path=LOGS / "system8-qemu-rom-serial.log") as qemu:
    con = qemu.console
    s8 = start(qemu, checks, "ROM, 8 MB")
    mounts, _ = con.run("grep -c ' hfs ' /proc/mounts")
    checks.record("a Macintosh (HFS) disk is mounted beside it",
                  mounts.strip() == "1")
    fbcon_log, _ = con.run("dmesg | grep -i 'fbcon:'")
    checks.record("the Welcome to Macintosh boot screen stays up without "
                  "console text taking over",
                  "Deferring console take-over" in fbcon_log and
                  "Taking over console" not in fbcon_log,
                  " / ".join(fbcon_log.splitlines()))
    # Verify EASC playback survives Quadra 800 ROM boot (ROM startup chime
    # leaves EASC extended mode + IRQ enabled unless reset by sound.c).
    con.run("s8ctl sound play Boing")
    time.sleep(0.5)
    con.run("s8ctl sound play Marimba")
    time.sleep(0.6)
    rom_snd = system8.fields(s8.ctl("sound"))
    rom_dmesg, _ = con.run("dmesg | grep -c 'unexpected interrupt' || true")
    s8.click(*s8.desktop_icon(0), times=2)
    disk = s8.window("Macintosh HD")
    s8.click(*s8.icon_in(disk, guest_names(qemu, "/"), "Read Me"),
             times=2)
    deadline = time.time() + 20
    while not s8.window("Read Me") and time.time() < deadline:
      time.sleep(0.5)
    s8.sync()
    memory, _ = con.run("grep -E 'MemTotal|MemAvailable' /proc/meminfo")
    m = re.search(r"MemAvailable:\s+(\d+)", memory)
    available = int(m.group(1)) if m else 0
    qemu.monitor.screenshot(LOGS / "system8-qemu-rom.png")
    checks.record("with 8 MB there is room for the Finder and SimpleText, "
                  "and to spare",
                  s8.window("Read Me") is not None and available > 1024,
                  f"{available} kB available; picture in "
                  f"{LOGS}/system8-qemu-rom.png")
    try:
      qemu.monitor.command("quit")
      qemu._proc.wait(5)
    except (OSError, subprocess.TimeoutExpired):
      pass
  rom_frames = 0
  if rom_wav.exists() and rom_wav.stat().st_size > 44:
    rom_frames = (rom_wav.stat().st_size - 44) // 4
  checks.record("ROM boot: EASC sound plays without IRQ 116 hang",
                rom_snd.get("plays") == "2" and rom_dmesg.strip() == "0" and
                rom_frames > 4000,
                f"plays={rom_snd.get('plays')} irq_err={rom_dmesg.strip()} "
                f"frames={rom_frames}")


def depth_run(checks: emulators.Checks, depth: int, what: str) -> None:
  """A screen with another number of bits for each pixel.

  What the window server has in memory is turned into what the frame buffer
  holds, differently for each depth. QEMU's picture of the screen shows
  whether that came out as it was drawn.
  """
  with emulators.Qemu(disk_args() + ["-g", f"640x480x{depth}"],
                      kernel=str(KERNEL),
                      log_path=LOGS / f"system8-qemu-{depth}-serial.log"
                      ) as qemu:
    qemu.wait_for_shell()
    s8 = system8.QemuSystem8(qemu)
    s8.wait_until_up(60)
    s8.click(*s8.desktop_icon(0), times=2)
    colors = s8.census()
    png = LOGS / f"system8-qemu-{depth}.png"
    seen = s8.picture(png)
    checks.record(f"{what}: QEMU's picture of the screen has the colors that "
                  "were drawn",
                  s8.window("Macintosh HD") is not None and
                  colors["colors"] > 2 and system8.same_colors(colors, seen),
                  f"{s8.screen()}; {colors['colors']} colors; picture in "
                  f"{png}")


def mono_run(checks: emulators.Checks) -> None:
  """One bit per pixel on the real frame buffer."""
  with emulators.Qemu(disk_args() + ["-g", "640x480x1"], kernel=str(KERNEL),
                      log_path=LOGS / "system8-qemu-mono-serial.log") as qemu:
    s8 = start(qemu, checks, "1 bit per pixel")
    s8.click(*s8.desktop_icon(0), times=2)
    s8.type("S")                 # selects the System Folder
    s8.choose("File", "Get Info")
    colors = s8.census()
    black = colors.get("000000", 0) * 100 // (640 * 480)
    # QEMU's own picture of this screen is no use here: without a ROM
    # nothing has told its video card which of two colors is black.
    checks.record("on a 1-bit frame buffer everything is black or white",
                  "1 bit per pixel" in s8.screen() and
                  colors["colors"] == 2 and 20 < black < 70,
                  f"{black}% black")


def main() -> int:
  for path in (DISK, KERNEL):
    if not path.exists():
      sys.exit(f"no file at {path} (see scripts/build-system8.sh)")
  rom = os.environ.get("ROM", str(PROJ / "roms/qemu/quadra800.rom"))
  checks = emulators.Checks()
  runs = [("kernel loaded by QEMU, 256 colors:", lambda: color_run(checks))]
  if os.path.exists(rom):
    runs.append(("from the ROM, with 8 MB:", lambda: rom_run(checks, rom)))
  else:
    print(f"(no ROM at {rom}: not starting from one)")
  for depth, what in ((24, "millions of colors"), (4, "16 grays"),
                      (2, "4 grays")):
    runs.append((f"{what}:",
                 lambda depth=depth, what=what: depth_run(checks, depth, what)))
  runs.append(("one bit per pixel:", lambda: mono_run(checks)))
  for title, run in runs:
    print(title)
    try:
      run()
    except (TimeoutError, RuntimeError, LookupError, OSError,
            StopIteration) as e:
      checks.record("run went to its end", False, str(e).splitlines()[0])
      print(str(e), file=sys.stderr)
  print(f"{checks.summary()}; pictures: {LOGS}/system8-qemu*.png")
  return 0 if checks.all_passed() else 1


if __name__ == "__main__":
  sys.exit(main())
