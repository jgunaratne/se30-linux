#!/usr/bin/env python3
"""Tests Classic Mac OS binary & API compatibility and the Classic control panel.

  test/system8_classic_test.py

Builds System 8 for the host (with ASan/UBSan when supported) and exercises:
  1. Finder recognition & Get Info of genuine 68000 MacBinary II APPL binaries
     (Classic Sketch and Mac Info 68k)
  2. Launching multiple 68000 Mac OS apps simultaneously in isolated processes,
     QuickDraw rendering, menus, alerts, Control Manager buttons, and shared
     clipboard (ZeroScrap / PutScrap)
  3. The Classic control panel: live running-app list, Quit Classic Apps button,
     changing guest memory & Gestalt system version (verified via Mac Info 68k),
     toggling Mac OS compatibility Off (immediately quitting running Classic
     apps and refusing Finder launches with an alert) and back On
  4. Persistence of the Off setting across a window server restart
  5. AppleDouble (._<name>) and raw Resource Fork binary container loading
  6. Native C Mac OS Toolbox API compatibility (compiling and running a C
     program against system8/include/macos/MacToolbox.h + libmacos.a)
  7. Rendering on a 512x342 1-bit SE/30 screen
"""

import os
import pathlib
import struct
import subprocess
import sys
import tempfile
import time

import emulators
import system8

PROJ = emulators.PROJ
LOGS = emulators.LOGS
TROUBLE = (RuntimeError, LookupError, TimeoutError, OSError, TypeError,
           StopIteration, subprocess.SubprocessError)


def wait_for(what, timeout: float = 10):
  deadline = time.time() + timeout
  while True:
    result = what()
    if result or time.time() > deadline:
      return result
    time.sleep(0.2)


def build() -> tuple[pathlib.Path, pathlib.Path, pathlib.Path, bool]:
  script = str(PROJ / "scripts/build-system8.sh")
  checked = subprocess.run([script, "host"], env=dict(os.environ, SAN="1"),
                           capture_output=True, check=False).returncode == 0
  if not checked:
    plain = {k: v for k, v in os.environ.items() if k != "SAN"}
    subprocess.run([script, "host"], env=plain, check=True,
                   stdout=subprocess.DEVNULL)
  kind = "host-san" if checked else "host"
  return (PROJ / f"build/system8/{kind}",
          PROJ / f"build/system8/{kind}/bin",
          PROJ / f"build/system8/volume-{kind}", checked)


def classic_status(s8: system8.HostSystem8) -> dict[str, str]:
  return system8.fields(s8.ctl("classic"))


def build_c_api_app(obj_dir: pathlib.Path, out_bin: pathlib.Path,
                    checked: bool) -> None:
  """Compiles a native C Classic Mac OS Toolbox API app against libmacos.a."""
  src = out_bin.with_suffix(".c")
  src.write_text(r'''
#include <stdio.h>
#include <string.h>
#include "macos/MacToolbox.h"

int main(void) {
  Rect r;
  WindowPtr w;
  MenuHandle mh;
  EventRecord ev;
  int32_t ver = 0;
  char msg[64];
  Str255 title, mtitle, mitems;

  MacToolboxInitApp("CarbonSample", "classic_app");
  InitGraf(&qd.thePort);
  InitFonts();
  InitWindows();
  InitMenus();
  InitDialogs(nil);

  strcpy((char *)mtitle + 1, "File"); mtitle[0] = 4;
  strcpy((char *)mitems + 1, "Quit/Q"); mitems[0] = 6;
  mh = NewMenu(129, mtitle);
  AppendMenu(mh, mitems);
  InsertMenu(mh, 0);
  DrawMenuBar();

  SetRect(&r, 60, 60, 300, 180);
  strcpy((char *)title + 1, "Carbon API Test"); title[0] = 15;
  w = NewWindow(nil, &r, title, true, documentProc, (WindowPtr)-1, true, 0);
  SetPort(w);

  Gestalt(0x73797376u /* 'sysv' */, &ver);
  snprintf(msg, sizeof(msg), "CarbonAPI sysv=0x%04x", (unsigned)ver);
  ZeroScrap();
  PutScrap((int32_t)strlen(msg), 0x54455854u /* 'TEXT' */, msg);

  for (;;) {
    if (!WaitNextEvent(everyEvent, &ev, 20, nil))
      continue;
    if (ev.what == updateEvt) {
      Rect box;
      BeginUpdate(w);
      SetRect(&box, 12, 12, 220, 100);
      ForeColor(blueColor);
      FrameRoundRect(&box, 12, 12);
      MoveTo(24, 52);
      ForeColor(blackColor);
      DrawText(msg, 0, (int16_t)strlen(msg));
      EndUpdate(w);
    } else if (ev.what == mouseDown) {
      WindowPtr hit = nil;
      int16_t part = FindWindow(ev.where, &hit);
      if (part == inMenuBar) {
        if ((MenuSelect(ev.where) & 0xFFFF) == 1)
          break;
      } else if (part == inGoAway && TrackGoAway(hit, ev.where)) {
        break;
      }
    }
  }
  DisposeWindow(w);
  ExitToShell();
  return 0;
}
''')
  cmd = ["gcc", "-O1", "-std=gnu11", "-Wall", "-Wextra",
         f"-I{PROJ}/system8/include", f"-I{obj_dir}/gen"]
  if checked:
    cmd += ["-fsanitize=address,undefined"]
  cmd += [str(src), str(obj_dir / "libmacos.a"), str(obj_dir / "libs8.a"),
          "-o", str(out_bin)]
  subprocess.run(cmd, check=True)


def make_appledouble_and_raw(macbin_path: pathlib.Path,
                             dest_dir: pathlib.Path) -> tuple[pathlib.Path, pathlib.Path]:
  """Extracts Resource Fork from a MacBinary file into AppleDouble & raw forms."""
  raw = macbin_path.read_bytes()
  dlen, rlen = struct.unpack_from(">II", raw, 83)
  doff = 128
  roff = doff + ((dlen + 127) & ~127)
  rsrc = raw[roff:roff + rlen]
  ftype = raw[65:69]
  creator = raw[69:73]

  # AppleDouble: empty data file "AD Sketch" + sidecar "._AD Sketch".
  ad_file = dest_dir / "AD Sketch"
  ad_file.write_bytes(b"")
  finfo = ftype + creator + bytes(24)
  off_finfo = 26 + 2 * 12
  off_rsrc = off_finfo + len(finfo)
  ad = (struct.pack(">II16sH", 0x00051607, 0x00020000, bytes(16), 2) +
        struct.pack(">III", 9, off_finfo, len(finfo)) +
        struct.pack(">III", 2, off_rsrc, len(rsrc)) +
        finfo + rsrc)
  (dest_dir / "._AD Sketch").write_bytes(ad)

  # Raw standalone resource fork file.
  raw_file = dest_dir / "Raw Sketch.rsrc"
  raw_file.write_bytes(rsrc)
  return ad_file, raw_file


def read_clipboard_via_simpletext(s8: system8.HostSystem8,
                                  root: pathlib.Path, tag: str) -> str:
  """Pastes the System 8 clipboard into a fresh SimpleText file and reads it."""
  s8.choose("(programs)", "Finder")
  s8.choose("Help", "About System 8")
  wait_for(lambda: s8.app("SimpleText") and s8.window("Read Me"))
  s8.sync()
  s8.key("cmd+n")
  s8.key("cmd+v")
  s8.key("cmd+s")
  s8.type(tag)
  s8.key("return")
  out = root / "Documents" / tag
  text = out.read_text() if out.exists() else ""
  s8.key("cmd+q")
  wait_for(lambda: s8.app("SimpleText") is None)
  s8.sync()
  return text


def run_classic_checks(s8: system8.HostSystem8, obj_dir: pathlib.Path,
                       checked: bool, checks: emulators.Checks) -> None:
  root = s8.root
  classic_dir = root / "Applications/Classic Applications"
  s8.wait_until_up()

  # 1. Open Macintosh HD -> Applications -> Classic Applications.
  s8.click(*s8.desktop_icon(0), times=2)
  disk = s8.window("Macintosh HD")
  s8.click(*s8.icon_in(disk, system8.shown_names(root), "Applications"),
           times=2)
  apps_win = s8.window("Applications")
  s8.click(*s8.icon_in(apps_win, system8.shown_names(root / "Applications"),
                       "Classic Applications"), times=2)
  cwin = s8.window("Classic Applications")
  checks.record("Classic Applications folder contains 68000 MacBinary apps",
                cwin is not None and
                (classic_dir / "Classic Sketch").exists() and
                (classic_dir / "Mac Info 68k").exists())
  if not cwin:
    return

  # Verify Get Info identifies Classic Mac OS application & creator.
  s8.click(*s8.icon_in(cwin, system8.shown_names(classic_dir),
                       "Classic Sketch"))
  s8.choose("File", "Get Info")
  info_w = s8.window("Classic Sketch Info")
  checks.record("Finder Get Info recognizes 68k MacBinary APPL",
                info_w is not None)
  if info_w:
    s8.key("cmd+w")

  # 2. Launch Classic Sketch (genuine 68000 MacBinary II app) from Finder!
  s8.click(*s8.icon_in(cwin, system8.shown_names(classic_dir),
                       "Classic Sketch"), times=2)
  sketch_w = wait_for(lambda: s8.window("Classic Sketch"))
  s8.sync()
  sketch_app = s8.app("Classic Sketch")
  titles = s8.menu_titles()
  checks.record("68000 MacBinary 'Classic Sketch' launches with Platinum window and menus",
                sketch_w is not None and sketch_app is not None and
                sketch_app.get("classic") == "1" and
                titles[1:4] == ["File", "Tools", "Color"],
                f"menus={titles}")
  if not sketch_w:
    return

  # Verify QuickDraw actually drew colors/shapes, and clicking draws a new shape.
  at = system8.pair(sketch_w["at"])
  size = system8.pair(sketch_w["size"], "x")
  before_px = s8.pixels(at, size)
  s8.click(at[0] + 160, at[1] + 150)
  after_px = s8.pixels(at, size)
  checks.record("68000 QuickDraw renders and responds to clicks in canvas",
                len(set(before_px)) >= 4 and after_px != before_px,
                f"{len(set(before_px))} distinct shades before click")

  # Open File > About Classic Sketch (exercises Gestalt, Pack7, ParamText, NoteAlert).
  s8.choose("File", "About Classic Sketch")
  alert = wait_for(lambda: next((w for w in s8.windows() if w["kind"] == "alert"), None))
  s8.key("return")
  checks.record("68000 app About dialog works via Gestalt, ParamText and NoteAlert",
                alert is not None and
                wait_for(lambda: not any(w["kind"] == "alert" for w in s8.windows())))

  # 3. Launch second 68000 app 'Mac Info 68k' simultaneously!
  s8.choose("(programs)", "Finder")
  cwin = s8.window("Classic Applications")
  s8.click(*s8.icon_in(cwin, system8.shown_names(classic_dir),
                       "Mac Info 68k"), times=2)
  info68_w = wait_for(lambda: s8.window("Mac Info 68k"))
  s8.sync()
  info68_app = s8.app("Mac Info 68k")
  st = classic_status(s8)
  checks.record("two 68000 Mac apps run simultaneously in separate Linux processes",
                info68_w is not None and info68_app is not None and
                sketch_app["pid"] != info68_app["pid"] and
                st["running"] == "2",
                f"pids={sketch_app['pid']},{info68_app['pid']} running={st['running']}")

  # Click Control Manager pushbutton "Copy to Clipboard" at (14..162, 154..176).
  s8.shot(LOGS / "system8-classic-apps.png")
  iat = system8.pair(info68_w["at"])
  s8.click(iat[0] + 80, iat[1] + 165)
  clip = read_clipboard_via_simpletext(s8, root, "Clip1")
  checks.record("68000 Control Manager button + ZeroScrap/PutScrap copy Gestalt report",
                "MacInfo68k sysv=0x0755 ram=1024K" in clip, repr(clip))

  # 4. Open Classic control panel from the Apple menu!
  s8.choose("(system)", "Classic")
  cp = wait_for(lambda: s8.window("Classic"))
  s8.sync()
  checks.record("Classic control panel opens from system menu",
                cp is not None and cp["front"] == "1")
  if not cp:
    return
  cpat = system8.pair(cp["at"])
  s8.shot(LOGS / "system8-classic-running.png")

  # Click "Quit Classic Apps" button: rect (340 - 16 - 132, 252, 132, 20) = (192..324, 252..272).
  s8.click(cpat[0] + 258, cpat[1] + 262)
  stopped = wait_for(lambda: classic_status(s8)["running"] == "0")
  checks.record("'Quit Classic Apps' button cleanly stops all running 68k apps",
                bool(stopped) and s8.app("Classic Sketch") is None and
                s8.app("Mac Info 68k") is None and
                classic_status(s8)["enabled"] == "1")

  # 5. Change Memory to 2 MB (rad_mem[2] at x=16+192=208, y=106) and System to Mac OS 8.0 (rad_ver[2] at x=16+208=224, y=152).
  s8.click(cpat[0] + 224, cpat[1] + 115)
  s8.click(cpat[0] + 240, cpat[1] + 161)
  st = classic_status(s8)
  prefs = (root / "System Folder/Preferences/Classic").read_text()
  checks.record("Classic control panel updates memory (2 MB) and Gestalt version (Mac OS 8.0)",
                st["mem_kb"] == "2048" and st["sys_ver"] == "0x0800" and
                "mem_kb=2048" in prefs and "sys_ver=0x0800" in prefs,
                f"state={st}")

  # Relaunch Mac Info 68k and verify 68000 binary sees the new Gestalt values!
  s8.choose("(programs)", "Finder")
  cwin = s8.window("Classic Applications")
  s8.click(*s8.icon_in(cwin, system8.shown_names(classic_dir),
                       "Mac Info 68k"), times=2)
  info68_w = wait_for(lambda: s8.window("Mac Info 68k"))
  s8.sync()
  s8.choose("File", "Copy Info")
  clip2 = read_clipboard_via_simpletext(s8, root, "Clip2")
  checks.record("68000 binary observes updated Gestalt sysv=0x0800 and ram=2048K",
                "MacInfo68k sysv=0x0800 ram=2048K" in clip2, repr(clip2))

  # 6. Turn Mac OS compatibility OFF in the Classic control panel!
  s8.choose("(programs)", "Classic")
  cp = s8.window("Classic")
  cpat = system8.pair(cp["at"])
  # Enable checkbox is at (16, 54, 308, 18).
  s8.click(cpat[0] + 30, cpat[1] + 63)
  st = classic_status(s8)
  quit_on_off = wait_for(lambda: s8.app("Mac Info 68k") is None and
                         classic_status(s8)["running"] == "0")
  s8.shot(LOGS / "system8-classic-off.png")
  checks.record("turning Classic OFF quits running 68k apps and saves enabled=0",
                st["enabled"] == "0" and bool(quit_on_off) and
                "enabled=0" in (root / "System Folder/Preferences/Classic").read_text())

  # Try opening Classic Sketch from Finder while OFF -> caution alert, not launched.
  s8.choose("(programs)", "Finder")
  cwin = s8.window("Classic Applications")
  s8.click(*s8.icon_in(cwin, system8.shown_names(classic_dir),
                       "Classic Sketch"), times=2)
  blocked = wait_for(lambda: next((w for w in s8.windows() if w["kind"] == "alert"), None))
  s8.key("return")
  checks.record("opening a 68k app while Classic is OFF shows alert and refuses launch",
                blocked is not None and s8.app("Classic Sketch") is None)

  # 7. Turn Classic back ON in the Classic control panel -> launching works again!
  s8.choose("(programs)", "Classic")
  cp = s8.window("Classic")
  cpat = system8.pair(cp["at"])
  s8.click(cpat[0] + 30, cpat[1] + 63)
  st = classic_status(s8)
  s8.choose("(programs)", "Finder")
  cwin = s8.window("Classic Applications")
  s8.click(*s8.icon_in(cwin, system8.shown_names(classic_dir),
                       "Classic Sketch"), times=2)
  reopened = wait_for(lambda: s8.window("Classic Sketch"))
  checks.record("turning Classic back ON allows 68000 apps to open again",
                st["enabled"] == "1" and reopened is not None)
  if reopened:
    s8.choose("File", "Quit")
    wait_for(lambda: s8.app("Classic Sketch") is None)

  # 8. AppleDouble & raw Resource Fork container formats.
  ad_file, raw_file = make_appledouble_and_raw(
      classic_dir / "Classic Sketch", root / "Documents")
  child_env = dict(s8._env, S8_ROOT=str(root))
  for label, path in (("AppleDouble (._*)", ad_file),
                      ("raw Resource Fork", raw_file)):
    proc = subprocess.Popen(
        [str(root / "System Folder/Classic"), str(path)], env=child_env)
    w = wait_for(lambda: s8.window("Classic Sketch"))
    ok = w is not None
    if ok:
      s8.sync()
      s8.choose("File", "Quit")
      proc.wait(timeout=10)
    else:
      proc.kill()
    checks.record(f"Classic runner loads 68000 binary from {label} format", ok)

  # 9. Native C Mac OS Toolbox API compatibility (libmacos.a).
  c_app = root / "Applications/CarbonSample"
  build_c_api_app(obj_dir, c_app, checked)
  proc = subprocess.Popen([str(c_app)], env=child_env)
  cw = wait_for(lambda: s8.window("Carbon API Test"))
  c_ok = False
  if cw:
    s8.sync()
    c_app_info = s8.app("CarbonSample")
    c_ok = (c_app_info is not None and c_app_info.get("classic") == "1" and
            "File" in s8.menu_titles())
    s8.choose("File", "Quit")
    proc.wait(timeout=10)
  else:
    proc.kill()
  clip3 = read_clipboard_via_simpletext(s8, root, "Clip3")
  checks.record("native C Mac OS Toolbox API app (libmacos.a) runs and writes Gestalt scrap",
                c_ok and "CarbonAPI sysv=0x0800" in clip3, repr(clip3))

  # Verify native C Mac OS Toolbox API app also obeys Classic OFF!
  s8.ctl("classic off")
  s8.sync()
  proc = subprocess.Popen([str(c_app)], env=child_env)
  refused = wait_for(lambda: next((w for w in s8.windows() if w["kind"] == "alert"), None))
  if refused:
    s8.key("return")
  proc.wait(timeout=10)
  checks.record("native C Mac OS API app refuses to run when Classic is OFF",
                refused is not None and s8.window("Carbon API Test") is None)


def main() -> int:
  obj_dir, bin_dir, volume, checked = build()
  checks = emulators.Checks()

  print("Classic Mac OS compatibility (640x480, 256 colors):")
  with system8.HostSystem8("640x480x8", bin_dir, volume,
                           "system8-classic-color.log") as s8:
    try:
      run_classic_checks(s8, obj_dir, checked, checks)
    except TROUBLE as e:
      checks.record("Classic host test ran to completion", False,
                    str(e).splitlines()[0])
    found = s8.complaints()
    if checked:
      checks.record("sanitizers found no memory or UB issues in Classic",
                    not found, found[0] if found else "")

  print("Classic persistence across restart & 512x342 1-bit SE/30 screen:")
  with tempfile.TemporaryDirectory(prefix="system8-classic-persist-") as td:
    vol_copy = pathlib.Path(td) / "Macintosh HD"
    import shutil
    shutil.copytree(volume, vol_copy, symlinks=True)
    prefs_dir = vol_copy / "System Folder/Preferences"
    prefs_dir.mkdir(parents=True, exist_ok=True)
    (prefs_dir / "Classic").write_text("enabled=0\nmem_kb=512\nsys_ver=0x0710\n")

    with system8.HostSystem8("512x342x1", bin_dir, vol_copy,
                             "system8-classic-mono.log") as s8:
      try:
        s8.wait_until_up()
        st = classic_status(s8)
        checks.record("disabled Classic preference persists across server restart",
                      st["enabled"] == "0" and st["mem_kb"] == "512" and
                      st["sys_ver"] == "0x0710", str(st))
        s8.ctl("classic on 1024 0x0755")
        s8.choose("(system)", "Classic")
        cp = wait_for(lambda: s8.window("Classic"))
        s8.sync()
        colors = s8.census()
        checks.record("Classic control panel fits and renders in 1-bit on an SE/30 screen",
                      cp is not None and colors["colors"] == 2 and
                      system8.pair(cp["at"])[0] + system8.pair(cp["size"], "x")[0] <= 512)
        s8.shot(LOGS / "system8-classic-mono.png")
      except TROUBLE as e:
        checks.record("Classic mono/persistence test ran to completion", False,
                      str(e).splitlines()[0])
      found = s8.complaints()
      if checked:
        checks.record("sanitizers found no issues on 1-bit SE/30 run",
                      not found, found[0] if found else "")

  print(f"{checks.summary()}; pictures: {LOGS}/system8-classic-*.png")
  return 0 if checks.all_passed() else 1


if __name__ == "__main__":
  sys.exit(main())
