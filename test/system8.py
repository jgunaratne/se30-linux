"""Runs System 8 and works it through its back door, for the tests.

System 8's window server listens on a second socket for commands, one line
of text each (system8/server/control.c lists them): to put the pointer
somewhere, to press a key, to say what windows there are, to save a
picture of the screen. s8ctl sends one such line. This module wraps that,
whichever side of an emulator s8ctl has to run on, and knows enough about
how the Finder lays a window out to find an icon by its name.
"""

import base64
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

# How Paint sets out its window (system8/apps/paint/main.c): tools two to a
# row down the left, the choice of line under them, the picture beside
# them, and two rows of patterns along the bottom.
PAINT_CELL = 20
PAINT_TOOLS_H = 10 * PAINT_CELL
PAINT_LEFT = 2 * PAINT_CELL + 1
PAINT_WIDTH_ROW = 11
PAINT_STRIP_H = 33
PAINT_PATTERN = 16
PAINT_PATTERN_COLUMNS = 19
PAINT_BAR = 15
PAINT_FAT = 8
PAINT_TOOLS = ("lasso", "marquee", "hand", "text", "bucket", "spray",
               "brush", "pencil", "line", "eraser", "rect", "rect_fill",
               "rrect", "rrect_fill", "oval", "oval_fill", "free",
               "free_fill", "poly", "poly_fill")

# How Write sets out its window (system8/apps/write): a ruler across the
# top, with markers on its scale and buttons under it, then the text in a
# column with a margin either side.
WRITE_MARGIN = 12
WRITE_COLUMN = 432
WRITE_RULER_H = 30
WRITE_TOP = 6
WRITE_BUTTON_W = 21
WRITE_BUTTON_Y = 21
WRITE_GROUP_GAP = 10
WRITE_BUTTONS = ("single", "half", "double", "left", "center", "right",
                 "both")

# How Sheets sets out its window (system8/apps/sheets/sheets.h): formula bar
# across the top, column headers, row headers, and the cell grid.
SHEETS_FORMULA_H = 24
SHEETS_NAME_W = 54
SHEETS_BTN_W = 18
SHEETS_COL_HDR_H = 17
SHEETS_ROW_HDR_W = 34
SHEETS_ROW_H = 16
SHEETS_COL_W = 66
SHEETS_GRID_TOP = SHEETS_FORMULA_H + SHEETS_COL_HDR_H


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

  def write(self, text: str) -> None:
    """Types text that may have spaces anywhere in it, and line ends.

    "type" takes what it types from after the spaces that follow the word:
    so a space is pressed as a key of its own, and so is Return.
    """
    for piece in re.findall(r" |\n|[^ \n]+", text):
      if piece == " ":
        self.ctl("key space")
      elif piece == "\n":
        self.ctl("key return")
      else:
        self.ctl(f"type {piece}")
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


class Painting:
  """A picture as Paint keeps one in a file: 576 by 720, black or white.

  The file is 512 bytes of header (four bytes that say 2, then 38 patterns
  of eight bytes each) and 720 rows of 72 bytes, each row squeezed by
  itself: a count n below 128 has n + 1 bytes follow as they are, and one
  above 128 has a single byte follow that stands for 257 - n of itself.
  This reads and writes that with nothing of Paint's own, so that it can
  say whether Paint has it right.
  """

  W, H, ROW = 576, 720, 72

  def __init__(self) -> None:
    self.rows = [bytearray(self.ROW) for _ in range(self.H)]
    self.patterns = [bytes(8)] * 38

  @classmethod
  def from_bytes(cls, data: bytes) -> "Painting":
    """Reads a file's contents.

    Raises:
      ValueError: they are not a picture.
    """
    if len(data) < 512 or data[:3] != bytes(3) or data[3] > 3:
      raise ValueError("not a painting: no header")
    picture = cls()
    picture.patterns = [data[4 + 8 * i:12 + 8 * i] for i in range(38)]
    at = 512
    for y in range(cls.H):
      row = bytearray()
      while len(row) < cls.ROW:
        if at >= len(data):
          raise ValueError(f"not a painting: it ends in row {y}")
        n = data[at]
        at += 1
        if n < 128:
          row += data[at:at + n + 1]
          at += n + 1
        elif n > 128:
          row += data[at:at + 1] * (257 - n)
          at += 1
      if len(row) != cls.ROW:
        raise ValueError(f"not a painting: row {y} has {len(row)} bytes")
      picture.rows[y] = row
    return picture

  def to_bytes(self) -> bytes:
    """The picture as a file. Not squeezed the way Paint squeezes."""
    out = bytearray(b"\0\0\0\2" + b"".join(self.patterns) + bytes(204))
    for row in self.rows:
      at = 0
      while at < self.ROW:
        run = 1
        while at + run < self.ROW and run < 100 and row[at + run] == row[at]:
          run += 1
        if run >= 2:
          out += bytes([257 - run, row[at]])
        else:
          # Alone: as it is, with up to two more for company.
          run = min(3, self.ROW - at)
          out += bytes([run - 1]) + row[at:at + run]
        at += run
    return bytes(out)

  def get(self, x: int, y: int) -> int:
    return self.rows[y][x >> 3] >> (7 - (x & 7)) & 1

  def put(self, x: int, y: int, black: int = 1) -> None:
    if 0 <= x < self.W and 0 <= y < self.H:
      if black:
        self.rows[y][x >> 3] |= 0x80 >> (x & 7)
      else:
        self.rows[y][x >> 3] &= ~(0x80 >> (x & 7))

  def fill(self, x: int, y: int, w: int, h: int, black: int = 1) -> None:
    for j in range(y, y + h):
      for i in range(x, x + w):
        self.put(i, j, black)

  def frame(self, x: int, y: int, w: int, h: int) -> None:
    """The outline of a rectangle, a pixel thick."""
    self.fill(x, y, w, 1)
    self.fill(x, y + h - 1, w, 1)
    self.fill(x, y, 1, h)
    self.fill(x + w - 1, y, 1, h)

  def pattern_bit(self, pattern: int, x: int, y: int) -> int:
    """What a pattern of the file's has at a pixel of the page."""
    return self.patterns[pattern][y & 7] >> (7 - (x & 7)) & 1

  def copy(self) -> "Painting":
    other = Painting()
    other.rows = [bytearray(r) for r in self.rows]
    other.patterns = list(self.patterns)
    return other

  def differences(self, other: "Painting") -> list[tuple[int, int]]:
    """The pixels that are not the same in the two."""
    found = []
    for y in range(self.H):
      if self.rows[y] != other.rows[y]:
        found += [(x, y) for x in range(self.W)
                  if self.get(x, y) != other.get(x, y)]
    return found

  def __eq__(self, other: object) -> bool:
    return isinstance(other, Painting) and self.rows == other.rows


class PaintWindow:
  """Where things are in Paint's window, for a test that works it."""

  def __init__(self, s8: "System8", title: str) -> None:
    """Finds the window with that title, which is taken to be Paint's."""
    self.s8 = s8
    window = s8.window(title)
    self.x, self.y = pair(window["at"])
    self.w, self.h = pair(window["size"], "x")

  def tool(self, name: str, times: int = 1) -> None:
    """Clicks one of the tools: PAINT_TOOLS has their names."""
    n = PAINT_TOOLS.index(name)
    self.s8.click(self.x + n % 2 * PAINT_CELL + PAINT_CELL // 2,
                  self.y + n // 2 * PAINT_CELL + PAINT_CELL // 2, times)

  def line_width(self, choice: int) -> None:
    """Clicks one of the four thicknesses of line, 0 the thinnest."""
    self.s8.click(self.x + PAINT_CELL,
                  self.y + PAINT_TOOLS_H + 1 + choice * PAINT_WIDTH_ROW + 5)

  def pattern(self, n: int) -> None:
    """Clicks a pattern, by its number in the file's header."""
    self.s8.click(
        self.x + PAINT_LEFT + n % PAINT_PATTERN_COLUMNS * PAINT_PATTERN + 8,
        self.y + self.h - PAINT_STRIP_H + 1 +
        n // PAINT_PATTERN_COLUMNS * PAINT_PATTERN + 8)

  def at(self, x: int, y: int) -> tuple[int, int]:
    """Where on the screen a pixel of the picture is, if nothing is scrolled."""
    return self.x + PAINT_LEFT + x, self.y + y

  def canvas(self) -> tuple[int, int]:
    """How much of the picture shows: width and height."""
    return (self.w - PAINT_LEFT - PAINT_BAR,
            self.h - PAINT_STRIP_H - PAINT_BAR)


Look = collections.namedtuple("Look", "font size styles")


class RichText:
  """A document as Write keeps one in a file, read by this side's own rules.

  The file is Rich Text: braces hold a group, and a backslash begins a word,
  perhaps with a number after it, that says something about the text which
  follows as far as the end of its group. This understands what Write
  writes and the commoner other ways of saying the same, with nothing of
  Write's own, so that it can say whether Write has it right.

  Attributes:
    text: The characters, with a line end between one paragraph and the next.
    looks: For each character of text a Look: the name of its font, its size
      in points, and which of "bold", "italic", "underline", "outline" and
      "shadow" it is, as a frozenset.
    paragraphs: For each paragraph a dictionary: "align" ("left", "center",
      "right" or "both"); "left", "first" and "right", its indents in
      pixels; and "spacing", in lines (1, 1.5 or 2).
  """

  _TOKEN = re.compile(r"\\([a-zA-Z]+)(-?\d+)? ?|\\'([0-9a-fA-F]{2})|"
                      r"\\(.)|([{}])|([^\\{}]+)", re.DOTALL)
  _STYLES = {"b": "bold", "i": "italic", "ul": "underline", "outl": "outline",
             "shad": "shadow"}
  _ALIGN = {"ql": "left", "qc": "center", "qr": "right", "qj": "both"}
  _INDENT = {"li": "left", "fi": "first", "ri": "right"}
  _NOT_TEXT = ("colortbl", "stylesheet", "info", "pict")

  def __init__(self, data: bytes) -> None:
    """Reads a file's contents.

    Raises:
      ValueError: they are not Rich Text.
    """
    source = data.decode("latin-1")
    if not source.startswith("{\\rtf"):
      raise ValueError("not Rich Text: it does not begin {\\rtf")
    plain = {"align": "left", "left": 0, "first": 0, "right": 0, "spacing": 1}
    state = {"font": 0, "size": 24, "styles": frozenset(), "para": plain,
             "skip": False, "table": False}
    stack = []
    fonts: dict[int, str] = {}
    entry, name = 0, ""
    chars: list[tuple[str, tuple]] = []     # a character, and how it looks
    self.paragraphs: list[dict] = []
    ended = False       # the last thing was the end of a paragraph
    stand_in = 0        # characters to pass over after a \u
    half = 0            # the first of a pair of \u for one character

    def add(text: str) -> None:
      nonlocal ended
      if text and not state["skip"]:
        look = (state["font"], state["size"], state["styles"])
        chars.extend((c, look) for c in text)
        ended = False

    for match in self._TOKEN.finditer(source):
      word, number, hexa, symbol, brace, text = match.groups()
      n = int(number) if number else None
      if brace == "{":
        stack.append(dict(state))
      elif brace == "}":
        if not stack:
          break
        state = stack.pop()
      elif text is not None:
        text = text.replace("\r", "").replace("\n", "")
        text, stand_in = text[stand_in:], max(0, stand_in - len(text))
        if state["table"] and not state["skip"]:
          name += text
          while ";" in name:
            fonts[entry], _, name = name.partition(";")
        elif not state["table"]:
          add(text)
      elif hexa is not None:
        if stand_in:
          stand_in -= 1
        else:
          add(bytes([int(hexa, 16)]).decode("cp1252", "replace"))
      elif symbol is not None:
        if symbol == "*":
          state["skip"] = True
        elif symbol in "\\{}":
          add(symbol)
      elif word == "u":
        unit, stand_in = n % 65536, 1
        if 0xD800 <= unit < 0xDC00:
          half = unit
        elif 0xDC00 <= unit < 0xE000:
          add(chr(0x10000 + ((half - 0xD800) << 10) + unit - 0xDC00))
        else:
          add(chr(unit))
      elif state["table"]:
        if word == "f":
          entry, name = n, ""
      elif word == "fonttbl":
        state["table"] = True
      elif word in self._NOT_TEXT:
        state["skip"] = True
      elif word == "par":
        if not state["skip"]:
          look = (state["font"], state["size"], state["styles"])
          chars.append(("\n", look))
          self.paragraphs.append(dict(state["para"]))
          ended = True
      elif word == "tab":
        add("\t")
      elif word == "pard":
        state["para"] = dict(plain)
      elif word in self._ALIGN:
        state["para"] = dict(state["para"], align=self._ALIGN[word])
      elif word in self._INDENT:
        state["para"] = dict(state["para"], **{self._INDENT[word]: n // 20})
      elif word == "sl":
        state["para"] = dict(state["para"], spacing=n / 240)
      elif word == "f":
        state["font"] = n
      elif word == "fs":
        state["size"] = n
      elif word == "ulnone":
        state["styles"] = state["styles"] - {"underline"}
      elif word in self._STYLES:
        style = {self._STYLES[word]}
        state["styles"] = (state["styles"] - style if n == 0
                           else state["styles"] | style)
    if ended:
      chars.pop()       # the last paragraph's end begins no other
    else:
      self.paragraphs.append(dict(state["para"]))
    self.text = "".join(c for c, _ in chars)
    self.looks = [Look(fonts.get(font, "?").strip(), size / 2, styles)
                  for _, (font, size, styles) in chars]

  def looks_of(self, part: str) -> set:
    """The looks of the characters of part, where text first has it.

    Raises:
      ValueError: the text does not have it.
    """
    at = self.text.index(part)
    return set(self.looks[at:at + len(part)])


class WriteWindow:
  """Where things are in Write's window, for a test that works it."""

  def __init__(self, s8: "System8", title: str) -> None:
    """Finds the window with that title, which is taken to be Write's."""
    self.s8 = s8
    window = s8.window(title)
    self.x, self.y = pair(window["at"])
    self.w, self.h = pair(window["size"], "x")

  def button(self, name: str) -> None:
    """Clicks one of the ruler's buttons: WRITE_BUTTONS has their names."""
    n = WRITE_BUTTONS.index(name)
    self.s8.ctl("fresh")
    self.s8.click(self.x + WRITE_MARGIN + n * WRITE_BUTTON_W +
                  (WRITE_GROUP_GAP if n >= 3 else 0) + WRITE_BUTTON_W // 2,
                  self.y + WRITE_BUTTON_Y)

  def drag_marker(self, which: str, start: int, end: int) -> None:
    """Drags one of the ruler's markers along the scale.

    Args:
      which: "first", the one that hangs from the top; or "left" or "right",
        the two that stand on the scale's line.
      start: Where it is, in pixels from the left edge of the column.
      end: Where to let it go.
    """
    y = self.y + (3 if which == "first" else 10)
    self.s8.drag(self.x + WRITE_MARGIN + start, y,
                 self.x + WRITE_MARGIN + end, y)

  def at(self, x: int, y: int) -> tuple[int, int]:
    """Where on the screen a point of the column of text is: x from its
    left edge, y from the top of the document, if nothing is scrolled."""
    return (self.x + WRITE_MARGIN + x,
            self.y + WRITE_RULER_H + WRITE_TOP + y)

  def below(self) -> tuple[int, int]:
    """A point under the text, in a document that does not fill the window:
    a click there puts the caret at the very end."""
    return self.x + WRITE_MARGIN + 100, self.y + self.h - 8

  def lines(self) -> list[tuple[int, int, int, int]]:
    """The lines of ink in the column of text, from the top.

    For each stretch of rows that have something in them that is not paper:
    its top and bottom rows, counted from the top of the document, and its
    leftmost and rightmost columns, from the left edge of the column. A
    caret that is showing is ink too, and so is what is selected. Needs a
    system that can say what its pixels are (HostSystem8).
    """
    self.s8.ctl("move 2 2")
    width, height = WRITE_COLUMN + 4, self.h - WRITE_RULER_H - WRITE_TOP
    seen = self.s8.pixels((self.x + WRITE_MARGIN - 2,
                           self.y + WRITE_RULER_H + WRITE_TOP),
                          (width, height))
    found, top, left, right = [], None, width, -1
    for y in range(height + 1):
      row = seen[3 * y * width:3 * (y + 1) * width] if y < height else b""
      inked = [x for x in range(len(row) // 3)
               if row[3 * x:3 * x + 3] != b"\xff\xff\xff"]
      if inked:
        top = y if top is None else top
        left, right = min(left, inked[0]), max(right, inked[-1])
      elif top is not None:
        found.append((top, y - 1, left - 2, right - 2))
        top, left, right = None, width, -1
    return found


class Sylk:
  """Independent parser for Sheets's native SYLK files (ID;P...)."""

  def __init__(self, data: bytes) -> None:
    text = data.decode("utf-8", "replace")
    self.cells: dict[tuple[int, int], dict[str, str]] = {}
    self.formats: dict[tuple[int, int], dict[str, str]] = {}
    self.col_w: dict[int, int] = {}
    cur_r, cur_c = 0, 0
    lines = text.splitlines()
    if not lines or not lines[0].startswith("ID;"):
      raise ValueError("not a SYLK file")
    for line in lines[1:]:
      if not line:
        continue
      fields_list = self._split_fields(line)
      rec = fields_list[0]
      if rec == "E":
        break
      if rec == "F":
        fmt = None
        style = ""
        for fld in fields_list[1:]:
          if fld.startswith("Y"):
            cur_r = int(fld[1:]) - 1
          elif fld.startswith("X"):
            cur_c = int(fld[1:]) - 1
          elif fld.startswith("W"):
            c1, c2, w = (int(v) for v in fld[1:].split())
            for col in range(c1 - 1, c2):
              self.col_w[col] = w * 6
          elif fld.startswith("F"):
            fmt = fld[1:]
          elif fld.startswith("S"):
            style = fld[1:]
        if fmt is not None or style:
          entry = self.formats.setdefault((cur_r, cur_c), {})
          if fmt is not None:
            entry["fmt"] = fmt
          if style:
            entry["style"] = style
      elif rec == "C":
        kval = None
        expr = None
        for fld in fields_list[1:]:
          if fld.startswith("Y"):
            cur_r = int(fld[1:]) - 1
          elif fld.startswith("X"):
            cur_c = int(fld[1:]) - 1
          elif fld.startswith("K"):
            kval = fld[1:]
          elif fld.startswith("E"):
            expr = fld[1:]
        if kval is not None or expr is not None:
          val = kval or ""
          if len(val) >= 2 and val[0] == '"' and val[-1] == '"':
            val = val[1:-1].replace('""', '"')
          self.cells[(cur_r, cur_c)] = {
              "value": val,
              "formula": expr or "",
          }

  @staticmethod
  def _split_fields(line: str) -> list[str]:
    out, cur, i = [], [], 0
    while i < len(line):
      if line[i] == ";":
        if i + 1 < len(line) and line[i + 1] == ";":
          cur.append(";")
          i += 2
          continue
        out.append("".join(cur))
        cur = []
        i += 1
        continue
      cur.append(line[i])
      i += 1
    out.append("".join(cur))
    return out


class SheetsWindow:
  """Where things are in Sheets's window, for a test that works it."""

  def __init__(self, s8: "System8", title: str) -> None:
    self.s8 = s8
    window = s8.window(title)
    self.x, self.y = pair(window["at"])
    self.w, self.h = pair(window["size"], "x")
    self.widths = [SHEETS_COL_W] * 64

  def cell(self, row: int, col: int) -> tuple[int, int]:
    """Screen coordinates of the middle of cell (row, col), unscrolled."""
    cx = self.x + SHEETS_ROW_HDR_W + sum(self.widths[:col]) + self.widths[col] // 2
    cy = self.y + SHEETS_GRID_TOP + row * SHEETS_ROW_H + SHEETS_ROW_H // 2
    return cx, cy

  def col_divider(self, col: int) -> tuple[int, int]:
    """Screen coordinates of the right-hand resize divider of col's header."""
    cx = self.x + SHEETS_ROW_HDR_W + sum(self.widths[:col + 1])
    cy = self.y + SHEETS_FORMULA_H + SHEETS_COL_HDR_H // 2
    return cx, cy

  def confirm_btn(self) -> tuple[int, int]:
    return (self.x + 4 + SHEETS_NAME_W + 4 + SHEETS_BTN_W + 2 +
            SHEETS_BTN_W // 2, self.y + 12)

  def cancel_btn(self) -> tuple[int, int]:
    return (self.x + 4 + SHEETS_NAME_W + 4 + SHEETS_BTN_W // 2, self.y + 12)

  def formula_bar(self) -> tuple[int, int]:
    return (self.x + 4 + SHEETS_NAME_W + 4 + 2 * SHEETS_BTN_W + 24,
            self.y + 12)


class HostSystem8(System8):
  """System 8 built for this machine, on a frame buffer that is memory."""

  def __init__(self, screen: str, bin_dir: pathlib.Path,
               volume: pathlib.Path, log_name: str,
               second_disk: Optional[pathlib.Path] = None,
               audio: Optional[str] = None) -> None:
    """Starts the window server, which starts the Finder.

    Args:
      screen: The screen to make, as WIDTHxHEIGHTxDEPTH.
      bin_dir: Where the programs built for this machine are.
      volume: The folder to copy and use as its disk.
      log_name: File in build/logs for what the server and programs say.
      second_disk: A folder to have on the desktop as a second disk, called
        "Spare". It is one for the Finder's purposes if it is on another
        filesystem than this machine's temporary files.
      audio: Optional -audio SPEC for WindowServer (e.g. "wav:/path.wav").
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
    # S8_SELF_CHECK has Write set its whole document out afresh after
    # every change and say so if that is not what it had by setting out
    # only the part that changed.
    self._env = dict(os.environ, S8_SOCKET=str(tmp / "s8"),
                     ASAN_OPTIONS="detect_leaks=0", S8_COPY_PACE="80",
                     S8_SELF_CHECK="1")
    LOGS.mkdir(parents=True, exist_ok=True)
    self.log_path = LOGS / log_name
    self._log = open(self.log_path, "wb")
    cmd = [str(self.root / "System Folder/System"), "-fb", f"mem:{screen}",
           "-root", str(self.root)]
    if audio:
      cmd += ["-audio", audio]
    self.server = subprocess.Popen(
        cmd,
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
    """What the compiler's checks found wrong in any of the programs, and
    what any of them found wrong with itself."""
    self._log.flush()
    text = self.log_path.read_text(errors="replace")
    return re.findall(r"^.*(?:runtime error|AddressSanitizer|self-check).*$",
                      text, re.MULTILINE)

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

  def read_file(self, path: str) -> bytes:
    """Fetches a file from the guest's disk, through the serial console."""
    out, status = self.console.run(f"base64 {shell_quote(path)}", timeout=30)
    if status != 0:
      raise OSError(f"could not read {path} in guest: {out.strip()}")
    return base64.b64decode("".join(out.split()))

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
