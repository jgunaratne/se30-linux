#!/usr/bin/env python3
"""Tests System 8 on this machine, without an emulator.

  test/system8_host_test.py

The window server, the Finder and the other programs are built for this
machine (scripts/build-system8.sh host), with the compiler's checks for
memory and arithmetic mistakes switched on where it has them. The server is
given a frame buffer that is only memory, laid out as a Macintosh's would
be, and worked through its back door (see system8.py): a pointer is moved
and clicked, keys are typed, and what windows and files there are
afterwards is compared with what a user would expect.

It runs twice: on a screen of 640 by 480 with 256 colors, and on an
SE/30's, 512 by 342 in black and white. Pictures of each are left in
build/logs/system8-host-*.png. And once more with a second disk on the
desktop, for what the Finder does between two: that needs a place on this
machine that is on another filesystem than its temporary files, such as
/dev/shm.

This covers everything above the kernel. It does not cover the real frame
buffer, the real mouse and keyboard, or the 68k build: for those see
system8_qemu_test.py. Exit status is 0 only if every check passed.
"""

import os
import pathlib
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import time
from typing import Optional

import emulators
import system8

PROJ = emulators.PROJ
LOGS = emulators.LOGS


# What can go wrong in the middle of a run: the server not answering, a
# menu or a window that should be there and is not.
TROUBLE = (RuntimeError, LookupError, TimeoutError, OSError, TypeError,
           StopIteration, subprocess.SubprocessError)


def build() -> tuple[pathlib.Path, pathlib.Path, bool]:
  """Builds System 8 for this machine.

  Returns:
    Where its programs are, the folder laid out as its disk, and whether the
    compiler's checks are built into them.
  """
  script = str(PROJ / "scripts/build-system8.sh")
  checked = subprocess.run([script, "host"], env=dict(os.environ, SAN="1"),
                           capture_output=True, check=False).returncode == 0
  if not checked:
    plain = {k: v for k, v in os.environ.items() if k != "SAN"}
    subprocess.run([script, "host"], env=plain, check=True,
                   stdout=subprocess.DEVNULL)
  kind = "host-san" if checked else "host"
  return (PROJ / f"build/system8/{kind}/bin",
          PROJ / f"build/system8/volume-{kind}", checked)


def wait_for(what, timeout: float = 10):
  """Calls what() until it returns something true, or time runs out."""
  deadline = time.time() + timeout
  while True:
    result = what()
    if result or time.time() > deadline:
      return result
    time.sleep(0.2)


def finder_checks(s8: system8.HostSystem8, checks: emulators.Checks) -> None:
  """The desktop, windows, menus and files."""
  root = s8.root
  docs = root / "Documents"
  (docs / "Notes").write_text("notes\n")
  (docs / "Letters").mkdir()
  (docs / "Letters/To Copland").write_text("You finally shipped.\n")
  (docs / "Big").write_bytes(bytes(range(256)) * 2560)    # 640 KB

  s8.wait_until_up()
  finder = s8.app("Finder")
  titles = s8.menu_titles()
  checks.record("the Finder starts and puts its menus in the bar",
                finder is not None and
                titles[1:6] == ["File", "Edit", "View", "Special", "Help"],
                " ".join(titles))

  s8.click(*s8.desktop_icon(0), times=2)
  disk = s8.window("Macintosh HD")
  checks.record("double-clicking the disk opens its window",
                disk is not None and disk["front"] == "1")

  # An icon taken for a walk and put down where nothing is: its outline
  # goes with it, across the window and out over the desktop.
  icon = s8.icon_in(disk, system8.shown_names(root), "Read Me")
  s8.ctl(f"move {icon[0]} {icon[1]}")
  s8.ctl("down")
  for dx, dy in ((40, 60), (200, 150), (330, 260), (20, 120)):
    s8.ctl(f"move {icon[0] + dx} {icon[1] + dy}")
  s8.ctl("up")
  s8.sync()
  nothing_left_behind(s8, checks, "with an icon dragged about")

  s8.click(*s8.icon_in(disk, system8.shown_names(root), "Documents"),
           times=2)
  window = s8.window("Documents")
  checks.record("double-clicking a folder opens it in a window of its own",
                window is not None and window["front"] == "1" and
                s8.window("Macintosh HD") is not None)
  if not window:
    return

  # A new folder, from the menu, named by typing.
  s8.choose("File", "New Folder")
  made = (docs / "untitled folder").is_dir()
  s8.type("Projects")
  s8.key("return")
  checks.record("File > New Folder makes a folder, ready to be named",
                made and (docs / "Projects").is_dir() and
                not (docs / "untitled folder").exists())

  # Duplicate (the copy becomes the selection), then throw the copy away.
  s8.type("N")                      # selects "Notes" by its first letter
  s8.key("cmd+d")
  copied = (docs / "Notes copy").read_text() == "notes\n" if (
      docs / "Notes copy").exists() else False
  s8.key("cmd+delete")
  checks.record("Command-D duplicates, Command-Delete moves to the Trash",
                copied and not (docs / "Notes copy").exists() and
                (root / ".Trash/Notes copy").exists() and
                (docs / "Notes").exists())

  # Drag "Notes" onto the folder "Letters".
  names = system8.shown_names(docs)
  s8.drag(*s8.icon_in(window, names, "Notes"),
          *s8.icon_in(window, names, "Letters"))
  checks.record("dragging an icon onto a folder moves the file into it",
                (docs / "Letters/Notes").exists() and
                not (docs / "Notes").exists())

  # Rename: select by typing, Return, type, Return.
  s8.type("P")
  s8.key("return")
  s8.type("Plans")
  s8.key("return")
  checks.record("Return, a new name and Return renames",
                (docs / "Plans").is_dir() and not (docs / "Projects").exists())

  # With Option held, a drag leaves the original where it was.
  names = system8.shown_names(docs)
  s8.ctl("hold opt")
  s8.drag(*s8.icon_in(window, names, "Plans"),
          *s8.icon_in(window, names, "Letters"))
  s8.ctl("hold")
  checks.record("dragging with Option held copies",
                (docs / "Plans").is_dir() and
                (docs / "Letters/Plans").is_dir())

  # Control and a click brings up a menu about what was clicked.
  s8.ctl("hold ctrl")
  s8.click(*s8.icon_in(window, names, "Plans"))
  s8.ctl("hold")
  offered = [e for e in s8._menu_lines() if e["what"] == "item"]
  trash = next((e for e in offered if e["text"] == "Move To Trash"), None)
  if trash:
    x, y = system8.pair(trash["at"])
    s8.click(x + 20, y + 8)
  checks.record("Control-click offers a menu for the icon, and it works",
                trash is not None and not (docs / "Plans").exists() and
                (root / ".Trash/Plans").is_dir(),
                ", ".join(e["text"] for e in offered if e["text"] != "-"))

  s8.key("cmd+up")
  up = s8.window("Macintosh HD")
  # ...and opening the folder again brings its window back to the front.
  s8.click(*s8.icon_in(up, system8.shown_names(root), "Documents"),
           times=2)
  checks.record("Command-Up goes to the folder a window's folder is in",
                up is not None and up["front"] == "1" and
                s8.window("Documents")["front"] == "1")

  s8.choose("View", "as List")
  as_list = s8.items("View")
  s8.choose("View", "as Icons")
  as_icons = s8.items("View")
  checks.record("the View menu switches between icons and a list",
                as_list["as List"]["checked"] == "1" and
                as_list["as Icons"]["checked"] == "0" and
                as_icons["as Icons"]["checked"] == "1")

  # The Trash asks before it is emptied.
  s8.choose("Special", "Empty Trash")
  alert = next((w for w in s8.windows() if w["kind"] == "alert"), None)
  s8.key("return")
  checks.record("Special > Empty Trash asks first, then empties it",
                alert is not None and
                not list((root / ".Trash").iterdir()))

  # The Finder looks at the Trash every two seconds and dims or undims
  # "Empty Trash" to suit; a menu that is open at the time stays open.
  before = s8._open_menu("Special")
  (root / ".Trash/crumb").write_text("x")
  time.sleep(2.6)
  s8.sync()
  after = [e for e in s8._menu_lines() if e["what"] == "item"]
  s8.key("esc")
  (root / ".Trash/crumb").unlink()
  checks.record("a menu stays open while its program changes what is in it",
                bool(before) and before[0]["dim"] == "1" and
                len(after) == len(before) and after[0]["dim"] == "0")

  # Windows: move by the title bar, roll up, zoom.
  window = s8.window("Documents")
  x, y = s8.title_bar(window)
  s8.ctl(f"drag {x} {y} {x + 40} {y + 30}")
  s8.sync()
  moved = s8.window("Documents")
  ax, ay = system8.pair(window["at"])
  checks.record("dragging a title bar moves the window",
                system8.pair(moved["at"]) == (ax + 40, ay + 30),
                f"{window['at']} to {moved['at']}")
  x, y = s8.title_bar(moved)
  s8.click(x, y, times=2)
  rolled = s8.window("Documents")["rolled"]
  s8.click(x, y, times=2)
  checks.record("double-clicking a title bar rolls the window up, and down",
                rolled == "1" and s8.window("Documents")["rolled"] == "0")
  s8.click(*s8.zoom_box(moved))
  zoomed = s8.window("Documents")
  checks.record("the zoom box makes the window as big as the screen allows",
                system8.pair(zoomed["size"], "x")[0] >
                system8.pair(moved["size"], "x")[0], zoomed["size"])
  s8.click(*s8.zoom_box(zoomed))
  copy_checks(s8, checks, docs)
  s8.key("ctrl+w")
  checks.record("Control-W closes the window in front, as Command-W does",
                s8.window("Documents") is None)
  nothing_left_behind(s8, checks, "after all that")


def half_made(folder: pathlib.Path) -> list[str]:
  """What copies have made so far in a folder, under names the Finder hides."""
  return [p.name for p in folder.iterdir() if p.name.startswith(".copy-")]


def copy_checks(s8: system8.HostSystem8, checks: emulators.Checks,
                docs: pathlib.Path) -> None:
  """The Finder copies behind the scenes, and stops when told to.

  What it is given to copy is big enough to go to a process of its own, and
  that process is slowed down (see HostSystem8), so that the copying lasts
  three seconds or so: time in which the Finder is asked for other things.

  Args:
    s8: The system, with the window onto docs in front, showing icons.
    checks: Where the results go.
    docs: The folder, which has the file "Big" in it.
  """
  def alert():
    return next((w for w in s8.windows() if w["kind"] == "alert"), None)

  def duplicate_big():
    """Starts a copy of Big; returns the window that says how far it is."""
    names = system8.shown_names(docs)
    s8.click(*s8.icon_in(s8.window("Documents"), names, "Big"))
    s8.key("cmd+d", wait=False)
    return wait_for(lambda: s8.window("Copy"))

  big = (docs / "Big").read_bytes()
  progress = duplicate_big()
  hidden = half_made(docs)
  # Meanwhile the Finder does what its menus ask of it.
  s8.choose("(system)", "About This Computer", wait=False)
  about = wait_for(lambda: s8.window("About This Computer"))
  meanwhile = (progress is not None and about is not None and
               s8.window("Copy") is not None and len(hidden) == 1 and
               not (docs / "Big copy").exists())
  s8.sync()                         # which waits for the copy as well
  copy = docs / "Big copy"
  checks.record("the Finder copies a big file while it does other things",
                meanwhile and copy.exists() and copy.read_bytes() == big and
                s8.window("Copy") is None and not half_made(docs),
                f"meanwhile: {'a window opened' if about else 'nothing'}, "
                f"the copy {'unfinished' if meanwhile else 'not seen going'}")
  s8.key("cmd+w")                   # About This Computer

  # Shutting down would stop a copy, so the Finder asks; and is told no.
  progress = duplicate_big()
  s8.choose("Special", "Shut Down", wait=False)
  asked = wait_for(alert)
  s8.key("esc", wait=False)
  wait_for(lambda: alert() is None)
  progress = s8.window("Copy")
  checks.record("Shut Down in the middle of a copy asks first",
                asked is not None and alert() is None and
                s8.server.poll() is None and progress is not None)
  # Then the copy is stopped, by the button in its window.
  if progress:
    x, y = system8.pair(progress["at"])
    s8.click(x + 257, y + 40, wait=False)
  s8.sync()
  checks.record("a copy that is stopped leaves nothing behind",
                progress is not None and s8.window("Copy") is None and
                not (docs / "Big copy 2").exists() and
                not half_made(docs) and
                alert() is None and (docs / "Big").read_bytes() == big)


def two_disk_checks(s8: system8.HostSystem8, checks: emulators.Checks,
                    spare: pathlib.Path) -> None:
  """What the Finder does between two disks.

  Within a disk, moving something is a matter of giving it another name.
  Between two it has to be copied. What is dragged to another disk stays
  where it was as well; what is thrown away from another disk goes into the
  Trash, which is on the first, and is removed from where it was once all
  of it is there.

  Args:
    s8: The system, started with a second disk.
    checks: Where the results go.
    spare: The folder that is the second disk, "Spare" on the desktop.
  """
  root = s8.root
  (root / "Documents/Letter").write_text("Dear Copland,\n")
  crate = bytes(range(256)) * 400     # 100 KB
  (spare / "Cargo/Hold").mkdir(parents=True)
  (spare / "Cargo/Manifest").write_text("one crate\n")
  (spare / "Cargo/Hold/Crate").write_bytes(crate)

  s8.wait_until_up()
  s8.click(*s8.desktop_icon(0), times=2)
  disk = s8.window("Macintosh HD")
  s8.drag(*s8.icon_in(disk, system8.shown_names(root), "Documents"),
          *s8.desktop_icon(1))
  there = spare / "Documents/Letter"
  checks.record("a folder dragged onto another disk is copied there, and "
                "stays where it was",
                there.exists() and there.read_text() == "Dear Copland,\n" and
                (root / "Documents/Letter").exists() and
                not half_made(spare))

  s8.click(*s8.desktop_icon(1), times=2)
  window = s8.window("Spare")
  s8.type("C")                      # selects "Cargo"
  s8.key("cmd+delete")
  binned = root / ".Trash/Cargo"
  whole = ((binned / "Hold/Crate").exists() and
           (binned / "Hold/Crate").read_bytes() == crate and
           (binned / "Manifest").read_text() == "one crate\n")
  checks.record("what is thrown away from another disk is copied into the "
                "Trash, and then removed from where it was",
                window is not None and whole and
                not (spare / "Cargo").exists() and
                not half_made(root / ".Trash") and
                s8.window("Move") is None)

  # A disk that cannot be changed: what is on it could be copied into the
  # Trash but not removed afterwards, so the Finder does neither.
  if os.geteuid() == 0:
    return                            # nothing here is closed to root
  os.chmod(spare, 0o555)
  try:
    s8.type("D")                      # selects the copy of "Documents"
    s8.key("cmd+delete")
    refused = next((w for w in s8.windows() if w["kind"] == "alert"), None)
    s8.key("return")
  finally:
    os.chmod(spare, 0o755)
  checks.record("what cannot be removed from another disk is not put in the "
                "Trash at all",
                refused is not None and there.exists() and
                not (root / ".Trash/Documents").exists() and
                not half_made(root / ".Trash"))


def other_filesystem() -> Optional[pathlib.Path]:
  """A folder that is not on the filesystem temporary files are made on."""
  here = os.stat(tempfile.gettempdir()).st_dev
  for place in ("/dev/shm", "/var/tmp", str(PROJ / "build")):
    if (os.path.isdir(place) and os.access(place, os.W_OK) and
        os.stat(place).st_dev != here):
      return pathlib.Path(place)
  return None


def nothing_left_behind(s8: system8.HostSystem8, checks: emulators.Checks,
                        when: str) -> None:
  """The screen is as drawing all of it again leaves it.

  Windows are painted a part at a time, by their programs and by the window
  server, and the outlines of things being dragged are put straight onto
  the screen and taken off again. None of that may leave anything behind,
  or leave anything out: a change of appearance, there and back, has
  everything drawn again, and should change nothing.

  Args:
    s8: The system, with nothing on its screen that moves by itself (a
      caret that blinks would).
    checks: Where the result goes.
    when: How the check is to be named.
  """
  width, height = (int(n) for n in s8.screen().split(",")[0].split("x"))
  # Not the menu bar: its clock moves on.
  at, size = (0, system8.MENUBAR_H), (width, height - system8.MENUBAR_H)
  s8.ctl(f"move 2 {height - 2}")
  before = s8.pixels(at, size)
  s8.ctl("look 1 0 0")
  s8.ctl("look 0 0 0")
  after = s8.pixels(at, size)
  if before != after:
    save_picture(LOGS / "system8-host-as-it-was.png", size, before)
    save_picture(LOGS / "system8-host-drawn-again.png", size, after)
  checks.record(f"{when}, the screen is as drawing all of it again leaves "
                "it", before == after and len(set(before)) > 1,
                "" if before == after else "compare system8-host-as-it-was"
                ".png and system8-host-drawn-again.png")


def save_picture(png: pathlib.Path, size: tuple[int, int],
                 pixels: bytes) -> None:
  """Writes what HostSystem8.pixels() returned as a PNG file."""
  ppm = png.with_suffix(".ppm")
  ppm.write_bytes(b"P6\n%d %d\n255\n" % size + pixels)
  subprocess.run(["convert", str(ppm), str(png)], check=False)
  ppm.unlink(missing_ok=True)


def redraw_checks(s8: system8.HostSystem8, checks: emulators.Checks,
                  title: str) -> None:
  """SimpleText draws again only the lines that a key changes.

  A whole window of text is too much for a slow Macintosh to draw at every
  key, and a whole document too much to fold into lines again. So only the
  paragraph that changed is laid out again, and only the lines that changed
  are drawn. What that leaves in the window has to be what doing all of it
  would: so after each kind of change the window is looked at, made to lay
  everything out and draw it all, and looked at again.

  Args:
    s8: The system, with SimpleText in front.
    checks: Where the result goes.
    title: The title of SimpleText's front window, which is typed into.
  """
  window = s8.window(title)
  at = system8.pair(window["at"])
  size = system8.pair(window["size"], "x")
  screen_h = int(s8.screen().split(",")[0].split("x")[1])
  looked, wrong = [], []

  def look(after: str) -> None:
    looked.append(after)
    # The pointer is in the picture too: out of the way with it.
    s8.ctl(f"move 2 {screen_h - 2}")
    in_parts = s8.pixels(at, size)
    # A change of font has every line folded again and the window drawn
    # whole: so to another one and back. (Soon enough after that for the
    # caret, which a change of font makes show, to be showing still.)
    s8.choose("Font", "Fixed Width")
    s8.choose("Font", "Small")
    s8.ctl(f"move 2 {screen_h - 2}")
    whole = s8.pixels(at, size)
    if in_parts != whole or len(set(whole)) < 3:
      if not wrong:
        save_picture(LOGS / "system8-host-in-parts.png", size, in_parts)
        save_picture(LOGS / "system8-host-whole.png", size, whole)
      wrong.append(after)

  s8.key("return")
  s8.type("A paragraph long enough to be folded into several lines, so "
          "that words have somewhere to go when others are put in before "
          "them, or taken out: up to the line above, down to the one "
          "below, and back again.")
  s8.key("return")
  s8.type("And one more after it, folded as well, so that there are lines "
          "below whatever is changed above: they have to move down for it, "
          "and up again, and be none the worse.")
  look("typing at the end")
  # Into the first of the two, on its first line.
  s8.click(at[0] + 150, at[1] + 25)
  look("a click that puts the caret somewhere else")
  for _ in range(12):
    s8.key("left")
  look("moving the caret")
  s8.type("put in here, ")
  look("typing in the middle")
  for _ in range(5):
    s8.key("delete")
  look("taking characters out")
  s8.key("return")
  s8.type("A line of its own")
  look("starting a line")
  s8.key("up")
  s8.key("end")
  for _ in range(3):
    s8.key("del")
  look("joining two lines")
  for _ in range(7):
    s8.key("shift+left")
  look("selecting")
  s8.type("Z")
  look("typing over what is selected")
  s8.key("shift+up")
  s8.key("shift+left")
  look("selecting across lines")
  s8.key("cmd+a")
  s8.type("x")
  look("typing over everything")
  s8.key("return")
  look("a line end as the last thing there is")
  s8.type("y")
  s8.key("delete")
  s8.key("delete")
  look("taking the last line away again")
  checks.record("SimpleText lays out and draws only what a key changes, "
                "and the window is left as doing all of it would leave it",
                not wrong,
                f"after {len(looked)} kinds of change" if not wrong else
                "not after " + ", ".join(wrong) + ": compare "
                "system8-host-in-parts.png and system8-host-whole.png")


def program_checks(s8: system8.HostSystem8, checks: emulators.Checks) -> None:
  """Other programs beside the Finder."""
  root = s8.root
  disk = s8.window("Macintosh HD")
  s8.click(*s8.icon_in(disk, system8.shown_names(root), "Read Me"), times=2)
  ok = wait_for(lambda: s8.app("SimpleText") and s8.window("Read Me"))
  s8.sync()
  front = s8.app("SimpleText")
  checks.record("a text document opens in SimpleText, which takes the "
                "menu bar",
                bool(ok) and front["front"] == "1" and
                s8.menu_titles()[1:4] == ["File", "Edit", "Font"])
  if not ok:
    return

  # A new document, typed and saved: "Save" asks for a name.
  s8.key("cmd+n")
  s8.type("Typed on System 8.")
  s8.key("cmd+s")
  asking = next((w for w in s8.windows() if w["kind"] == "alert"), None)
  s8.type("My Note")
  s8.key("return")
  note = root / "Documents/My Note"
  checks.record("typing in a new document and saving it writes the file",
                asking is not None and note.exists() and
                note.read_text() == "Typed on System 8.")

  # The clipboard is the server's, so it carries from program to program.
  s8.key("cmd+a")
  s8.key("cmd+c")
  s8.key("cmd+n")
  s8.key("cmd+v")
  s8.key("cmd+v")
  s8.key("cmd+s")
  s8.type("Twice")
  s8.key("return")
  twice = root / "Documents/Twice"
  checks.record("Copy and Paste carry text from one document to another",
                twice.exists() and
                twice.read_text() == "Typed on System 8." * 2)

  # The system's own menu lists what is in "Apple Menu Items".
  s8.choose("(system)", "Calculator")
  ok = wait_for(lambda: s8.window("Calculator"))
  s8.sync()
  s8.type("6*7=")
  s8.key("cmd+c")
  s8.key("cmd+q")
  wait_for(lambda: s8.app("Calculator") is None)
  # Paste the answer into the document that is now in front again.
  s8.sync()
  s8.key("cmd+v")
  s8.key("cmd+s")
  checks.record("Calculator, from the system menu, works out 6 x 7",
                bool(ok) and twice.read_text().endswith("42"))

  redraw_checks(s8, checks, "Twice")
  s8.key("cmd+s")

  # One appearance for everybody, changed while they run.
  before = s8.census()
  s8.ctl("look 1 0 0")
  s8.sync()
  dark = s8.census()
  s8.ctl("look 3 0 0")
  s8.sync()
  plain = s8.census()
  s8.ctl("look 0 0 0")
  s8.sync()
  checks.record("the appearance changes for every program at once",
                "dddddd" in before and dark.get("333333", 0) > 5000 and
                plain["colors"] == 2 and s8.census() == before,
                f"{before['colors']} colors in Platinum, "
                f"{dark['colors']} in Hi-Tech, {plain['colors']} in "
                "Black & White")

  s8.key("cmd+q")
  checks.record("Command-Q quits a program and the Finder is in front again",
                wait_for(lambda: s8.app("SimpleText") is None) and
                s8.app("Finder")["front"] == "1")


def paint_checks(s8: system8.HostSystem8, checks: emulators.Checks) -> None:
  """Paint: its tools at work on a picture, and the picture in its file.

  A picture is made here, opened from the Finder by its icon, and worked on
  with Paint's tools through the mouse. Each time it is saved the file is
  read back and compared, pixel for pixel, with what those tools should
  have left: this side works that out for itself.

  Args:
    s8: The system, with the Finder in front and the disk's window open.
    checks: Where the results go.
  """
  root = s8.root
  docs = root / "Documents"
  want = system8.Painting()
  want.fill(16, 16, 40, 30)                 # a block
  for i in range(60):                       # and a line slanting away
    want.put(100 + i, 20 + i // 2)
  (docs / "Sketch").write_bytes(want.to_bytes())

  def saved() -> system8.Painting:
    s8.key("cmd+s")
    return system8.Painting.from_bytes((docs / "Sketch").read_bytes())

  def wrong(got: system8.Painting) -> str:
    """How what was saved differs from what is wanted, in a few words."""
    pixels = want.differences(got)
    if not pixels:
      return ""
    return f"{len(pixels)} pixels wrong, the first at {pixels[0]}"

  s8.click(*s8.desktop_icon(0), times=2)
  disk = s8.window("Macintosh HD")
  s8.click(*s8.icon_in(disk, system8.shown_names(root), "Documents"),
           times=2)
  s8.click(*s8.icon_in(s8.window("Documents"), system8.shown_names(docs),
                       "Sketch"), times=2)
  opened = wait_for(lambda: s8.app("Paint") and s8.window("Sketch"))
  s8.sync()
  if not opened:
    checks.record("a picture's icon in the Finder opens it in Paint", False,
                  "no window called Sketch")
    return
  paint = system8.PaintWindow(s8, "Sketch")

  # What shows of it is the picture: black for black, white for white.
  s8.ctl("move 2 2")
  size = (200, 80)
  seen = s8.pixels(paint.at(0, 0), size)
  drawn = b"".join(b"\0\0\0" if want.get(x, y) else b"\xff\xff\xff"
                   for y in range(size[1]) for x in range(size[0]))
  checks.record("a picture's icon in the Finder opens it in Paint, which "
                "shows it",
                s8.app("Paint")["front"] == "1" and seen == drawn and
                s8.menu_titles()[1:6] == ["File", "Edit", "Goodies", "Font",
                                          "Style"])

  # A rectangle, and a pattern poured into it.
  paint.tool("rect")
  s8.drag(*paint.at(300, 100), *paint.at(379, 159))
  want.frame(300, 100, 80, 60)
  problems = [wrong(saved())]
  framed = want.copy()
  paint.pattern(5)
  paint.tool("bucket")
  s8.click(*paint.at(340, 130))
  got = saved()
  for y in range(101, 159):
    for x in range(301, 379):
      want.put(x, y, got.pattern_bit(5, x, y))
  problems.append(wrong(got))
  gray = sum(got.pattern_bit(5, x, y) for x in range(8) for y in range(8))
  checks.record("Paint's rectangle and its bucket leave in the file what "
                "they should", not any(problems) and gray == 32,
                "; ".join(p for p in problems if p))

  s8.key("cmd+z")
  undone = saved() == framed
  s8.key("cmd+z")
  checks.record("Undo takes the last thing back, and Undo again does it "
                "again", undone and saved() == want)

  # The block, selected with room round it, moved and put down: the room
  # goes with it.
  paint.tool("marquee")
  s8.drag(*paint.at(10, 10), *paint.at(69, 59))
  s8.drag(*paint.at(30, 30), *paint.at(230, 180))
  s8.click(*paint.at(450, 300))
  want.fill(16, 16, 40, 30, 0)
  want.fill(216, 166, 40, 30)
  problem = wrong(saved())
  checks.record("a part of the picture is selected, moved and put down",
                not problem, problem)

  # The same block, with a loop drawn round it: only the block goes, and
  # what it is put down beside, nearer than the loop was to it, stays.
  paint.tool("lasso")
  loop = [(206, 156), (266, 156), (266, 206), (206, 206), (206, 160)]
  s8.ctl("move %d %d" % paint.at(*loop[0]))
  s8.ctl("fresh")
  s8.ctl("down")
  for point in loop[1:]:
    s8.sync()
    s8.ctl("move %d %d" % paint.at(*point))
  s8.ctl("up")
  s8.sync()
  s8.drag(*paint.at(236, 180), *paint.at(404, 124))
  s8.click(*paint.at(450, 300))
  want.fill(216, 166, 40, 30, 0)
  want.fill(384, 110, 40, 30)
  problem = wrong(saved())
  checks.record("the lasso takes what its loop goes round, and nothing "
                "else", not problem, problem)

  # Text, typed where the mouse was clicked: ink there and nowhere else.
  paint.tool("text")
  s8.click(*paint.at(40, 300))
  s8.type("Hi")
  paint.tool("pencil")
  got = saved()
  ink = want.differences(got)
  checks.record("the text tool sets what is typed on the picture",
                len(ink) > 8 and all(got.get(x, y) and 38 <= x < 70 and
                                     286 <= y < 306 for x, y in ink),
                f"{len(ink)} pixels of it")
  want = got.copy()

  # FatBits: with something selected it is that which is magnified, so
  # where a click of the pencil lands can be worked out. One pixel changes.
  paint.tool("marquee")
  s8.drag(*paint.at(80, 40), *paint.at(119, 79))
  s8.choose("Goodies", "FatBits")
  paint.tool("pencil")
  across, down = paint.canvas()
  fat = system8.PAINT_FAT
  pixel = (100 - across // fat // 2 + 204 // fat,
           60 - down // fat // 2 + 100 // fat)
  s8.click(*paint.at(204, 100))
  s8.choose("Goodies", "FatBits")
  want.put(*pixel, 0 if want.get(*pixel) else 1)
  problem = wrong(saved())
  checks.record("in FatBits a click of the pencil changes the one pixel "
                "under it", not problem, problem or f"the pixel at {pixel}")

  s8.choose("File", "Save As")
  asking = next((w for w in s8.windows() if w["kind"] == "alert"), None)
  s8.type("Doodle")
  s8.key("return")
  doodle = docs / "Doodle"
  checks.record("Save As puts the picture in a file of another name",
                asking is not None and doodle.exists() and
                system8.Painting.from_bytes(doodle.read_bytes()) == want and
                s8.window("Doodle") is not None)

  # The rest of the tools and the Edit menu's changes to a selection, on a
  # blank page so each has a patch of its own.
  s8.key("cmd+n")
  paint.pattern(1)
  paint.line_width(2)                         # 4 pixels
  paint.tool("line")
  s8.drag(*paint.at(20, 20), *paint.at(70, 20))
  paint.line_width(0)                         # back to 1
  paint.pattern(5)
  for name, x0 in (("oval", 100), ("oval_fill", 160), ("rrect", 220),
                   ("rrect_fill", 280), ("rect_fill", 340)):
    paint.tool(name)
    s8.drag(*paint.at(x0, 12), *paint.at(x0 + 48, 52))
  s8.choose("Goodies", "Wide Brush")
  paint.tool("brush")
  s8.drag(*paint.at(20, 80), *paint.at(70, 110))
  paint.tool("spray")
  s8.drag(*paint.at(100, 80), *paint.at(150, 110))
  paint.tool("free")
  s8.drag(*paint.at(170, 80), *paint.at(220, 110))
  paint.tool("free_fill")
  s8.drag(*paint.at(240, 80), *paint.at(290, 110))
  for name, x0 in (("poly", 320), ("poly_fill", 390)):
    paint.tool(name)
    s8.ctl("fresh")
    s8.click(*paint.at(x0, 80))
    s8.ctl("fresh")
    s8.click(*paint.at(x0 + 48, 80))
    s8.ctl("fresh")
    s8.click(*paint.at(x0 + 24, 120), times=2)
  # The eraser clears a stripe through the filled rectangle.
  paint.tool("eraser")
  s8.drag(*paint.at(356, 20), *paint.at(356, 44))
  # A selection copied, pasted, turned over, flipped, turned and filled.
  paint.tool("marquee")
  s8.drag(*paint.at(18, 18), *paint.at(75, 25))
  s8.key("cmd+c")
  s8.key("cmd+v")
  s8.choose("Edit", "Invert")
  s8.choose("Edit", "Flip Horizontal")
  s8.choose("Edit", "Flip Vertical")
  s8.choose("Edit", "Rotate")
  s8.choose("Edit", "Fill")
  s8.choose("Edit", "Clear")
  # The hand moves the page and puts it back.
  paint.tool("hand")
  s8.drag(*paint.at(200, 200), *paint.at(150, 160))
  s8.drag(*paint.at(150, 160), *paint.at(200, 200))
  s8.key("cmd+s")
  s8.type("Tools")
  s8.key("return")
  tools_pic = system8.Painting.from_bytes((docs / "Tools").read_bytes())

  def ink_in(x0: int, y0: int, w: int, h: int) -> int:
    return sum(tools_pic.get(x, y)
               for y in range(y0, y0 + h) for x in range(x0, x0 + w))

  checks.record("the other tools and Edit commands paint and clear as "
                "asked",
                ink_in(20, 20, 54, 4) == 54 * 4 and
                all(ink_in(x0, 12, 50, 42) > 40
                    for x0 in (100, 160, 220, 280, 340)) and
                ink_in(352, 24, 8, 16) == 0 and
                all(ink_in(x0, 74, 60, 50) > 15
                    for x0 in (14, 94, 166, 236, 316, 386)))

  # Interoperability with Netpbm, if this machine has macptopbm/pbmtomacp.
  if shutil.which("macptopbm") and shutil.which("pbmtomacp"):
    pbm = subprocess.run(["macptopbm"], input=doodle.read_bytes(),
                         capture_output=True, check=False)
    head = re.match(rb"P4\s+576\s+720\s", pbm.stdout)
    netpbm_in = system8.Painting()
    netpbm_in.fill(24, 24, 64, 40)
    macp = subprocess.run(
        ["pbmtomacp"],
        input=b"P4\n576 720\n" + b"".join(netpbm_in.rows),
        capture_output=True, check=False)
    other = docs / "From Netpbm"
    other.write_bytes(macp.stdout)
    s8.key("cmd+o")
    s8.write("From Netpbm")
    s8.key("return")
    s8.ctl("move 2 2")
    seen = s8.pixels(paint.at(0, 0), (120, 80))
    drawn = b"".join(b"\0\0\0" if netpbm_in.get(x, y) else b"\xff\xff\xff"
                     for y in range(80) for x in range(120))
    checks.record("Paint's files are read by Netpbm's macptopbm, and "
                  "pbmtomacp's files open in Paint",
                  pbm.returncode == 0 and head is not None and
                  pbm.stdout[head.end():] == b"".join(want.rows) and
                  macp.returncode == 0 and s8.window("From Netpbm") is not None
                  and seen == drawn)

  nothing_left_behind(s8, checks, "with Paint's window on it")
  s8.key("cmd+q")
  wait_for(lambda: s8.app("Paint") is None)
  s8.sync()
  s8.key("cmd+w")                   # the Finder's window onto Documents


# A document as another word processor might have written it: looks given
# by groups, a character by its number in Windows' Latin, and the last
# paragraph indented half an inch on the left and an inch on the right.
WRITE_SAMPLE = (
    "{\\rtf1\\ansi\\deff0\r\n"
    "{\\fonttbl{\\f0\\fswiss Small;}{\\f1\\fswiss System;}"
    "{\\f2\\fmodern Fixed Width;}}\r\n"
    "{\\info{\\title Not part of the text}}\r\n"
    "\\pard\\qc\\f1\\fs48 Title\\par\r\n"
    "\\pard\\ql\\f0\\fs18 Plain, {\\b bold} and {\\i\\ul both} "
    "caf\\'e9\\par\r\n"
    "\\pard\\qr Right\\par\r\n"
    "\\pard\\qj\\li720\\ri1440 Words enough to be spread from one margin to "
    "the other, and then some more of them so that there is a second line "
    "as well.\\par\r\n}")
WRITE_SAMPLE_TEXT = (
    "Title\nPlain, bold and both caf\u00e9\nRight\nWords enough to be spread "
    "from one margin to the other, and then some more of them so that there "
    "is a second line as well.")


def look_of(font: str, size: float, *styles: str) -> set:
  return {system8.Look(font, size, frozenset(styles))}


def write_redraw_checks(s8: system8.HostSystem8, checks: emulators.Checks,
                        title: str) -> None:
  """Write draws again only the lines that a change touches.

  As for SimpleText (redraw_checks), and for the same reason; but here a
  line may be taller or shorter than its neighbors, and a change of looks
  can move everything below it. After each kind of change the window is
  looked at, made to draw all of itself again by a change of appearance
  there and back, and looked at again. (That the lines are where setting
  the whole document out afresh would put them, Write checks for itself
  while this test runs: see S8_SELF_CHECK in system8.py.)

  Args:
    s8: The system, with Write in front and an empty document in it.
    checks: Where the result goes.
    title: The title of Write's window.
  """
  window = s8.window(title)
  write = system8.WriteWindow(s8, title)
  at = system8.pair(window["at"])
  size = system8.pair(window["size"], "x")
  screen_h = int(s8.screen().split(",")[0].split("x")[1])
  looked, wrong = [], []

  def look(after: str) -> None:
    looked.append(after)
    s8.ctl(f"move 2 {screen_h - 2}")
    in_parts = s8.pixels(at, size)
    # Soon enough after that for the caret, which a change of appearance
    # makes show, to be showing still.
    s8.ctl("look 1 0 0")
    s8.ctl("look 0 0 0")
    whole = s8.pixels(at, size)
    if in_parts != whole or len(set(whole)) < 3:
      if not wrong:
        save_picture(LOGS / "system8-host-in-parts.png", size, in_parts)
        save_picture(LOGS / "system8-host-whole.png", size, whole)
      wrong.append(after)

  s8.write("A paragraph long enough to be broken into several lines, so "
           "that words have somewhere to go when others are put in before "
           "them, or taken out: up to the line above, down to the one "
           "below, and back again.\nAnd one more after it, broken as well, "
           "so that there are lines below whatever is changed above: they "
           "have to move down for it, and up again, and be none the worse.")
  look("typing at the end")
  s8.ctl("fresh")
  s8.click(*write.at(150, 5))
  look("a click that puts the caret somewhere else")
  for _ in range(12):
    s8.key("left")
  look("moving the caret")
  s8.write("put in here, ")
  look("typing in the middle")
  for _ in range(5):
    s8.key("delete")
  look("taking characters out")
  for _ in range(6):
    s8.key("shift+right")
  look("selecting")
  s8.choose("Style", "Bold")
  look("making a few words bold")
  s8.choose("Style", "Double Size")
  look("making them twice the size, which makes their line taller")
  s8.key("cmd+z")
  look("taking that back")
  s8.key("cmd+z")
  s8.key("right")
  s8.key("return")
  s8.write("A line of its own")
  look("starting a paragraph")
  s8.choose("Format", "Center")
  look("centering it")
  write.button("double")
  look("spacing its lines twice as far apart")
  write.drag_marker("left", 0, 72)
  look("indenting it")
  s8.key("up")
  s8.key("up")
  s8.key("end")
  for _ in range(3):
    s8.key("del")
  look("joining two lines")
  s8.key("shift+up")
  s8.key("shift+left")
  look("selecting across lines")
  s8.write("Z")
  look("typing over what is selected")
  s8.click(*write.at(200, 30), times=2)
  look("selecting a word with two clicks")
  s8.key("cmd+x")
  look("cutting it")
  s8.key("down")
  s8.key("cmd+v")
  s8.key("cmd+v")
  look("pasting it twice")
  s8.choose("Format", "Justify")
  look("setting a paragraph to both margins")
  s8.key("cmd+a")
  s8.choose("Font", "Fixed Width")
  look("another font for everything")
  s8.write("x")
  look("typing over everything")
  s8.key("return")
  look("a line end as the last thing there is")
  s8.write("y")
  s8.key("delete")
  s8.key("delete")
  look("taking the last line away again")
  checks.record("Write sets out and draws only what a change touches, and "
                "the window is left as drawing all of it would leave it",
                not wrong,
                f"after {len(looked)} kinds of change" if not wrong else
                "not after " + ", ".join(wrong) + ": compare "
                "system8-host-in-parts.png and system8-host-whole.png")


def write_checks(s8: system8.HostSystem8, checks: emulators.Checks) -> None:
  """Write: a document's looks on the screen and in its file.

  A document is made here, opened from the Finder by its icon, and looked
  at; then one is typed, given its looks through the menus and the ruler,
  and saved. Each time the file is read back by this side's own rules
  (system8.RichText) and compared with what should be in it.

  Args:
    s8: The system, with the Finder in front and the disk's window open.
    checks: Where the results go.
  """
  root = s8.root
  docs = root / "Documents"
  column = system8.WRITE_COLUMN
  (docs / "Letter").write_bytes(WRITE_SAMPLE.encode("ascii"))

  def answer(text: str) -> bool:
    """Types an answer into a box that is asking, if one is: says whether."""
    asking = any(w["kind"] == "alert" for w in s8.windows())
    s8.write(text)
    s8.key("return")
    return asking

  def saved(name: str) -> system8.RichText:
    s8.key("cmd+s")
    return system8.RichText((docs / name).read_bytes())

  s8.click(*s8.desktop_icon(0), times=2)
  disk = s8.window("Macintosh HD")
  s8.click(*s8.icon_in(disk, system8.shown_names(root), "Documents"),
           times=2)
  s8.click(*s8.icon_in(s8.window("Documents"), system8.shown_names(docs),
                       "Letter"), times=2)
  opened = wait_for(lambda: s8.app("Write") and s8.window("Letter"))
  s8.sync()
  if not opened:
    checks.record("a document's icon in the Finder opens it in Write", False,
                  "no window called Letter")
    return
  write = system8.WriteWindow(s8, "Letter")

  # The caret to the end, where it is ink on the last line only.
  s8.click(*write.below())
  lines = write.lines()
  title, plain, right, spread = (lines + [(0, 0, 0, 0)] * 4)[:4]
  last = lines[-1] if lines else (0, 0, 0, 0)
  detail = "; ".join(f"rows {t}-{b}, columns {l}-{r}" for t, b, l, r in lines)
  checks.record("a document's icon in the Finder opens it in Write, which "
                "takes the menu bar",
                s8.app("Write")["front"] == "1" and
                s8.menu_titles()[1:7] == ["File", "Edit", "Search", "Format",
                                          "Font", "Style"])
  checks.record("its lines are set as the file says: centered, to the "
                "right, and spread to both margins between its indents",
                len(lines) == 5 and
                # Twice the size of the line after it, and in the middle.
                title[1] - title[0] > 1.5 * (plain[1] - plain[0]) and
                abs(title[2] - (column - 1 - title[3])) <= 2 and
                plain[2] <= 1 and plain[3] < column // 2 and
                right[2] > column // 2 and column - 3 <= right[3] < column and
                36 <= spread[2] <= 37 and
                column - 72 - 3 <= spread[3] < column - 72 and
                36 <= last[2] <= 37 and last[3] < column - 72 - 8, detail)

  # Saved by Write, it says what it said: now in Write's own words.
  kept = saved("Letter")
  checks.record("and saved again, the file has the same text with the same "
                "looks",
                kept.text == WRITE_SAMPLE_TEXT and
                kept.looks_of("Title") == look_of("System", 24) and
                kept.looks_of("Plain, ") == look_of("Small", 9) and
                kept.looks_of("bold") == look_of("Small", 9, "bold") and
                kept.looks_of("both") == look_of("Small", 9, "italic",
                                                 "underline") and
                [p["align"] for p in kept.paragraphs] ==
                ["center", "left", "right", "both"] and
                kept.paragraphs[3] == {"align": "both", "left": 36,
                                       "first": 0, "right": 72,
                                       "spacing": 1},
                f"{kept.text[:40]!r}... {kept.paragraphs}")

  # A new document, typed with looks chosen before the words and after.
  s8.key("cmd+n")
  s8.choose("Style", "Bold")
  s8.write("Bold")
  s8.choose("Style", "Bold")
  s8.write(" plain\nSecond paragraph")
  s8.key("cmd+s")
  asked = answer("Draft")
  for _ in range(9):
    s8.key("shift+left")
  s8.choose("Font", "System")
  s8.choose("Style", "Double Size")
  draft = saved("Draft") if (docs / "Draft").exists() else None
  checks.record("typing takes the looks chosen for it, and the Font and "
                "Style menus change those of what is selected",
                asked and draft is not None and
                draft.text == "Bold plain\nSecond paragraph" and
                draft.looks_of("Bold") == look_of("Small", 9, "bold") and
                draft.looks_of(" plain\nSecond ") == look_of("Small", 9) and
                draft.looks_of("paragraph") == look_of("System", 24),
                repr(draft.text) if draft else "no file called Draft")
  if draft is None:
    return
  write = system8.WriteWindow(s8, "Draft")

  # Two clicks take a word, three a paragraph; what is typed over a word
  # looks as the word did.
  lines = write.lines()
  first, second = (lines + [(0, 0, 0, 0)] * 2)[:2]
  s8.ctl("fresh")
  s8.click(*write.at(first[2] + 8, (first[0] + first[1]) // 2), times=2)
  s8.write("Bald")
  s8.ctl("fresh")
  s8.click(*write.at(second[2] + 30, (second[0] + second[1]) // 2), times=3)
  s8.choose("Format", "Center")
  draft = saved("Draft")
  checks.record("two clicks select a word and three a paragraph",
                draft.text == "Bald plain\nSecond paragraph" and
                draft.looks_of("Bald") == look_of("Small", 9, "bold") and
                [p["align"] for p in draft.paragraphs] == ["left", "center"],
                f"{draft.text!r} {draft.paragraphs}")

  # The ruler: its buttons, and its three markers dragged along the scale.
  write.button("double")
  write.button("right")
  write.drag_marker("left", 0, 72)
  write.drag_marker("first", 72, 108)
  write.drag_marker("right", column, column - 72)
  draft = saved("Draft")
  ruled = draft.paragraphs[1]
  inked = write.lines()[-1]
  s8.key("cmd+z")
  undone = saved("Draft").paragraphs[1]
  s8.key("cmd+z")
  redone = saved("Draft").paragraphs[1]
  checks.record("the ruler's buttons and markers set the paragraphs "
                "selected, and where their lines are drawn",
                ruled == {"align": "right", "left": 72, "first": 36,
                          "right": 72, "spacing": 2} and
                draft.paragraphs[0]["left"] == 0 and
                column - 72 - 3 <= inked[3] < column - 72 and inked[2] > 108,
                f"{ruled}; ink in columns {inked[2]}-{inked[3]}")
  checks.record("Undo takes the last change back, and Undo again makes it "
                "again", undone == dict(ruled, right=0) and redone == ruled,
                f"{undone}")

  # What is copied keeps its looks where it is pasted.
  lines = write.lines()
  s8.ctl("fresh")
  s8.click(*write.at(lines[0][2] + 8, (lines[0][0] + lines[0][1]) // 2),
           times=2)
  s8.key("cmd+c")
  s8.ctl("fresh")
  s8.click(*write.below())
  s8.key("cmd+v")
  draft = saved("Draft")
  checks.record("what is copied keeps its looks where it is pasted",
                draft.text == "Bald plain\nSecond paragraphBald" and
                set(draft.looks[-4:]) == look_of("Small", 9, "bold") and
                draft.looks_of("paragraph") == look_of("System", 24),
                repr(draft.text))

  # Search: every "Bald" to "Bold"; then one word found and typed over.
  s8.choose("Search", "Change All")
  asked = answer("Bald")
  answer("Bold")
  told = any(w["kind"] == "alert" for w in s8.windows())
  s8.key("return")
  s8.choose("Search", "Find")
  answer("PLAIN")
  s8.write("simple")
  draft = saved("Draft")
  checks.record("Change All changes every one, and Find selects the next, "
                "capitals or not",
                asked and told and
                draft.text == "Bold simple\nSecond paragraphBold" and
                draft.looks_of("Bold") == look_of("Small", 9, "bold"),
                repr(draft.text))

  s8.choose("File", "Save As Text")
  answer("Words")
  words = docs / "Words"
  checks.record("Save As Text writes the words alone",
                words.exists() and
                words.read_text() == "Bold simple\nSecond paragraphBold" and
                s8.window("Draft") is not None)

  # A text file is opened as a new document of its name, and is not
  # written over without asking: Save wants a name, and a file of that
  # name is replaced only on being told to.
  note = docs / "Plain Note"
  note.write_bytes(b"Only text.\r\nTwo lines of it.")
  s8.key("cmd+o")
  answer("Plain Note")           # after the folder, which is filled in
  window = s8.window("Plain Note")
  s8.key("cmd+s")
  asked = any(w["kind"] == "alert" for w in s8.windows())
  s8.key("return")               # the name it has: there is such a file
  warned = any(w["kind"] == "alert" for w in s8.windows())
  s8.key("esc")
  untouched = note.read_bytes() == b"Only text.\r\nTwo lines of it."
  s8.key("cmd+s")
  answer("Rich Note")
  rich = docs / "Rich Note"
  checks.record("a text file opens as a new document, and saving that "
                "does not write over the file unasked",
                window is not None and asked and warned and untouched and
                rich.exists() and
                system8.RichText(rich.read_bytes()).text ==
                "Only text.\nTwo lines of it." and
                s8.window("Rich Note") is not None)

  # Changes not yet saved: quitting asks, and can be thought better of.
  s8.write("More. ")
  s8.key("cmd+q")
  asked = any(w["kind"] == "alert" for w in s8.windows())
  s8.key("esc")
  checks.record("quitting with changes not saved asks first, and Cancel "
                "leaves it running",
                asked and s8.app("Write") is not None and
                s8.window("Rich Note") is not None)
  s8.key("cmd+s")

  s8.key("cmd+n")
  write_redraw_checks(s8, checks, "untitled")
  s8.key("cmd+s")
  answer("Scratch")
  s8.key("cmd+q")
  checks.record("Command-Q quits Write once everything is saved",
                bool(wait_for(lambda: s8.app("Write") is None)))
  s8.sync()
  s8.key("cmd+w")                   # the Finder's window onto Documents


SHEETS_SAMPLE = (
    "ID;PSheets;N;E\n"
    "B;Y4;X3\n"
    "F;W1 1 15\n"
    "F;Y1;X1;FG2L;SD\n"
    "C;Y1;X1;K\"Item\"\n"
    "F;Y1;X2;FG2R;SD\n"
    "C;Y1;X2;K\"Qty\"\n"
    "F;Y1;X3;FG2R;SD\n"
    "C;Y1;X3;K\"Cost\"\n"
    "C;Y2;X1;K\"Apples\"\n"
    "C;Y2;X2;K4\n"
    "F;Y2;X3;F$2D\n"
    "C;Y2;X3;K6;ERC[-1]*1.5\n"
    "C;Y3;X1;K\"Pears\"\n"
    "C;Y3;X2;K10\n"
    "F;Y3;X3;F$2D\n"
    "C;Y3;X3;K20;ERC[-1]*2\n"
    "F;Y4;X1;FG2L;SD\n"
    "C;Y4;X1;K\"Total\"\n"
    "F;Y4;X3;F$2D;SD\n"
    "C;Y4;X3;K26;ESUM(R[-2]C:R[-1]C)\n"
    "E\n"
)


def sheets_redraw_checks(s8: system8.HostSystem8, checks: emulators.Checks,
                         title: str) -> None:
  """Sheets draws again only the cells and chrome a change touches."""
  window = s8.window(title)
  sheets = system8.SheetsWindow(s8, title)
  at = system8.pair(window["at"])
  size = system8.pair(window["size"], "x")
  screen_h = int(s8.screen().split(",")[0].split("x")[1])
  looked, wrong = [], []

  def look(after: str) -> None:
    looked.append(after)
    s8.ctl(f"move 2 {screen_h - 2}")
    in_parts = s8.pixels(at, size)
    s8.ctl("look 1 0 0")
    s8.ctl("look 0 0 0")
    whole = s8.pixels(at, size)
    if in_parts != whole or len(set(whole)) < 3:
      if not wrong:
        save_picture(LOGS / "system8-host-sheets-in-parts.png", size, in_parts)
        save_picture(LOGS / "system8-host-sheets-whole.png", size, whole)
      wrong.append(after)

  s8.write("Long overflowing title across columns")
  s8.key("return")
  look("entering overflowing text")
  s8.write("10")
  s8.key("return")
  s8.write("25")
  s8.key("return")
  s8.write("=SUM(A2:A3)")
  s8.key("return")
  look("entering numbers and a formula")
  s8.click(*sheets.cell(0, 1))
  look("clicking a cell inside overflow")
  s8.write("Stop")
  s8.key("return")
  look("truncating overflow with a neighbor")
  s8.drag(*sheets.cell(1, 0), *sheets.cell(3, 1))
  look("dragging a multi-cell selection")
  s8.choose("Format", "Currency")
  s8.choose("Format", "Bold")
  look("formatting a range")
  s8.key("cmd+z")
  look("undoing a format")
  s8.choose("View", "Show Formulas")
  look("showing formulas")
  s8.choose("View", "Show Formulas")
  look("hiding formulas again")
  checks.record("Sheets draws incrementally and leaves the window as drawing "
                "all of it would", not wrong,
                f"after {len(looked)} kinds of change" if not wrong else
                "not after " + ", ".join(wrong))


def sheets_checks(s8: system8.HostSystem8, checks: emulators.Checks) -> None:
  """Sheets: formulas, formatting, fill, sort, SYLK and CSV files."""
  root = s8.root
  docs = root / "Documents"
  (docs / "Budget").write_text(SHEETS_SAMPLE)

  def answer(text: str) -> bool:
    asking = any(w["kind"] == "alert" for w in s8.windows())
    s8.write(text)
    s8.key("return")
    return asking

  def saved(name: str) -> system8.Sylk:
    s8.key("cmd+s")
    return system8.Sylk((docs / name).read_bytes())

  s8.click(*s8.desktop_icon(0), times=2)
  disk = s8.window("Macintosh HD")
  s8.click(*s8.icon_in(disk, system8.shown_names(root), "Documents"),
           times=2)
  s8.click(*s8.icon_in(s8.window("Documents"), system8.shown_names(docs),
                       "Budget"), times=2)
  opened = wait_for(lambda: s8.app("Sheets") and s8.window("Budget"))
  s8.sync()
  if not opened:
    checks.record("a spreadsheet icon in the Finder opens it in Sheets",
                  False, "no window called Budget")
    return

  checks.record("a spreadsheet icon in the Finder opens it in Sheets, which "
                "takes the menu bar",
                s8.app("Sheets")["front"] == "1" and
                s8.menu_titles()[1:6] == ["File", "Edit", "Sheet", "Format",
                                          "View"])

  # Edit B2 from 4 to 8, save, and verify dependent formulas C2 & C4 update.
  sheets = system8.SheetsWindow(s8, "Budget")
  sheets.widths[0] = 90
  s8.click(*sheets.cell(1, 1))
  s8.write("8")
  s8.key("return")
  kept = saved("Budget")
  checks.record("editing a cell recalculates dependent formulas and saves "
                "standard SYLK",
                kept.cells[(1, 1)]["value"] == "8" and
                kept.cells[(1, 2)]["value"] == "12" and
                kept.cells[(3, 2)]["value"] == "32" and
                kept.cells[(3, 2)]["formula"] == "SUM(R[-2]C:R[-1]C)" and
                kept.col_w.get(0) == 90 and
                kept.formats[(3, 2)]["fmt"].startswith("$2"),
                f"C2={kept.cells.get((1, 2))} C4={kept.cells.get((3, 2))}")

  # Build a new spreadsheet: headers, numbers, point-and-click formula,
  # Fill Down, Auto-Sum, Format Currency + Bold, resize col, Sort, Insert Row.
  s8.key("cmd+n")
  sheets = system8.SheetsWindow(s8, "untitled")
  s8.write("Product")
  s8.key("tab")
  s8.write("Units")
  s8.key("tab")
  s8.write("Price")
  s8.key("tab")
  s8.write("Revenue")
  s8.key("return")
  # Row 2..4 data.
  for row, (name, qty, price) in enumerate(
      [("Widget", "12", "$15.00"), ("Gadget", "5", "$42.50"),
       ("Sprocket", "20", "$8.25")], start=1):
    s8.click(*sheets.cell(row, 0))
    s8.write(name)
    s8.key("tab")
    s8.write(qty)
    s8.key("tab")
    s8.write(price)
    s8.key("return")
  # Point-and-click formula in D2: "=B2*C2" by clicking B2 and C2.
  s8.click(*sheets.cell(1, 3))
  s8.write("=")
  s8.click(*sheets.cell(1, 1))
  s8.write("*")
  s8.click(*sheets.cell(1, 2))
  s8.key("return")
  # Fill Down D2:D4, then Auto-Sum in D5.
  s8.drag(*sheets.cell(1, 3), *sheets.cell(3, 3))
  s8.key("cmd+d")
  s8.click(*sheets.cell(4, 0))
  s8.write("Total")
  s8.key("return")
  s8.click(*sheets.cell(4, 3))
  s8.choose("Sheet", "Auto-Sum")
  # Format D2:D5 Currency and row 1 + row 5 Bold.
  s8.drag(*sheets.cell(1, 3), *sheets.cell(4, 3))
  s8.choose("Format", "Currency")
  s8.drag(*sheets.cell(0, 0), *sheets.cell(0, 3))
  s8.choose("Format", "Bold")
  s8.drag(*sheets.cell(4, 0), *sheets.cell(4, 3))
  s8.choose("Format", "Bold")
  # Widen column A by dragging its header divider.
  dx, dy = sheets.col_divider(0)
  s8.drag(dx, dy, dx + 24, dy)
  s8.key("cmd+s")
  asked = answer("Sales")
  sales = system8.Sylk((docs / "Sales").read_bytes()) if (
      docs / "Sales").exists() else None
  s8.shot(LOGS / "system8-host-sheets.png")
  checks.record("point-and-click formulas, Fill Down, Auto-Sum, formatting "
                "and column resize work and save",
                asked and sales is not None and
                sales.cells[(1, 3)]["value"] == "180" and
                sales.cells[(2, 3)]["value"] == "212.5" and
                sales.cells[(3, 3)]["value"] == "165" and
                sales.cells[(4, 3)]["value"] == "557.5" and
                sales.cells[(4, 3)]["formula"] == "SUM(R[-3]C:R[-1]C)" and
                sales.col_w.get(0, 0) >= 84 and
                "D" in sales.formats.get((0, 0), {}).get("style", ""),
                f"D2..D5={[sales.cells.get((r, 3)) for r in range(1, 5)]}"
                if sales else "no file called Sales")
  if sales is None:
    return

  # Copy & Paste shifts relative formulas; Undo takes it back.
  s8.click(*sheets.cell(1, 3))
  s8.key("cmd+c")
  s8.click(*sheets.cell(6, 3))
  s8.key("cmd+v")
  pasted = saved("Sales")
  s8.key("cmd+z")
  undone = saved("Sales")
  checks.record("Copy/Paste preserves relative formulas and Undo reverts",
                pasted.cells.get((6, 3), {}).get("formula") ==
                "RC[-2]*RC[-1]" and (6, 3) not in undone.cells,
                f"pasted={pasted.cells.get((6, 3))}")

  # Save As CSV exports evaluated values.
  s8.choose("File", "Save As CSV")
  answer("Sales.csv")
  csv_path = docs / "Sales.csv"
  csv_text = csv_path.read_text() if csv_path.exists() else ""
  checks.record("Save As CSV writes evaluated values as RFC-4180 CSV",
                csv_path.exists() and "Product,Units,Price,Revenue" in csv_text
                and "Widget,12,$15.00,$180.00" in csv_text
                and "Total,,,$557.50" in csv_text,
                repr(csv_text[:120]))

  # Opening a CSV opens as an unsaved sheet so Save asks before overwriting.
  raw_csv = docs / "Import.csv"
  raw_csv.write_text("Name,Score\nAda,98\nGrace,100\n")
  s8.key("cmd+o")
  answer("Import.csv")
  opened_csv = s8.window("Import.csv")
  s8.key("cmd+s")
  csv_asked = any(w["kind"] == "alert" for w in s8.windows())
  s8.key("esc")
  checks.record("opening a CSV loads it without silently overwriting on Save",
                opened_csv is not None and csv_asked and
                raw_csv.read_text() == "Name,Score\nAda,98\nGrace,100\n")

  # Quitting with unsaved changes asks first; Cancel keeps Sheets running.
  s8.write("Changed")
  s8.key("return")
  s8.key("cmd+q")
  quit_asked = any(w["kind"] == "alert" for w in s8.windows())
  s8.key("esc")
  checks.record("quitting Sheets with unsaved changes asks first",
                quit_asked and s8.app("Sheets") is not None)
  s8.key("cmd+s")
  answer("Imported")

  # Incremental redraw exactness check.
  s8.key("cmd+n")
  sheets_redraw_checks(s8, checks, "untitled")
  s8.key("cmd+s")
  answer("SheetScratch")
  s8.key("cmd+q")
  checks.record("Command-Q quits Sheets once saved",
                bool(wait_for(lambda: s8.app("Sheets") is None)))
  s8.sync()
  s8.key("cmd+w")                   # the Finder's window onto Documents


def survival_checks(s8: system8.HostSystem8,
                    checks: emulators.Checks) -> None:
  """What happens when things end."""
  # The Finder is killed in the middle of a copy. The process doing the
  # copying finds that nobody is listening and clears away what it made.
  docs = s8.root / "Documents"
  s8.click(*s8.desktop_icon(0), times=2)
  disk = s8.window("Macintosh HD")
  s8.click(*s8.icon_in(disk, system8.shown_names(s8.root), "Documents"),
           times=2)
  s8.click(*s8.icon_in(s8.window("Documents"), system8.shown_names(docs),
                       "Big"))
  s8.key("cmd+d", wait=False)
  going = wait_for(lambda: s8.window("Copy")) and half_made(docs)

  old = s8.app("Finder")
  os.kill(int(old["pid"]), signal.SIGKILL)
  new = wait_for(lambda: (s8.app("Finder") or {}).get("pid") not in
                 (None, old["pid"]) and s8.app("Finder"))
  s8.wait_until_up()
  checks.record("a Finder that is killed is started again",
                bool(new) and any(w["kind"] == "desktop"
                                  for w in s8.windows()))
  checks.record("and the copy it was in the middle of is cleared away",
                bool(going) and wait_for(lambda: not half_made(docs)) and
                not (docs / "Big copy 2").exists())

  try:
    s8.choose("Special", "Shut Down")
  except RuntimeError:
    pass      # it was going down as it was asked whether it had caught up
  try:
    status = s8.server.wait(10)
  except subprocess.TimeoutExpired:
    status = None
  checks.record("Special > Shut Down ends the window server with the "
                "status that means it", status == 10, f"status {status}")


def main() -> int:
  bin_dir, volume, checked = build()
  checks = emulators.Checks()

  print("640x480, 256 colors"
        + ("" if checked else " (built without the compiler's checks)") + ":")
  with system8.HostSystem8("640x480x8", bin_dir, volume,
                           "system8-host-color.log") as s8:
    try:
      finder_checks(s8, checks)
      program_checks(s8, checks)
      paint_checks(s8, checks)
      write_checks(s8, checks)
      sheets_checks(s8, checks)
      s8.shot(LOGS / "system8-host-color.png")
      survival_checks(s8, checks)
    except TROUBLE as e:
      checks.record("test ran to completion", False, str(e).splitlines()[0])
    found = s8.complaints()
    if checked:
      checks.record("the compiler's memory and arithmetic checks found "
                    "nothing", not found, found[0] if found else "")

  print("512x342, black and white (an SE/30's screen):")
  with system8.HostSystem8("512x342x1", bin_dir, volume,
                           "system8-host-mono.log") as s8:
    try:
      s8.wait_until_up()
      s8.click(*s8.desktop_icon(0), times=2)
      disk = s8.window("Macintosh HD")
      s8.click(*s8.icon_in(disk, system8.shown_names(s8.root),
                           "System Folder"))
      s8.choose("File", "Get Info")
      info = s8.window("System Folder Info")
      colors = s8.census()
      black = colors.get("000000", 0) * 100 // (512 * 342)
      checks.record("everything is drawn in black and white alone",
                    info is not None and colors["colors"] == 2 and
                    20 < black < 70,
                    f"{black}% of the screen is black")
      checks.record("the windows fit an SE/30's screen",
                    all(system8.pair(w["at"])[0] +
                        system8.pair(w["size"], "x")[0] <= 512
                        for w in s8.windows()))
      # What is dragged goes as an outline, made on this kind of screen by
      # turning its dots over, and unmade the same way.
      s8.click(*s8.title_bar(disk))
      x, y = system8.pair(disk["at"])
      w, h = system8.pair(disk["size"], "x")
      s8.drag(x + w - 6, y + h - 6, x + w + 14, y + h + 10)
      disk = s8.window("Macintosh HD")
      icon = s8.icon_in(disk, system8.shown_names(s8.root), "Read Me")
      s8.drag(icon[0], icon[1], icon[0] + 50, icon[1] + 70)
      nothing_left_behind(s8, checks, "on it, with a size box and an icon "
                          "dragged about")
      s8.shot(LOGS / "system8-host-mono.png")
      # Paint and Write on an SE/30's screen: both fit, and stay black and
      # white.
      s8.click(*s8.icon_in(disk, system8.shown_names(s8.root),
                           "Applications"), times=2)
      apps = s8.window("Applications")
      s8.click(*s8.zoom_box(apps))
      apps = s8.window("Applications")
      for app in ("Paint", "Write", "Sheets"):
        s8.click(*s8.icon_in(apps,
                             system8.shown_names(s8.root / "Applications"),
                             app), times=2)
        win = wait_for(lambda: s8.app(app) and s8.window("untitled"))
        s8.sync()
        if app == "Sheets" and win is not None:
          s8.write("Item")
          s8.key("tab")
          s8.write("Cost")
          s8.key("return")
          s8.key("left")
          s8.write("SE/30")
          s8.key("tab")
          s8.write("$4369")
          s8.key("return")
          s8.shot(LOGS / "system8-host-sheets-se30.png")
          s8.key("cmd+s")
          s8.write("SE30Sheet")
          s8.key("return")
        ax, ay = system8.pair(win["at"]) if win else (999, 999)
        aw, ah = system8.pair(win["size"], "x") if win else (999, 999)
        colors = s8.census()
        checks.record(f"{app} fits an SE/30's screen in black and white",
                      win is not None and ax >= 0 and ax + aw <= 512 and
                      ay + ah <= 342 and colors["colors"] == 2,
                      f"{aw}x{ah} at {ax},{ay}")
        s8.key("cmd+q")
        wait_for(lambda: s8.app(app) is None)
        s8.sync()
    except TROUBLE as e:
      checks.record("test ran to completion", False, str(e).splitlines()[0])
    found = s8.complaints()
    if checked:
      checks.record("the compiler's checks found nothing here either",
                    not found, found[0] if found else "")

  # Safe-to-turn-off shutdown screen renders cleanly on 1-bit SE/30 and 8-bit.
  with tempfile.TemporaryDirectory(prefix="system8-safeoff-") as tmp:
    mono_ppm = pathlib.Path(tmp) / "safe-off-mono.ppm"
    color_ppm = pathlib.Path(tmp) / "safe-off-color.ppm"
    r1 = subprocess.run([str(bin_dir / "WindowServer"), "-fb", "mem:512x342x1",
                         "-safe-off", "-shot", str(mono_ppm)],
                        capture_output=True, text=True, check=False)
    r2 = subprocess.run([str(bin_dir / "WindowServer"), "-fb", "mem:640x480x8",
                         "-safe-off", "-shot", str(color_ppm)],
                        capture_output=True, text=True, check=False)
    ok_mono = (r1.returncode == 0 and mono_ppm.exists() and
               mono_ppm.read_bytes().startswith(b"P6\n512 342\n255\n"))
    ok_color = (r2.returncode == 0 and color_ppm.exists() and
                color_ppm.read_bytes().startswith(b"P6\n640 480\n255\n"))
    if ok_mono:
      mono_rgb = mono_ppm.read_bytes().split(b"\n", 3)[3]
      ok_mono = (b"\x00\x00\x00" in mono_rgb and b"\xff\xff\xff" in mono_rgb)
    if ok_color:
      color_rgb = color_ppm.read_bytes().split(b"\n", 3)[3]
      ok_color = (b"\xdd\xdd\xdd" in color_rgb and b"\x00\x00\x00" in color_rgb)
    checks.record("safe-to-turn-off shutdown screen renders on 1-bit SE/30 "
                  "and 8-bit color", ok_mono and ok_color,
                  f"mono={r1.returncode} color={r2.returncode}")

  elsewhere = other_filesystem()
  if not elsewhere:
    print("(nowhere on this machine for a second disk to be: what the "
          "Finder does between two is not tested)")
  else:
    print(f"with a second disk, in {elsewhere}:")
    with tempfile.TemporaryDirectory(prefix="system8-spare-",
                                     dir=elsewhere) as spare, \
         system8.HostSystem8("640x480x8", bin_dir, volume,
                             "system8-host-disks.log",
                             second_disk=pathlib.Path(spare)) as s8:
      try:
        two_disk_checks(s8, checks, pathlib.Path(spare))
      except TROUBLE as e:
        checks.record("test ran to completion", False,
                      str(e).splitlines()[0])
      found = s8.complaints()
      if checked:
        checks.record("nor did the compiler's checks find anything",
                      not found, found[0] if found else "")

  print(f"{checks.summary()}; pictures: {LOGS}/system8-host-*.png")
  return 0 if checks.all_passed() else 1


if __name__ == "__main__":
  sys.exit(main())
