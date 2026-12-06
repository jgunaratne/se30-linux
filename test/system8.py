"""Runs System 8 and works it through its back door, for the tests.

System 8's window server listens on a second socket for commands, one line
of text each (system8/server/control.c lists them): to put the pointer
somewhere, to press a key, to say what windows there are, to save a
picture of the screen. s8ctl sends one such line. This module wraps that,
whichever side of an emulator s8ctl has to run on, and knows enough about
how the Finder lays a window out to find an icon by its name.
"""

import collections
import os
import pathlib
import re
import shutil
import subprocess
import tempfile
import time
from typing import Callable, Optional

PROJ = pathlib.Path(__file__).resolve().parent.parent
LOGS = PROJ / "build/logs"

# How the Finder sets out icons in a window (system8/finder/view.c): a strip
# across the top, then a grid of cells with the icon in the top middle.
HEADER_H = 18
CELL_W = 80
CELL_H = 58
FIRST_X = 6
FIRST_Y = 4
ICON_DX = CELL_W // 2
ICON_DY = 18
# On the desktop: a column down the right-hand side, below the menu bar.
MENUBAR_H = 20
DESK_RIGHT = 6
DESK_TOP = 8
DESK_STEP = CELL_H + 4


def fields(line: str) -> dict[str, str]:
  """Splits a line of "windows", "menus" or "apps" into a dictionary.

  A tab parts one thing from the next: first what the line is about, then
  key=value, where the value may have spaces in it.
  """
  parts = line.split("\t")
  result = {"what": parts[0]}
  for part in parts[1:]:
    key, _, value = part.partition("=")
    result[key] = value
  return result


def pair(text: str, sep: str = ",") -> tuple[int, int]:
  a, b = text.split(sep)
  return int(a), int(b)


def same_colors(drawn: dict[str, int], seen: dict[str, int],
                slack: int = 500) -> bool:
  """Whether two counts of the screen's colors are of the same picture.

  Args:
    drawn: What System8.census() returned: the window server's own count.
    seen: Pixels by color as something else saw the screen.
    slack: How many pixels a color may differ by. The two counts are taken
      a moment apart, and a clock or a blinking cursor may have moved on.

  Returns:
    True if the commonest colors drawn were seen, in the same numbers.
  """
  commonest = sorted((c for c in drawn if c != "colors"), key=drawn.get,
                     reverse=True)[:4]
  return bool(commonest) and all(
      abs(drawn[c] - seen.get(c, 0)) <= slack for c in commonest)


class System8:
  """A running System 8, by way of s8ctl."""

  def __init__(self, ctl: Callable[[str], tuple[str, bool]]) -> None:
    """Wraps a function that runs "s8ctl ARGS" and returns (output, ok)."""
    self._ctl = ctl

  def ctl(self, command: str) -> str:
    """Sends one command; returns what came back before the final "ok".

    Raises:
      RuntimeError: the window server did not answer "ok".
    """
    out, ok = self._ctl(command)
    if not ok:
      raise RuntimeError(f"s8ctl {command}: {out.strip() or 'no answer'}")
    lines = out.replace("\r", "").strip("\n").split("\n")
    return "\n".join(lines[:-1])

  def wait_until_up(self, timeout: float = 30) -> None:
    """Waits for the window server to answer and the desktop to be there."""
    deadline = time.time() + timeout
    last = ""
    while time.time() < deadline:
      out, ok = self._ctl("windows")
      if ok and "kind=desktop" in out:
        self.sync()
        return
      last = out
      time.sleep(0.3)
    raise TimeoutError(f"System 8 did not come up in {timeout:.0f}s: {last}")

  def sync(self) -> None:
    """Waits until every program has acted on everything sent so far."""
    self.ctl("sync")

  def timed(self, command: str) -> int:
    """Sends a command and waits as sync() does.

    Returns:
      The milliseconds it all took, by the window server's clock: from the
      command to every program having caught up and nothing moving.
    """
    out = self.ctl(f"time {command}")
    took = re.search(r"took (\d+) ms", out)
    if not took:
      raise RuntimeError(f"s8ctl time {command}: {out.strip()}")
    return int(took.group(1))

  def windows(self) -> list[dict[str, str]]:
    """The windows, front to back."""
    return self._lines("windows", ("window",))

  def window(self, title: str) -> Optional[dict[str, str]]:
    return next((w for w in self.windows() if w.get("title") == title), None)

  def apps(self) -> list[dict[str, str]]:
    return self._lines("apps", ("app",))

  def app(self, name: str) -> Optional[dict[str, str]]:
    return next((a for a in self.apps() if a.get("name") == name), None)

  def menu_titles(self) -> list[str]:
    return [m["title"] for m in self._menu_lines() if m["what"] == "menu"]

  def _menu_lines(self) -> list[dict[str, str]]:
    return self._lines("menus", ("menu", "item"))

  def _lines(self, command: str,
             kinds: tuple[str, ...]) -> list[dict[str, str]]:
    """What a listing command printed, a dictionary for each line.

    Only the lines that are the listing's: on a serial console something
    else may have had a word to say in between.
    """
    return [fields(l) for l in self.ctl(command).split("\n")
            if l.split("\t")[0] in kinds]

  def screen(self) -> str:
    return self.ctl("screen").split("\n")[0]

  def census(self) -> dict[str, int]:
    """How many pixels of the screen are each color; "colors" is how many."""
    result = {}
    for line in self.ctl("census").split("\n"):
      words = line.split()
      if words and words[0] == "colors":
        result["colors"] = int(words[1])
      elif words and words[0] == "color":
        result[words[1]] = int(words[2])
    return result

  # ---- the mouse and the keyboard ----
  #
  # Each waits for every program to have caught up, unless told not to: a
  # program is not caught up while it has something going on behind the
  # scenes, as the Finder has while it copies, and whoever wants to do
  # something meanwhile cannot wait for that.

  def click(self, x: int, y: int, times: int = 1, wait: bool = True) -> None:
    self.ctl(f"click {x} {y} {times}")
    if wait:
      self.sync()

  def key(self, name: str, wait: bool = True) -> None:
    self.ctl(f"key {name}")
    if wait:
      self.sync()

  def type(self, text: str) -> None:
    self.ctl(f"type {text}")
    self.sync()

  def drag(self, x: int, y: int, x2: int, y2: int) -> None:
    """Presses at one place and lets go at another, a step at a time.

    Between steps the programs get to act on where the pointer is, as they
    would under a hand: the Finder starts a drag only once it sees the
    pointer move with the button down.
    """
    self.ctl(f"move {x} {y}")
    # A test's hands are quick: this is not the second half of a double
    # click on whatever was clicked a moment ago.
    self.ctl("fresh")
    self.ctl("down")
    self.sync()
    for n in range(1, 6):
      self.ctl(f"move {x + (x2 - x) * n // 5} {y + (y2 - y) * n // 5}")
      self.sync()
    self.ctl("up")
    self.sync()

  def _open_menu(self, menu: str,
                 wait: bool = True) -> list[dict[str, str]]:
    """Clicks a menu's title; returns the items of the menu that opens."""
    for entry in self._menu_lines():
      if entry["what"] == "menu" and entry["title"] == menu:
        x, y = pair(entry["at"])
        w, h = pair(entry["size"], "x")
        self.click(x + w // 2, y + h // 2, wait=wait)
        return [e for e in self._menu_lines() if e["what"] == "item"]
    raise LookupError(f"no menu called {menu}")

  def items(self, menu: str) -> dict[str, dict[str, str]]:
    """Opens a menu, reads what is in it, and closes it again."""
    found = {e["text"]: e for e in self._open_menu(menu)}
    self.key("esc")
    return found

  def choose(self, menu: str, item: str, wait: bool = True) -> None:
    """Chooses an item from a menu with the mouse, as a user would.

    Raises:
      LookupError: there is no such menu, or no such item that can be chosen.
    """
    for entry in self._open_menu(menu, wait):
      if entry["text"].startswith(item):
        if entry["dim"] == "1":
          self.key("esc", wait)
          raise LookupError(f"{menu} > {item} is dimmed")
        x, y = pair(entry["at"])
        w, h = pair(entry["size"], "x")
        self.click(x + w // 2, y + h // 2, wait=wait)
        return
    self.key("esc", wait)
    raise LookupError(f"no item called {item} in {menu}")

  # ---- where the Finder puts things ----

  def icon_in(self, window: dict[str, str], names: list[str],
              name: str) -> tuple[int, int]:
    """The middle of an icon in a Finder window showing icons.

    Args:
      window: The window, as windows() describes it.
      names: Everything in the folder that the Finder shows.
      name: The one to find.

    Returns:
      Where on the screen its picture is.
    """
    x0, y0 = pair(window["at"])
    width, _ = pair(window["size"], "x")
    shown = sorted(names, key=str.casefold)
    index = shown.index(name)
    columns = max(1, (width - 15 - 8) // CELL_W)
    return (x0 + FIRST_X + (index % columns) * CELL_W + ICON_DX,
            y0 + HEADER_H + FIRST_Y + (index // columns) * CELL_H + ICON_DY)

  def desktop_icon(self, index: int) -> tuple[int, int]:
    """The middle of the index'th disk on the desktop, from the top."""
    desk = next(w for w in self.windows() if w["kind"] == "desktop")
    width, _ = pair(desk["size"], "x")
    return (width - CELL_W - DESK_RIGHT + ICON_DX,
            MENUBAR_H + DESK_TOP + index * DESK_STEP + ICON_DY)

  def title_bar(self, window: dict[str, str]) -> tuple[int, int]:
    """A point on a window's title bar that is clear of its boxes."""
    x0, y0 = pair(window["at"])
    return x0 + 60, y0 - 12

  def zoom_box(self, window: dict[str, str]) -> tuple[int, int]:
    x0, y0 = pair(window["at"])
    width, _ = pair(window["size"], "x")
    return x0 + width - 7 - 11 - 16 + 5, y0 - 12


# At the top of the disk System 8 runs from, the folders of the Linux
# underneath: the Finder does not show them (system8/finder/files.c).
PLUMBING = ("bin", "sbin", "usr", "etc", "dev", "proc", "sys", "tmp", "var",
            "root", "mnt", "lib", "www", "init", "Volumes", "lost+found")


def shown(names: list[str], top: bool = False) -> list[str]:
  """What the Finder shows of a folder that has these names in it.

  Args:
    names: Everything in the folder.
    top: Whether the folder is the top of the disk System 8 runs from.
  """
  return [n for n in names
          if n and not n.startswith(".") and n != "lost+found"
          and not (top and n in PLUMBING)]


def shown_names(folder: pathlib.Path) -> list[str]:
  """What the Finder shows of a folder on this machine."""
  return shown([p.name for p in folder.iterdir()])


class HostSystem8(System8):
  """System 8 built for this machine, on a frame buffer that is memory."""

  def __init__(self, screen: str, bin_dir: pathlib.Path,
               volume: pathlib.Path, log_name: str,
               second_disk: Optional[pathlib.Path] = None) -> None:
    """Starts the window server, which starts the Finder.

    Args:
      screen: The screen to make, as WIDTHxHEIGHTxDEPTH.
      bin_dir: Where the programs built for this machine are.
      volume: The folder to copy and use as its disk.
      log_name: File in build/logs for what the server and programs say.
      second_disk: A folder to have on the desktop as a second disk, called
        "Spare". It is one for the Finder's purposes if it is on another
        filesystem than this machine's temporary files.
    """
    self._tmp = tempfile.TemporaryDirectory(prefix="system8-")
    tmp = pathlib.Path(self._tmp.name)
    self.root = tmp / "Macintosh HD"
    if second_disk:
      # The Finder looks for other disks beside its own, where its own is
      # in a folder called Volumes.
      self.root = tmp / "Volumes/Macintosh HD"
      self.root.parent.mkdir()
      (self.root.parent / "Spare").symlink_to(second_disk)
    shutil.copytree(volume, self.root, symlinks=True)
    self._bin = bin_dir
    # S8_COPY_PACE has the Finder take its time over copying anything big
    # enough to be copied behind the scenes: 80 ms for every 16 KB. A test
    # can then see a copy going on, and do something meanwhile.
    self._env = dict(os.environ, S8_SOCKET=str(tmp / "s8"),
                     ASAN_OPTIONS="detect_leaks=0", S8_COPY_PACE="80")
    LOGS.mkdir(parents=True, exist_ok=True)
    self.log_path = LOGS / log_name
    self._log = open(self.log_path, "wb")
    self.server = subprocess.Popen(
        [str(self.root / "System Folder/System"), "-fb", f"mem:{screen}",
         "-root", str(self.root)],
        env=self._env, stdin=subprocess.DEVNULL, stdout=self._log,
        stderr=subprocess.STDOUT, start_new_session=True)
    super().__init__(self._run_ctl)

  def _run_ctl(self, command: str) -> tuple[str, bool]:
    result = subprocess.run([str(self._bin / "s8ctl")] + command.split(" "),
                            env=self._env, capture_output=True, text=True,
                            check=False, timeout=30)
    return result.stdout + result.stderr, result.returncode == 0

  def shot(self, png: pathlib.Path) -> None:
    """Saves the screen as a PNG file."""
    self.sync()
    ppm = png.with_suffix(".ppm")
    self.ctl(f"shot {ppm}")
    subprocess.run(["convert", str(ppm), str(png)], check=False)
    ppm.unlink(missing_ok=True)

  def pixels(self, at: tuple[int, int], size: tuple[int, int]) -> bytes:
    """The colors of a rectangle of the screen as it stands, row by row."""
    self.sync()
    ppm = self.log_path.with_suffix(".ppm")
    self.ctl(f"shot {ppm}")
    data = ppm.read_bytes()
    ppm.unlink(missing_ok=True)
    header = re.match(rb"P6\s+(\d+)\s+\d+\s+255\s", data)
    if not header:
      raise RuntimeError("the picture of the screen is not a PPM file")
    width = int(header.group(1))
    body = data[header.end():]
    (x, y), (w, h) = at, size
    return b"".join(body[3 * ((y + row) * width + x):
                         3 * ((y + row) * width + x + w)]
                    for row in range(h))

  def complaints(self) -> list[str]:
    """What the compiler's checks found wrong in any of the programs."""
    self._log.flush()
    text = self.log_path.read_text(errors="replace")
    return re.findall(r"^.*(?:runtime error|AddressSanitizer).*$", text,
                      re.MULTILINE)

  def stop(self) -> Optional[int]:
    """Ends the server if it has not ended; returns its exit status."""
    if self.server.poll() is None:
      try:
        self._run_ctl("quit")
        self.server.wait(5)
      except (subprocess.TimeoutExpired, OSError):
        self.server.kill()
        self.server.wait()
    # The programs it started end when it goes; give them a moment.
    time.sleep(0.2)
    self._log.close()
    self._tmp.cleanup()
    return self.server.returncode

  def __enter__(self) -> "HostSystem8":
    return self

  def __exit__(self, *exc) -> None:
    self.stop()


def shell_quote(word: str) -> str:
  return "'" + word.replace("'", "'\\''") + "'"


class QemuSystem8(System8):
  """System 8 inside QEMU, reached through the guest's serial console."""

  def __init__(self, qemu) -> None:
    """Wraps a running emulators.Qemu whose shell prompt has been seen."""
    self.qemu = qemu
    self.console = qemu.console
    # Tabs part the fields of what s8ctl prints: have the terminal leave
    # them alone.
    self.console.run("stty tab0 2>/dev/null")
    super().__init__(self._run_ctl)

  def _run_ctl(self, command: str) -> tuple[str, bool]:
    words = " ".join(shell_quote(w) for w in command.split(" "))
    out, status = self.console.run(f"s8ctl {words}", timeout=40)
    return out, status == 0

  def pointer(self) -> tuple[int, int]:
    """Where the window server has the pointer."""
    line = self.ctl("screen").split("\n")[1]
    return pair(line.split()[1])

  def walk_mouse_to(self, x: int, y: int) -> tuple[int, int]:
    """Moves the emulated mouse until the pointer is at (x, y).

    The Mac's mouse says how far it moved, not where it is, and the window
    server makes fast movements count for more; so it is moved a few
    pixels at a time, which count for what they are.

    Returns:
      Where the pointer ended up.
    """
    for _ in range(3):                       # a second go mops up the rest
      px, py = self.pointer()
      while (px, py) != (x, y):
        dx = max(-4, min(4, x - px))
        dy = max(-4, min(4, y - py))
        self.qemu.monitor.command(f"mouse_move {dx} {dy}")
        px += dx
        py += dy
        time.sleep(0.03)
      time.sleep(0.3)
      if self.pointer() == (x, y):
        break
    return self.pointer()

  def press_mouse(self, times: int = 1) -> None:
    """Clicks the emulated mouse's button."""
    for _ in range(times):
      self.qemu.monitor.command("mouse_button 1")
      time.sleep(0.12)
      self.qemu.monitor.command("mouse_button 0")
      time.sleep(0.12)
    self.sync()

  def press_keys(self, keys: str) -> None:
    """Presses keys on the emulated keyboard, by QEMU's names for them."""
    self.qemu.monitor.command(f"sendkey {keys}")
    time.sleep(0.4)
    self.sync()

  def picture(self, png: pathlib.Path) -> dict[str, int]:
    """Saves QEMU's own picture of the screen as a PNG file.

    Returns:
      How many pixels of that picture are each color, by "rrggbb". This is
      what the emulated video card makes of the frame buffer: it owes
      nothing to what the window server believes it drew there.
    """
    ppm = png.with_suffix(".ppm")
    self.qemu.monitor.command(f"screendump {ppm}")
    data = ppm.read_bytes()
    subprocess.run(["convert", str(ppm), str(png)], check=False)
    ppm.unlink(missing_ok=True)
    header = re.match(rb"P6\s+\d+\s+\d+\s+255\s", data)
    if not header:
      raise RuntimeError("QEMU's picture of the screen is not a PPM file")
    pixels = data[header.end():]
    counts = collections.Counter(
        pixels[i:i + 3] for i in range(0, len(pixels) - 2, 3))
    return {rgb.hex(): count for rgb, count in counts.items()}
