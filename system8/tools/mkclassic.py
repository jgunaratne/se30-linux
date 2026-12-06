#!/usr/bin/env python3
"""Builds genuine Motorola 68000 Classic Mac OS MacBinary II APPL binaries.

  mkclassic.py SPEC.json OUTPUT.bin [CC]

Compiles the freestanding 68000 C source named in SPEC.json into position-
independent 68000 machine code (CODE 1), generates a classic CODE 0 Jump Table
and all declared Macintosh resources (WIND, MBAR, MENU, ALRT, DITL, STR#, vers),
assembles an authentic Macintosh Resource Fork, and wraps it in a MacBinary II
file with type 'APPL' and valid CRC-16.
"""

import json
import pathlib
import shutil
import struct
import subprocess
import sys
import tempfile


def fourcc(s: str) -> bytes:
  b = s.encode("latin-1")
  assert len(b) == 4, f"fourcc must be 4 bytes: {s!r}"
  return b


def pstr(s: str) -> bytes:
  b = s.encode("latin-1")[:255]
  return bytes([len(b)]) + b


def macbinary_crc(data: bytes) -> int:
  crc = 0
  for byte in data:
    crc ^= byte << 8
    for _ in range(8):
      if crc & 0x8000:
        crc = ((crc << 1) ^ 0x1021) & 0xFFFF
      else:
        crc = (crc << 1) & 0xFFFF
  return crc


def build_code0() -> bytes:
  """CODE 0: header (above_a5, below_a5, jt_size, jt_offset) + 1 JT entry."""
  above_a5 = 40
  below_a5 = 256
  jt_size = 8
  jt_offset = 32
  # Unloaded Jump Table entry 0 -> offset 0 in CODE 1 via _LoadSeg (0xA9F0).
  jt = struct.pack(">HHHH", 0, 0x3F3C, 1, 0xA9F0)
  return struct.pack(">IIII", above_a5, below_a5, jt_size, jt_offset) + jt


def build_wind(w: dict) -> bytes:
  t, l, b, r = w["bounds"]
  return (struct.pack(">hhhhHHHI", t, l, b, r, w.get("proc", 0),
                      1 if w.get("visible", True) else 0,
                      1 if w.get("go_away", True) else 0,
                      w.get("refcon", 0))
          + pstr(w["title"]))


def build_mbar(ids: list[int]) -> bytes:
  return struct.pack(">H", len(ids)) + b"".join(
      struct.pack(">h", i) for i in ids)


def build_menu(m: dict) -> bytes:
  # MENU header: menuID(2), width(2), height(2), procID(2), pad(2), flags(4).
  out = bytearray(struct.pack(">hhhhhI", m["id"], 0, 0, 0, 0, 0xFFFFFFFF))
  title = m["title"]
  if title == "APPLE":
    out += b"\x01\x14"
  else:
    out += pstr(title)
  for item in m["items"]:
    text = item["text"]
    shortcut = ord(item["key"]) if item.get("key") else 0
    mark = item.get("mark", 0)
    style = item.get("style", 0)
    out += pstr(text) + bytes([0, shortcut, mark, style])
  out.append(0)
  return bytes(out)


def build_alrt(a: dict) -> bytes:
  t, l, b, r = a.get("bounds", [80, 100, 180, 400])
  return struct.pack(">hhhhhH", t, l, b, r, a["ditl"], 0x4444)


def build_ditl(items: list[dict]) -> bytes:
  out = bytearray(struct.pack(">H", len(items) - 1))
  for it in items:
    t, l, b, r = it.get("bounds", [0, 0, 20, 80])
    kind = {"button": 4, "checkbox": 5, "radio": 6, "text": 8,
            "edit": 16}.get(it["kind"], 8)
    data = it.get("text", "").encode("latin-1")[:255]
    out += struct.pack(">IhhhhBB", 0, t, l, b, r, kind, len(data))
    out += data
    if len(data) & 1:
      out.append(0)
  return bytes(out)


def build_str_list(strings: list[str]) -> bytes:
  return struct.pack(">H", len(strings)) + b"".join(pstr(s) for s in strings)


def build_vers(v: str) -> bytes:
  return bytes([1, 0, 0x80, 0, 0, 0]) + pstr(v) + pstr(v)


ICON_CLUT4 = {
    ".": None,  # transparent
    "w": 0,     # white
    "y": 1,     # yellow
    "o": 2,     # orange
    "r": 3,     # red
    "p": 4,     # magenta
    "v": 5,     # purple
    "b": 6,     # blue
    "c": 7,     # cyan
    "g": 8,     # green
    "G": 9,     # dark green
    "n": 10,    # brown
    "t": 11,    # tan
    "l": 12,    # light gray
    "m": 13,    # medium gray
    "d": 14,    # dark gray
    "#": 15,    # black
}


def build_icon_resources(creator: str, name: str,
                         rows: list[str]) -> list[tuple[str, int, str, bytes]]:
  """Builds authentic BNDL, FREF, ICN# (1-bpp + mask) and icl4 (4-bit color)."""
  assert len(rows) == 32 and all(len(r) == 32 for r in rows), "icon must be 32x32"
  mono = bytearray(128)
  mask = bytearray(128)
  icl4 = bytearray(512)
  for y, row in enumerate(rows):
    for x, ch in enumerate(row):
      idx = ICON_CLUT4[ch]
      bit = 0x80 >> (x & 7)
      if idx is not None:
        mask[y * 4 + (x >> 3)] |= bit
        if idx in (3, 5, 6, 9, 10, 14, 15):
          mono[y * 4 + (x >> 3)] |= bit
        val = idx
      else:
        val = 0
      if (x & 1) == 0:
        icl4[y * 16 + (x >> 1)] |= (val << 4)
      else:
        icl4[y * 16 + (x >> 1)] |= val

  # BNDL 128: owner(4), ownerID(2)=0, numTypes-1(2)=1,
  # 'ICN#' count-1(0) local(0)->res(128), 'FREF' count-1(0) local(0)->res(128).
  bndl = (fourcc(creator) + struct.pack(">HH", 0, 1) +
          fourcc("ICN#") + struct.pack(">HHH", 0, 0, 128) +
          fourcc("FREF") + struct.pack(">HHH", 0, 0, 128))
  fref = fourcc("APPL") + struct.pack(">HB", 0, 0)
  return [
      (creator, 0, "", pstr(name)),
      ("BNDL", 128, "", bndl),
      ("FREF", 128, "", fref),
      ("ICN#", 128, "", bytes(mono) + bytes(mask)),
      ("icl4", 128, "", bytes(icl4)),
  ]


def pack_resource_fork(resources: list[tuple[str, int, str, bytes]]) -> bytes:
  """Assembles an authentic Macintosh Resource Fork from (type, id, name, data)."""
  by_type: dict[str, list[tuple[int, str, bytes]]] = {}
  for rtype, rid, rname, payload in resources:
    by_type.setdefault(rtype, []).append((rid, rname, payload))

  data_off = 256
  data_buf = bytearray()
  name_buf = bytearray()
  type_list = bytearray()
  ref_lists = bytearray()

  types = sorted(by_type.keys())
  type_list += struct.pack(">H", len(types) - 1)
  ref_cursor = 2 + len(types) * 8

  for rtype in types:
    entries = sorted(by_type[rtype], key=lambda e: e[0])
    type_list += fourcc(rtype) + struct.pack(">HH", len(entries) - 1, ref_cursor)
    ref_cursor += len(entries) * 12
    for rid, rname, payload in entries:
      doff = len(data_buf)
      data_buf += struct.pack(">I", len(payload)) + payload
      if rname:
        noff = len(name_buf)
        name_buf += pstr(rname)
      else:
        noff = -1
      ref_lists += struct.pack(">hhBBBB I", rid, noff, 0,
                               (doff >> 16) & 0xFF, (doff >> 8) & 0xFF,
                               doff & 0xFF, 0)

  type_off = 28
  name_off = type_off + len(type_list) + len(ref_lists)
  res_map = (bytes(16) + bytes(4) + bytes(2) + bytes(2) +
             struct.pack(">HH", type_off, name_off) +
             bytes(type_list) + bytes(ref_lists) + bytes(name_buf))
  map_off = data_off + len(data_buf)
  header = struct.pack(">IIII", data_off, map_off, len(data_buf), len(res_map))
  header += bytes(data_off - len(header))
  return header + bytes(data_buf) + res_map


def pack_macbinary(name: str, ftype: str, creator: str,
                   data_fork: bytes, rsrc_fork: bytes) -> bytes:
  hdr = bytearray(128)
  nb = name.encode("latin-1")[:63]
  hdr[0] = 0
  hdr[1] = len(nb)
  hdr[2:2 + len(nb)] = nb
  hdr[65:69] = fourcc(ftype)
  hdr[69:73] = fourcc(creator)
  struct.pack_into(">II", hdr, 83, len(data_fork), len(rsrc_fork))
  hdr[122] = 129  # MacBinary II version
  hdr[123] = 129
  struct.pack_into(">H", hdr, 124, macbinary_crc(bytes(hdr[:124])))

  def pad(b: bytes) -> bytes:
    rem = len(b) & 127
    return b + (bytes(128 - rem) if rem else b"")

  return bytes(hdr) + pad(data_fork) + pad(rsrc_fork)


def compile_code1(src: pathlib.Path, cc: str) -> bytes:
  prefix = cc[:-3] if cc.endswith("gcc") else ""
  objcopy = shutil.which(prefix + "objcopy") or "m68k-linux-gnu-objcopy"
  nm = shutil.which(prefix + "nm") or "m68k-linux-gnu-nm"
  with tempfile.TemporaryDirectory() as td:
    tdp = pathlib.Path(td)
    ld = tdp / "code1.ld"
    elf = tdp / "code1.elf"
    raw = tdp / "code1.bin"
    ld.write_text("""
SECTIONS {
  . = 0;
  .text : {
    *(.text.start)
    *(.text*)
    *(.rodata*)
    *(.data*)
    *(.bss*)
    *(COMMON)
    . = ALIGN(4);
    _code1_end = .;
  }
}
""")
    cmd = [cc, "-m68000", "-mpcrel", "-O2", "-ffreestanding", "-nostdlib",
           "-fno-builtin", "-Wall", "-Wextra", "-I", str(src.parent),
           "-Wl,-T," + str(ld), str(src), "-o", str(elf)]
    r = subprocess.run(cmd, capture_output=True, text=True, check=False)
    if r.returncode:
      sys.stderr.write(r.stderr)
      sys.exit(r.returncode)
    subprocess.run([objcopy, "-O", "binary", str(elf), str(raw)], check=True)
    code = raw.read_bytes()
    # Pad to _code1_end so zero-initialized BSS lives inside CODE 1.
    out = subprocess.check_output([nm, str(elf)], text=True)
    end = len(code)
    for line in out.splitlines():
      parts = line.split()
      if len(parts) >= 3 and parts[2] == "_code1_end":
        end = int(parts[0], 16)
        break
    if len(code) < end:
      code += bytes(end - len(code))
    # Prepend classic 4-byte CODE segment header (first_jt_off=0, nentries=1).
    return struct.pack(">HH", 0, 1) + code


def main(argv: list[str]) -> int:
  if len(argv) < 2:
    print(__doc__, file=sys.stderr)
    return 2
  spec_path = pathlib.Path(argv[0])
  out_path = pathlib.Path(argv[1])
  cc = argv[2] if len(argv) >= 3 else "m68k-linux-gnu-gcc"
  spec = json.loads(spec_path.read_text())
  src = spec_path.parent / spec["source"]
  code1 = compile_code1(src, cc)

  resources: list[tuple[str, int, str, bytes]] = [
      ("CODE", 0, "", build_code0()),
      ("CODE", 1, "Main", code1),
  ]
  for w in spec.get("windows", []):
    resources.append(("WIND", w["id"], w.get("name", ""), build_wind(w)))
  for mb in spec.get("mbars", []):
    resources.append(("MBAR", mb["id"], "", build_mbar(mb["menus"])))
  for m in spec.get("menus", []):
    resources.append(("MENU", m["id"], "", build_menu(m)))
  for a in spec.get("alerts", []):
    resources.append(("ALRT", a["id"], "", build_alrt(a)))
  for d in spec.get("ditls", []):
    resources.append(("DITL", d["id"], "", build_ditl(d["items"])))
  for sl in spec.get("str_lists", []):
    resources.append(("STR#", sl["id"], "", build_str_list(sl["strings"])))
  if "version" in spec:
    resources.append(("vers", 1, "", build_vers(spec["version"])))
  if "icon" in spec:
    resources.extend(build_icon_resources(spec["creator"], spec["name"],
                                          spec["icon"]))

  rsrc = pack_resource_fork(resources)
  macbin = pack_macbinary(spec["name"], "APPL", spec["creator"], b"", rsrc)
  out_path.parent.mkdir(parents=True, exist_ok=True)
  out_path.write_bytes(macbin)
  return 0


if __name__ == "__main__":
  sys.exit(main(sys.argv[1:]))
