#!/usr/bin/env python3
"""Compiles System 8's bitmap fonts and icons, which are drawn as text.

  mkassets.py check FILE...                 parse the files, report mistakes
  mkassets.py specimen OUT.png FILE...      draw what is in the files
  mkassets.py c OUT.c OUT.h FILE...         write them out as C tables

FILE is a font (.sfont) or a set of icons, cursors and patterns (.sicon).
Both are plain text, and a ';' starts a comment that runs to the end of the
line (outside a bitmap).

A font:

  font system12
  ascent 10        ; rows from the top of a glyph down to the baseline row
  descent 3        ; rows below the baseline
  spacing 1        ; blank columns after each glyph, unless it says otherwise
  space 4          ; how far a space moves the pen

  glyph A          ; one character, or U+2026 for one that is hard to type
  ..##..           ; ascent + descent rows, all as wide as each other:
  .#..#.           ; '#' is ink, '.' is not. A glyph is 1 to 16 columns wide.
  ...

  glyph U+2026 advance 11     ; "advance" overrides width + spacing

Icons, cursors and patterns:

  colors           ; what each character stands for, until the next "colors"
    . none         ; see-through
    # 000000       ; default 1-bit ink: black if dark, white otherwise
    w FFFFFF
    c CCCCCC white ; optional explicit 1-bit ink ("black" or "white")
  end

  icon folder 32x32
  ................................      ; 32 rows of 32 characters
  ...

  mono folder 32x32                     ; optional hand-tuned 1-bit bitmap
  ................................      ; '#' black, 'w' white, '.' clear

  cursor arrow 16x16 hot 1 1            ; '#' black, 'w' white, '.' nothing
  pattern desk 8x8                      ; a tile; nothing see-through

Colors are matched to the nearest entry of the screen's palette of 256,
which is the classic Macintosh one: a 6x6x6 color cube, then finer ramps of
red, green, blue and gray.
"""

import pathlib
import struct
import sys
import zlib

CUBE = (0xFF, 0xCC, 0x99, 0x66, 0x33, 0x00)
RAMP = (0xEE, 0xDD, 0xBB, 0xAA, 0x88, 0x77, 0x55, 0x44, 0x22, 0x11)
MAX_GLYPH_WIDTH = 16
SPECIMEN_LINES = (
    "ABCDEFGHIJKLMNOPQRSTUVWXYZ",
    "abcdefghijklmnopqrstuvwxyz",
    "0123456789 !\"#$%&'()*+,-./",
    ":;<=>?@[\\]^_`{|}~",
    "The quick brown fox jumps over the lazy dog.",
    "PACK MY BOX WITH FIVE DOZEN LIQUOR JUGS",
    "File  Edit  View  Special  Help",
    "About This Computer\u2026   Empty Trash\u2026",
    "Macintosh HD   System Folder   Read Me",
    "12 items, 9.4 MB available  (1,024K)",
    "Illegal fjord: glyph (jiggly) [qty] {x} 3/4",
)


class AssetError(Exception):
  """A mistake in an asset file, with the place it was found."""


def palette() -> list[tuple[int, int, int]]:
  """Returns the 256 colors of the screen, as (r, g, b)."""
  colors = [(r, g, b) for r in CUBE for g in CUBE for b in CUBE][:215]
  colors += [(v, 0, 0) for v in RAMP]
  colors += [(0, v, 0) for v in RAMP]
  colors += [(0, 0, v) for v in RAMP]
  colors += [(v, v, v) for v in RAMP]
  colors.append((0, 0, 0))
  assert len(colors) == 256
  return colors


PALETTE = palette()


def nearest(rgb: tuple[int, int, int]) -> int:
  """Returns the palette index closest to rgb."""
  r, g, b = rgb
  best, best_d = 0, None
  for i, (pr, pg, pb) in enumerate(PALETTE):
    # Weighted the way the eye is: most for green, least for blue.
    d = 3 * (r - pr) ** 2 + 6 * (g - pg) ** 2 + (b - pb) ** 2
    if best_d is None or d < best_d:
      best, best_d = i, d
  return best


def mono_threshold(index: int) -> bool:
  """Default crisp 1-bit ink for a palette color: solid black or solid white.

  Icons in 1-bit mode avoid halftone dithering so lines and fills stay sharp
  against patterned backgrounds. Darker colors (lum < 0x45) become black;
  lighter colors become white unless overridden in the .sicon colors table.
  """
  r, g, b = PALETTE[index]
  lum = (r * 77 + g * 150 + b * 29) >> 8
  return lum < 0x45


class Font:

  def __init__(self, name: str) -> None:
    self.name = name
    self.ascent = 0
    self.descent = 0
    self.spacing = 1
    self.space = 3
    # code point -> (rows as lists of bools, advance)
    self.glyphs: dict[int, tuple[list[list[bool]], int]] = {}

  @property
  def height(self) -> int:
    return self.ascent + self.descent

  def glyph(self, code: int) -> tuple[list[list[bool]], int]:
    """Returns the glyph for code, or a hollow box where there is none."""
    if code in self.glyphs:
      return self.glyphs[code]
    if code == 0x20:
      return [[] for _ in range(self.height)], self.space
    rows = []
    top = max(self.ascent - 7, 0)
    for y in range(self.height):
      if y < top or y >= self.ascent:
        rows.append([False] * 5)
      elif y in (top, self.ascent - 1):
        rows.append([True] * 5)
      else:
        rows.append([True, False, False, False, True])
    return rows, 5 + self.spacing

  def measure(self, text: str) -> int:
    return sum(self.glyph(ord(c))[1] for c in text)


class Image:
  """An icon, a cursor or a pattern: palette indices, None for see-through."""

  def __init__(self, kind: str, name: str, width: int, height: int) -> None:
    self.kind = kind
    self.name = name
    self.width = width
    self.height = height
    self.hot = (0, 0)
    self.rows: list[list[int | None]] = []
    self.mono_rows: list[list[bool]] = []


def strip_comment(line: str) -> str:
  return line.split(";", 1)[0].rstrip()


def parse_glyph_name(token: str, where: str) -> int:
  if len(token) == 1:
    return ord(token)
  if token.upper().startswith("U+"):
    try:
      return int(token[2:], 16)
    except ValueError:
      pass
  raise AssetError(f"{where}: '{token}' is neither one character nor U+XXXX")


def parse_font(path: pathlib.Path) -> Font:
  """Reads a .sfont file."""
  font = None
  lines = path.read_text(encoding="utf-8").splitlines()
  i = 0
  while i < len(lines):
    where = f"{path}:{i + 1}"
    raw = lines[i]
    i += 1
    # A glyph named ';' would otherwise read as a comment.
    words = raw.split()
    if len(words) >= 2 and words[0] == "glyph":
      line_words = [words[0], words[1]] + strip_comment(
          " ".join(words[2:])).split()
    else:
      line_words = strip_comment(raw).split()
    if not line_words:
      continue
    key = line_words[0]
    if key == "font":
      font = Font(line_words[1])
      continue
    if font is None:
      raise AssetError(f"{where}: the file must start with 'font NAME'")
    if key in ("ascent", "descent", "spacing", "space"):
      try:
        setattr(font, key, int(line_words[1]))
      except (IndexError, ValueError):
        raise AssetError(f"{where}: '{key}' needs a number") from None
      continue
    if key != "glyph":
      raise AssetError(f"{where}: unexpected '{key}'")
    if font.height <= 0:
      raise AssetError(f"{where}: set ascent and descent before the glyphs")
    code = parse_glyph_name(line_words[1], where)
    advance = None
    if len(line_words) >= 4 and line_words[2] == "advance":
      advance = int(line_words[3])
    elif len(line_words) > 2:
      raise AssetError(f"{where}: unexpected '{line_words[2]}'")
    if code in font.glyphs:
      raise AssetError(f"{where}: glyph {line_words[1]} is defined twice")
    rows = []
    for _ in range(font.height):
      if i >= len(lines):
        raise AssetError(f"{where}: the file ends inside this glyph")
      row = lines[i].rstrip()
      i += 1
      if not row or set(row) - set(".#"):
        raise AssetError(
            f"{path}:{i}: glyph {line_words[1]} needs {font.height} rows of "
            f"'.' and '#', and this is row {len(rows) + 1}: '{row}'")
      rows.append([c == "#" for c in row])
    widths = {len(r) for r in rows}
    if len(widths) != 1:
      raise AssetError(f"{where}: glyph {line_words[1]} has rows of "
                       f"different widths: {sorted(widths)}")
    width = widths.pop()
    if width > MAX_GLYPH_WIDTH:
      raise AssetError(f"{where}: glyph {line_words[1]} is {width} wide; "
                       f"the most is {MAX_GLYPH_WIDTH}")
    if advance is None:
      advance = width + font.spacing
    font.glyphs[code] = (rows, advance)
  if font is None:
    raise AssetError(f"{path}: no font in this file")
  return font


def parse_icons(path: pathlib.Path) -> list[Image]:
  """Reads a .sicon file."""
  images: list[Image] = []
  by_name: dict[str, Image] = {}
  colors: dict[str, int | None] = {}
  mono_colors: dict[str, bool] = {}
  lines = path.read_text(encoding="utf-8").splitlines()
  i = 0
  while i < len(lines):
    where = f"{path}:{i + 1}"
    words = strip_comment(lines[i]).split()
    i += 1
    if not words:
      continue
    key = words[0]
    if key == "colors":
      colors = {}
      mono_colors = {}
      while True:
        if i >= len(lines):
          raise AssetError(f"{where}: 'colors' has no 'end'")
        raw_entry = lines[i].split()
        i += 1
        # The character may itself be ';', so comments here start with " ;".
        if not raw_entry or raw_entry[0] == ";" and len(raw_entry) != 2:
          continue
        if raw_entry[0] == "end":
          break
        # Strip any trailing comment starting with ';' after token 1.
        entry = [raw_entry[0]]
        for tok in raw_entry[1:]:
          if tok.startswith(";"):
            break
          entry.append(tok)
        if len(entry[0]) != 1 or len(entry) < 2:
          raise AssetError(f"{path}:{i}: expected 'CHARACTER RRGGBB [black|white]'")
        if entry[1] == "none":
          colors[entry[0]] = None
          mono_colors[entry[0]] = False
        else:
          try:
            value = int(entry[1], 16)
          except ValueError:
            raise AssetError(f"{path}:{i}: '{entry[1]}' is not RRGGBB "
                             "or 'none'") from None
          idx = nearest((value >> 16 & 255, value >> 8 & 255, value & 255))
          colors[entry[0]] = idx
          if len(entry) >= 3:
            if entry[2] not in ("black", "white"):
              raise AssetError(f"{path}:{i}: expected 'black' or 'white', "
                               f"got '{entry[2]}'")
            mono_colors[entry[0]] = entry[2] == "black"
          else:
            mono_colors[entry[0]] = mono_threshold(idx)
      continue
    if key == "mono":
      try:
        name = words[1]
        width, height = (int(n) for n in words[2].lower().split("x"))
      except (IndexError, ValueError):
        raise AssetError(f"{where}: expected 'mono NAME WIDTHxHEIGHT'") from None
      target = by_name.get(name)
      if target is None or target.kind != "icon":
        raise AssetError(f"{where}: no icon '{name}' defined before mono")
      if (width, height) != (target.width, target.height):
        raise AssetError(f"{where}: mono {name} is {width}x{height}, "
                         f"not {target.width}x{target.height}")
      mrows = []
      for _ in range(height):
        if i >= len(lines):
          raise AssetError(f"{where}: the file ends inside mono {name}")
        row = lines[i].rstrip("\n")
        i += 1
        if len(row) != width:
          raise AssetError(f"{path}:{i}: mono {name}: this row is {len(row)} "
                           f"wide, not {width}")
        unknown = sorted(set(row) - set(".#w"))
        if unknown:
          raise AssetError(f"{path}:{i}: mono {name}: expected '.', 'w' or "
                           f"'#', got {' '.join(repr(c) for c in unknown)}")
        mrows.append([c == "#" for c in row])
      target.mono_rows = mrows
      continue
    if key not in ("icon", "cursor", "pattern"):
      raise AssetError(f"{where}: unexpected '{key}'")
    try:
      name = words[1]
      width, height = (int(n) for n in words[2].lower().split("x"))
    except (IndexError, ValueError):
      raise AssetError(f"{where}: expected '{key} NAME WIDTHxHEIGHT'") from None
    image = Image(key, name, width, height)
    if key == "cursor":
      if (width, height) != (16, 16):
        raise AssetError(f"{where}: a cursor is 16x16")
      if len(words) >= 6 and words[3] == "hot":
        image.hot = (int(words[4]), int(words[5]))
      table = {"#": 255, "w": 0, ".": None}
      mtable = {"#": True, "w": False, ".": False}
    else:
      table = colors
      mtable = mono_colors
    for _ in range(height):
      if i >= len(lines):
        raise AssetError(f"{where}: the file ends inside {key} {name}")
      row = lines[i].rstrip("\n")
      i += 1
      if len(row) != width:
        raise AssetError(f"{path}:{i}: {key} {name}: this row is {len(row)} "
                         f"wide, not {width}")
      unknown = sorted(set(row) - set(table))
      if unknown:
        raise AssetError(f"{path}:{i}: {key} {name}: no color is given for "
                         f"{' '.join(repr(c) for c in unknown)}")
      values = [table[c] for c in row]
      if key == "pattern" and None in values:
        raise AssetError(f"{path}:{i}: a pattern cannot be see-through")
      image.rows.append(values)
      image.mono_rows.append([mtable[c] for c in row])
    images.append(image)
    by_name[name] = image
  return images


def load(paths: list[str]) -> tuple[list[Font], list[Image]]:
  fonts, images = [], []
  for name in paths:
    path = pathlib.Path(name)
    if path.suffix == ".sfont":
      fonts.append(parse_font(path))
    elif path.suffix == ".sicon":
      images += parse_icons(path)
    else:
      raise AssetError(f"{path}: expected a .sfont or a .sicon file")
  seen = set()
  for item in fonts + images:
    if item.name in seen:
      raise AssetError(f"'{item.name}' is defined twice")
    seen.add(item.name)
  return fonts, images


# ---- Specimens ------------------------------------------------------------


class Canvas:
  """A picture to draw on and save as a PNG file."""

  def __init__(self, width: int, height: int,
               fill: tuple[int, int, int]) -> None:
    self.width = width
    self.height = height
    self.pixels = [list(fill) * width for _ in range(height)]

  def put(self, x: int, y: int, rgb: tuple[int, int, int]) -> None:
    if 0 <= x < self.width and 0 <= y < self.height:
      self.pixels[y][3 * x:3 * x + 3] = rgb

  def block(self, x: int, y: int, size: int,
            rgb: tuple[int, int, int]) -> None:
    for dy in range(size):
      for dx in range(size):
        self.put(x + dx, y + dy, rgb)

  def rect(self, x: int, y: int, w: int, h: int,
           rgb: tuple[int, int, int]) -> None:
    for yy in range(y, y + h):
      for xx in range(x, x + w):
        self.put(xx, yy, rgb)

  def text(self, font: Font, x: int, y: int, text: str, scale: int = 1,
           rgb: tuple[int, int, int] = (0, 0, 0)) -> int:
    """Draws text with its top-left corner at (x, y); returns the new x."""
    for ch in text:
      rows, advance = font.glyph(ord(ch))
      for gy, row in enumerate(rows):
        for gx, ink in enumerate(row):
          if ink:
            self.block(x + gx * scale, y + gy * scale, scale, rgb)
      x += advance * scale
    return x

  def save(self, path: str) -> None:
    raw = b"".join(b"\0" + bytes(row) for row in self.pixels)

    def chunk(kind: bytes, data: bytes) -> bytes:
      body = kind + data
      return (struct.pack(">I", len(data)) + body
              + struct.pack(">I", zlib.crc32(body)))

    header = struct.pack(">IIBBBBB", self.width, self.height, 8, 2, 0, 0, 0)
    pathlib.Path(path).write_bytes(
        b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header)
        + chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))


def font_specimen(font: Font) -> Canvas:
  """Sample text at actual size and enlarged, and the font's own repertoire."""
  extra = "".join(chr(c) for c in sorted(font.glyphs) if c > 0x7E)
  lines = list(SPECIMEN_LINES) + ([extra] if extra else [])
  big = 4
  line = font.height + 3
  width = max(font.measure(t) for t in lines) * big + 24
  height = 12 + len(lines) * line + 12 + len(lines) * (line * big) + 12
  canvas = Canvas(max(width, 400), height, (255, 255, 255))
  y = 8
  for t in lines:
    canvas.text(font, 10, y, t)
    y += line
  y += 8
  canvas.rect(0, y - 4, canvas.width, 1, (200, 200, 200))
  for t in lines:
    # Faint lines at the baseline and the top of the cell.
    canvas.rect(0, y + font.ascent * big, canvas.width, 1, (255, 200, 200))
    canvas.text(font, 10, y, t, big)
    y += line * big
  return canvas


def draw_image(canvas: Canvas, image: Image, x: int, y: int, scale: int,
               mono: bool) -> None:
  for iy, row in enumerate(image.rows):
    mrow = image.mono_rows[iy]
    for ix, index in enumerate(row):
      if index is None:
        continue
      if mono:
        rgb = (0, 0, 0) if mrow[ix] else (255, 255, 255)
      else:
        rgb = PALETTE[index]
      canvas.block(x + ix * scale, y + iy * scale, scale, rgb)


def image_specimen(images: list[Image], label_font: Font | None) -> Canvas:
  """Each image four ways: actual size on gray and white, 1-bit, enlarged."""
  big = 4
  label_h = (label_font.height + 2) if label_font else 0
  cell_w = max(max(im.width for im in images) * big + 16, 150)
  per_row = max(1, 1200 // cell_w)
  row_heights = []
  for start in range(0, len(images), per_row):
    tallest = max(im.height for im in images[start:start + per_row])
    row_heights.append(tallest * big + tallest + 28 + label_h)
  canvas = Canvas(cell_w * min(per_row, len(images)), sum(row_heights),
                  (221, 221, 221))
  y = 0
  for n, start in enumerate(range(0, len(images), per_row)):
    for col, im in enumerate(images[start:start + per_row]):
      x = col * cell_w + 8
      top = y + 6
      if label_font:
        canvas.text(label_font, x, top, f"{im.name} {im.width}x{im.height}")
        top += label_h
      # Actual size: on the gray desktop, on white, and as a 1-bit screen
      # shows it (also on white).
      draw_image(canvas, im, x, top, 1, False)
      canvas.rect(x + im.width + 6, top - 2, im.width + 4, im.height + 4,
                  (255, 255, 255))
      draw_image(canvas, im, x + im.width + 8, top, 1, False)
      canvas.rect(x + 2 * im.width + 14, top - 2, im.width + 4,
                  im.height + 4, (255, 255, 255))
      draw_image(canvas, im, x + 2 * im.width + 16, top, 1, True)
      draw_image(canvas, im, x, top + im.height + 8, big, False)
    y += row_heights[n]
  return canvas


def specimen(out: str, fonts: list[Font], images: list[Image]) -> None:
  parts = [font_specimen(f) for f in fonts]
  if images:
    parts.append(image_specimen(images, fonts[0] if fonts else None))
  if not parts:
    raise AssetError("nothing to draw")
  width = max(p.width for p in parts)
  total = Canvas(width, sum(p.height for p in parts) + 4 * (len(parts) - 1),
                 (255, 255, 255))
  y = 0
  for p in parts:
    for py in range(p.height):
      total.pixels[y + py][:3 * p.width] = p.pixels[py]
    y += p.height + 4
  total.save(out)


# ---- C output -------------------------------------------------------------


def c_ident(name: str) -> str:
  return "".join(c if c.isalnum() else "_" for c in name)


def emit_font(font: Font, out: list[str]) -> None:
  ident = c_ident(font.name)
  codes = sorted(font.glyphs)
  rows_out = []
  glyphs_out = []
  for code in codes:
    rows, advance = font.glyphs[code]
    width = len(rows[0])
    glyphs_out.append(
        f"  {{ 0x{code:04X}, {width}, {advance}, {len(rows_out)} }},")
    for row in rows:
      bits = 0
      for x, ink in enumerate(row):
        if ink:
          bits |= 0x8000 >> x
      rows_out.append(bits)
  out.append(f"static const uint16_t {ident}_rows[] = {{")
  for start in range(0, len(rows_out), 8):
    chunk = ", ".join(f"0x{v:04X}" for v in rows_out[start:start + 8])
    out.append(f"  {chunk},")
  out.append("};")
  out.append(f"static const S8Glyph {ident}_glyphs[] = {{")
  out += glyphs_out
  out.append("};")
  ascii_index = []
  for code in range(0x20, 0x80):
    ascii_index.append(codes.index(code) if code in font.glyphs else 0xFFFF)
  out.append(f"const S8Font s8_font_{ident} = {{")
  out.append(f"  \"{font.name}\", {font.ascent}, {font.descent}, "
             f"{font.space}, {font.spacing}, {len(codes)},")
  out.append(f"  {ident}_glyphs, {ident}_rows,")
  out.append("  { " + ", ".join(str(v) for v in ascii_index) + " },")
  out.append("};")
  out.append("")


def emit_image(image: Image, out: list[str]) -> None:
  ident = c_ident(image.name)
  if image.kind == "cursor":
    data, mask = [], []
    for row in image.rows:
      d = m = 0
      for x, index in enumerate(row):
        if index is not None:
          m |= 0x8000 >> x
          if index == 255:
            d |= 0x8000 >> x
      data.append(d)
      mask.append(m)
    out.append(f"const S8Cursor s8_cursor_{ident} = {{")
    out.append(f"  {image.hot[0]}, {image.hot[1]},")
    out.append("  { " + ", ".join(f"0x{v:04X}" for v in data) + " },")
    out.append("  { " + ", ".join(f"0x{v:04X}" for v in mask) + " },")
    out.append("};")
    out.append("")
    return
  out.append(f"static const uint8_t {ident}_pixels[] = {{")
  for row in image.rows:
    out.append("  " + ",".join(str(0 if v is None else v) for v in row) + ",")
  out.append("};")
  if image.kind == "pattern":
    out.append(f"const S8Pattern s8_pattern_{ident} = "
               f"{{ {image.width}, {image.height}, {ident}_pixels }};")
    out.append("")
    return
  stride = (image.width + 7) // 8
  out.append(f"static const uint8_t {ident}_mask[] = {{")
  for row in image.rows:
    packed = bytearray(stride)
    for x, index in enumerate(row):
      if index is not None:
        packed[x // 8] |= 0x80 >> (x % 8)
    out.append("  " + ",".join(f"0x{v:02X}" for v in packed) + ",")
  out.append("};")
  out.append(f"static const uint8_t {ident}_mono[] = {{")
  for row, mrow in zip(image.rows, image.mono_rows):
    packed = bytearray(stride)
    for x, (index, ink) in enumerate(zip(row, mrow)):
      if index is not None and ink:
        packed[x // 8] |= 0x80 >> (x % 8)
    out.append("  " + ",".join(f"0x{v:02X}" for v in packed) + ",")
  out.append("};")
  out.append(f"const S8Icon s8_icon_{ident} = {{ {image.width}, "
             f"{image.height}, {ident}_pixels, {ident}_mask, {ident}_mono }};")
  out.append("")


def emit_c(c_path: str, h_path: str, fonts: list[Font],
           images: list[Image]) -> None:
  source = ["/* Made by tools/mkassets.py from fonts/ and icons/. */",
            "#include \"s8/gfx.h\"", ""]
  header = ["/* Made by tools/mkassets.py from fonts/ and icons/. */",
            "#ifndef S8_ASSETS_H", "#define S8_ASSETS_H", "",
            "#include \"s8/gfx.h\"", ""]
  for font in fonts:
    emit_font(font, source)
    header.append(f"extern const S8Font s8_font_{c_ident(font.name)};")
  kinds = {"icon": "S8Icon s8_icon_", "cursor": "S8Cursor s8_cursor_",
           "pattern": "S8Pattern s8_pattern_"}
  for image in images:
    emit_image(image, source)
    header.append(f"extern const {kinds[image.kind]}{c_ident(image.name)};")
  # Icons by name, for code that is told which one to use at run time.
  icons = sorted((im for im in images if im.kind == "icon"),
                 key=lambda im: im.name)
  source.append("const S8NamedIcon s8_icons[] = {")
  for image in icons:
    source.append(f"  {{ \"{image.name}\", &s8_icon_{c_ident(image.name)} }},")
  source.append("  { 0, 0 },")
  source.append("};")
  header += ["extern const S8NamedIcon s8_icons[];", "", "#endif"]
  pathlib.Path(c_path).write_text("\n".join(source) + "\n")
  pathlib.Path(h_path).write_text("\n".join(header) + "\n")


def main(argv: list[str]) -> int:
  if len(argv) < 2 or argv[0] not in ("check", "specimen", "c"):
    print(__doc__, file=sys.stderr)
    return 2
  command = argv[0]
  try:
    if command == "check":
      fonts, images = load(argv[1:])
      for font in fonts:
        missing = [chr(c) for c in range(0x21, 0x7F) if c not in font.glyphs]
        note = f", missing: {' '.join(missing)}" if missing else ""
        print(f"font {font.name}: {len(font.glyphs)} glyphs, "
              f"{font.height} rows{note}")
      for image in images:
        print(f"{image.kind} {image.name}: {image.width}x{image.height}")
    elif command == "specimen":
      fonts, images = load(argv[2:])
      specimen(argv[1], fonts, images)
      print(f"wrote {argv[1]}")
    else:
      if len(argv) < 3:
        print(__doc__, file=sys.stderr)
        return 2
      fonts, images = load(argv[3:])
      emit_c(argv[1], argv[2], fonts, images)
  except AssetError as e:
    print(f"mkassets: {e}", file=sys.stderr)
    return 1
  return 0


if __name__ == "__main__":
  sys.exit(main(sys.argv[1:]))
