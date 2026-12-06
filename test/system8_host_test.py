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
    except TROUBLE as e:
      checks.record("test ran to completion", False, str(e).splitlines()[0])
    found = s8.complaints()
    if checked:
      checks.record("the compiler's checks found nothing here either",
                    not found, found[0] if found else "")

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
