#!/usr/bin/env python3
"""Boots Linux in Basilisk II and uses its command line.

  test/basilisk_boot_test.py                  # Macintosh IIci (default)
  MACHINE=iici test/basilisk_boot_test.py     # Macintosh IIci (16 MB, 640x480)
  MACHINE=se30 test/basilisk_boot_test.py     # Macintosh SE/30 (8 MB, 512x342)

Basilisk II has no serial port a test could listen on, so this one watches
what a person would: the Mac's screen. It starts the emulator on an X server
of its own (Xvfb), with out/linux-basilisk.dsk (scripts/make-disk.sh
basilisk) in the floppy drive, takes pictures of the screen and reads the
text off them by comparing each character cell with the kernel's console
font. Keys are pressed with xdotool. It checks that

  * Linux comes up to a shell prompt, the kernel logs the emulated Mac model,
    and the start-up script reports the CPU the kernel found;
  * commands typed on the keyboard run, including one that needs the Shift
    key ("uname -m" answers m68k, "echo $((6*7))" answers 42);
  * Ethernet works, on the network Basilisk II makes up when started with
    "ether slirp": the kernel has an address from its DHCP server, its
    gateway answers a ping, a page comes back from a web server on the host,
    and Dropbear ssh runs a command on a host OpenSSH server (plus
    dropbearkey generates an Ed25519 key on NOMMU);
  * while nothing runs, the emulator leaves the host's CPU alone;
  * "poweroff" ends the emulator.

Then, if there is one, it puts the floppy for real Macs in the drive
(out/linux-se30.dsk) and checks that the boot loader reports the configured
Mac model and says that Basilisk II needs the other disk, instead of starting
a kernel that cannot run there.

Pictures of the screen are kept in build/logs (basilisk-<machine>-*.png).

From the environment: MACHINE (iici or se30, default iici), ROM (default
roms/basilisk/maciici.rom), BASILISK (default /usr/bin/BasiliskII-nojit) and
BOOT_TIMEOUT in seconds. Needs Xvfb, ImageMagick's import, and xdotool
(scripts/setup-host-tools.sh basilisk). Exit status is 0 only if every
check passed.
"""

from dataclasses import dataclass
import http.server
import os
import pathlib
import re
import subprocess
import sys
import threading
import time
from typing import Callable, Optional

import emulators

PROJ = emulators.PROJ
WORK = PROJ / "build/basilisk"
PROMPT = re.compile(r"^root@basilisk:\S*# ?$")
# Characters a US keyboard needs a name for, as X calls them.
KEY_NAMES = {
    " ": "space", "\n": "Return", "-": "minus", "/": "slash", ".": "period",
    "$": "dollar", "(": "parenleft", ")": "parenright", "*": "asterisk",
    ":": "colon", "|": "bar", "'": "apostrophe", "{": "braceleft",
    "}": "braceright", "+": "plus", "=": "equal", "@": "at",
    "_": "underscore", "&": "ampersand", ";": "semicolon",
}
KEY_HOLD = 0.06  # seconds a key stays down, and stays up before the next
IDLE_SECONDS = 3
IDLE_CPU_LIMIT = 0.5  # of one host CPU; busy, the emulator takes all of one
# The network Basilisk II makes up ("ether slirp"): what its DHCP server
# hands out, and its gateway, which is also the host's loopback interface.
GUEST_ADDRESS = "10.0.2.15"
GATEWAY = "10.0.2.2"
PAGE = "a page from the host"


@dataclass(frozen=True)
class Profile:
  """Basilisk II machine profile matching scripts/run-basilisk.sh."""

  name: str
  label: str
  model_id: int
  ram_mb: int
  width: int
  height: int
  font_file: str
  font_width: int
  font_height: int


PROFILES = {
    "iici": Profile(
        name="iici",
        label="Macintosh IIci",
        model_id=5,
        ram_mb=16,
        width=640,
        height=480,
        font_file="src/linux-mackerel/lib/fonts/font_8x16.c",
        font_width=8,
        font_height=16,
    ),
    "se30": Profile(
        name="se30",
        label="Macintosh SE/30",
        model_id=3,
        ram_mb=8,
        width=512,
        height=342,
        font_file="src/linux-mackerel/lib/fonts/font_6x11.c",
        font_width=6,
        font_height=11,
    ),
}


def read_font(path: pathlib.Path, height: int) -> dict[bytes, str]:
  """Reads one of the kernel's console fonts.

  Args:
    path: The font's C source, in lib/fonts of a kernel tree.
    height: The number of rows in a character: one byte each.

  Returns:
    The printable ASCII characters by their bitmaps.
  """
  rows = re.findall(r"^\s*0x([0-9a-fA-F]{2}),\s*/\*", path.read_text(),
                    flags=re.MULTILINE)
  data = bytes(int(row, 16) for row in rows)
  if len(data) != 256 * height:
    raise ValueError(f"{path}: {len(data)} bytes, not 256 x {height}")
  font = {}
  for code in range(0x20, 0x7F):
    font.setdefault(data[code * height:(code + 1) * height], chr(code))
  return font


class Page(http.server.BaseHTTPRequestHandler):
  """Serves PAGE at / and the test Dropbear client key at /id_dropbear."""

  dropbear_key: bytes = b""

  def do_GET(self) -> None:  # The name is http.server's.
    if self.path == "/id_dropbear":
      body = self.dropbear_key
      ctype = "application/octet-stream"
    else:
      body = (PAGE + "\n").encode()
      ctype = "text/plain"
    self.send_response(200)
    self.send_header("Content-Type", ctype)
    self.send_header("Content-Length", str(len(body)))
    self.end_headers()
    self.wfile.write(body)

  def log_message(self, *args) -> None:
    pass


class Basilisk:
  """Basilisk II on a private X server, with a disk in its floppy drive."""

  def __init__(self, profile: Profile, disk: pathlib.Path, rom: str,
               network: bool = False) -> None:
    self.profile = profile
    WORK.mkdir(parents=True, exist_ok=True)
    runtime = WORK / "run"
    runtime.mkdir(exist_ok=True)
    runtime.chmod(0o700)
    display = next(n for n in range(90, 200)
                   if not os.path.exists(f"/tmp/.X11-unix/X{n}"))
    # Nothing of the caller's desktop session, or the emulator's window
    # would open there.
    self.env = emulators.scrubbed_env(WORK / "home")
    self.env.update(DISPLAY=f":{display}", XDG_RUNTIME_DIR=str(runtime),
                    SDL_VIDEODRIVER="x11", GDK_BACKEND="x11",
                    NO_AT_BRIDGE="1", LANG="C.UTF-8")
    prefs = WORK / "prefs"
    prefs.write_text(
        f"rom {rom}\n"
        f"floppy {disk}\n"
        f"ramsize {profile.ram_mb * 1024 * 1024}\n"
        "cpu 3\n"
        "fpu true\n"
        f"modelid {profile.model_id}\n"
        f"screen win/{profile.width}/{profile.height}\n"
        "nogui true\n"
        "nosound true\n"
        "nocdrom true\n"
        "ignoresegv true\n"
        "frameskip 1\n"
        + ("ether slirp\n" if network else ""))
    self.log = open(emulators.LOGS / f"basilisk-{profile.name}.log", "w")
    # The X screen is as large as the Mac's, so the window covers it.
    self.xvfb = subprocess.Popen(
        ["Xvfb", f":{display}", "-screen", "0",
         f"{profile.width}x{profile.height}x24", "-nolisten", "tcp"],
        env=self.env, stdout=self.log, stderr=subprocess.STDOUT)
    deadline = time.monotonic() + 10
    while not os.path.exists(f"/tmp/.X11-unix/X{display}"):
      if time.monotonic() > deadline:
        raise TimeoutError("Xvfb did not start")
      time.sleep(0.1)
    binary = os.environ.get("BASILISK", "/usr/bin/BasiliskII-nojit")
    self.proc = subprocess.Popen(
        [binary, "--config", str(prefs)], env=self.env,
        stdin=subprocess.DEVNULL, stdout=self.log, stderr=subprocess.STDOUT)

  def pixels(self) -> bytes:
    """Returns the X screen, a byte per pixel: 0 is black, 255 white."""
    gray = subprocess.run(
        ["import", "-window", "root", "-depth", "8", "gray:-"],
        env=self.env, check=True, capture_output=True).stdout
    expected = self.profile.width * self.profile.height
    if len(gray) != expected:
      raise OSError(f"the screen dump has {len(gray)} bytes, not {expected}")
    return gray

  def text(self, font: dict[bytes, str], height: int,
           ink_is_white: bool, width: int = 8) -> list[str]:
    """Reads the text on the Mac's screen.

    Args:
      font: The characters by their bitmaps, from read_font().
      height: The height of a character in pixels.
      ink_is_white: Whether the text is white on black, not black on white.
      width: The width of a character in pixels (up to 8; stored in the high
        bits of each byte in the kernel's font tables).

    Returns:
      The lines of text, without trailing spaces. A cell that holds none of
      the font's characters reads as "~".
    """
    gray = self.pixels()
    w, h = self.profile.width, self.profile.height
    mask = (0xFF << (8 - width)) & 0xFF
    cur_rows = 1 if height < 10 else 2
    lines = []
    for top in range(0, h - height + 1, height):
      line = []
      for left in range(0, w - width + 1, width):
        cell = bytearray()
        for y in range(top, top + height):
          bits = 0
          for pixel in gray[y * w + left:y * w + left + width]:
            bits = bits << 1 | ((pixel > 127) == ink_is_white)
          cell.append(bits << (8 - width))
        char = font.get(bytes(cell))
        if char is None:
          # The console's underline cursor: the cell's bottom rows, inverted.
          for row in range(1, cur_rows + 1):
            cell[-row] ^= mask
          char = font.get(bytes(cell), "~")
        line.append(char)
      lines.append("".join(line).rstrip())
    return lines

  def wait_for(self, seen: Callable[[list[str]], bool], timeout: float,
               font: dict[bytes, str], height: Optional[int] = None,
               width: Optional[int] = None,
               ink_is_white: bool = True) -> list[str]:
    """Waits for the screen to show something.

    Args:
      seen: Takes the lines on the screen and says whether that is it.
      timeout: How long to wait, in seconds.
      font: As for text().
      height: Character height in pixels (defaults to profile console font).
      width: Character width in pixels (defaults to profile console font).
      ink_is_white: As for text().

    Returns:
      The lines on the screen when it did.

    Raises:
      TimeoutError: It did not, or the emulator went away.
    """
    fh = self.profile.font_height if height is None else height
    fw = self.profile.font_width if width is None else width
    deadline = time.monotonic() + timeout
    lines = []
    while time.monotonic() < deadline and self.proc.poll() is None:
      lines = self.text(font, fh, ink_is_white, fw)
      if seen(lines):
        return lines
      time.sleep(0.5)
    shown = "\n".join(line for line in lines if line)
    reason = ("the emulator ended" if self.proc.poll() is not None
              else f"not on the screen after {timeout:.0f}s")
    raise TimeoutError(f"{reason}. The screen:\n{shown}")

  def type(self, text: str) -> None:
    """Presses the keys for text, one after the other."""
    args = []
    for char in text:
      key = KEY_NAMES.get(char, char)
      args += ["keydown", key, "sleep", str(KEY_HOLD),
               "keyup", key, "sleep", str(KEY_HOLD)]
    # The pointer has to be over the window for it to get the keys.
    subprocess.run(["xdotool", "mousemove", str(self.profile.width // 2),
                    str(self.profile.height // 2)] + args,
                   env=self.env, check=True)

  def picture(self, name: str) -> pathlib.Path:
    """Saves the screen in build/logs as name.png, and returns the path."""
    png = emulators.LOGS / f"{name}.png"
    subprocess.run(["import", "-window", "root", str(png)], env=self.env,
                   check=True, capture_output=True)
    return png

  def cpu_seconds(self) -> float:
    """Returns the host CPU time the emulator has used so far."""
    fields = pathlib.Path(f"/proc/{self.proc.pid}/stat").read_text()
    # After the name, which may hold spaces: state, then numbered fields.
    fields = fields.rsplit(")", 1)[1].split()
    return (int(fields[11]) + int(fields[12])) / os.sysconf("SC_CLK_TCK")

  def wait_for_exit(self, timeout: float) -> Optional[int]:
    """Returns the emulator's exit status, or None if it is still there."""
    try:
      return self.proc.wait(timeout)
    except subprocess.TimeoutExpired:
      return None

  def stop(self) -> None:
    # Basilisk II ignores SIGTERM while the Mac is running.
    if self.proc.poll() is None:
      self.proc.kill()
    self.proc.wait()
    emulators.stop_process(self.xvfb)
    self.log.close()

  def __enter__(self) -> "Basilisk":
    return self

  def __exit__(self, *exc) -> None:
    self.stop()


def answered(command_output: str,
             whole_line: bool = True) -> Callable[[list[str]], bool]:
  """Returns a test for a screen with that output and a prompt after it.

  Args:
    command_output: What a command is expected to print.
    whole_line: Whether that is a line by itself, not part of one.
  """
  def seen(lines: list[str]) -> bool:
    shown = [line for line in lines if line]
    if not shown or not PROMPT.match(shown[-1].rstrip("~")):
      return False
    if whole_line:
      return command_output in shown[:-1]
    return any(command_output in line for line in shown[:-1])
  return seen


def network_test(checks: emulators.Checks, mac: "Basilisk",
                 font: dict[bytes, str]) -> None:
  """Uses the network from the shell."""
  # DHCP ran before the shell started; verify eth0 has the slirp lease.
  leased = False
  for _ in range(3):
    mac.type("ifconfig eth0\n")
    try:
      mac.wait_for(answered(f"inet addr:{GUEST_ADDRESS}", False), 6, font)
      leased = True
      break
    except TimeoutError:
      pass
  checks.record("Ethernet: an address from the emulator's DHCP server",
                leased, GUEST_ADDRESS if leased else "none")

  mac.type(f"ping -c 2 {GATEWAY}\n")
  mac.wait_for(answered("2 packets received", False), 20, font)
  checks.record("Ethernet: the gateway answers a ping", True,
                f"ping -c 2 {GATEWAY}: 2 packets received")

  with emulators.HostSshServer(f"basilisk-{mac.profile.name}-sshd.log") as ssh:
    Page.dropbear_key = ssh.client_dropbear_key
    server = http.server.HTTPServer(("127.0.0.1", 0), Page)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    try:
      port = server.server_address[1]
      mac.type(f"wget -q -O - http://{GATEWAY}:{port}/\n")
      mac.wait_for(answered(PAGE), 30, font)
      checks.record("Ethernet: a page fetched from a web server on the host",
                    True, f"wget http://{GATEWAY}:{port}/")

      mac.type(
          f"wget -q -O /tmp/k http://{GATEWAY}:{port}/id_dropbear"
          " && chmod 600 /tmp/k && echo KOK\n"
      )
      mac.wait_for(answered("KOK"), 30, font)
      mac.type(
          f"ssh -yy -q -i /tmp/k -p {ssh.port} -l {ssh.user}"
          f" {GATEWAY} echo SSHOK\n"
      )
      mac.wait_for(answered("SSHOK"), 60, font)
      checks.record("Ethernet: SSH to the host runs a remote command",
                    True, f"ssh -p {ssh.port} {GATEWAY}: SSHOK")

      mac.type("dropbearkey -t ed25519 -f /tmp/g\n")
      mac.wait_for(answered("ssh-ed25519 ", False), 30, font)
      checks.record("dropbearkey generates an Ed25519 key", True,
                    "dropbearkey -t ed25519")
    finally:
      server.shutdown()
      server.server_close()


def linux_test(checks: emulators.Checks, profile: Profile, rom: str,
               timeout: float) -> None:
  """Boots the Basilisk II system for profile and uses its shell."""
  font = read_font(PROJ / profile.font_file, profile.font_height)
  tag = f"basilisk-{profile.name}"
  with Basilisk(profile, PROJ / "out/linux-basilisk.dsk", rom,
                network=True) as mac:
    try:
      start = time.monotonic()
      lines = mac.wait_for(
          lambda lines: any(PROMPT.match(line.rstrip("~")) for line in lines),
          timeout, font)
      checks.record(
          f"Linux comes up to a shell prompt on the {profile.width}x"
          f"{profile.height} screen",
          True, f"{time.monotonic() - start:.1f}s; screen saved as "
          f"{mac.picture(f'{tag}-shell')}")
      report = [line for line in lines if "init: userland up" in line]
      checks.record(
          f"the start-up script reports a 68030 without MMU at "
          f"{profile.ram_mb} MB",
          bool(report) and "68030" in report[0]
          and "MMU none" in report[0],
          report[0] if report else "no such line on the screen")

      want_model = f"Basilisk II ({profile.label})"
      mac.type("dmesg | grep Basilisk\n")
      mlines = mac.wait_for(answered(want_model, False), 20, font)
      match = [line for line in mlines if want_model in line]
      checks.record(f"the kernel identifies {profile.label}",
                    bool(match), match[0] if match else "not in dmesg")

      mac.type("uname -m\n")
      mac.wait_for(answered("m68k"), 20, font)
      checks.record("a command typed on the keyboard runs", True,
                    "uname -m: m68k")
      mac.type("echo $((6*7))\n")
      mac.wait_for(answered("42"), 20, font)
      checks.record("so does one that needs the Shift key", True,
                    "echo $((6*7)): 42")
      mac.type("seq 1 5 | awk '{s+=$1} END {print s}'\n")
      mac.wait_for(answered("15"), 20, font)
      checks.record("added Unix tools work (seq, awk)", True,
                    "seq 1 5 | awk: 15")
      network_test(checks, mac, font)
      mac.picture(f"{tag}-commands")

      # Let whatever the commands left behind finish before measuring.
      time.sleep(2)
      used = mac.cpu_seconds()
      time.sleep(IDLE_SECONDS)
      used = (mac.cpu_seconds() - used) / IDLE_SECONDS
      checks.record("an idle Linux leaves the host's CPU alone",
                    used < IDLE_CPU_LIMIT, f"{used:.0%} of one CPU")

      mac.type("poweroff\n")
      status = mac.wait_for_exit(30)
      checks.record("poweroff ends the emulator", status == 0,
                    "still running" if status is None else f"status {status}")
    except (TimeoutError, OSError, subprocess.CalledProcessError) as e:
      checks.record("the test of Linux ran to completion", False,
                    str(e).splitlines()[0])
      print(str(e), file=sys.stderr)
      if mac.proc.poll() is None:
        print(f"screen saved as {mac.picture(f'{tag}-failed')}",
              file=sys.stderr)


def wrong_disk_test(checks: emulators.Checks, profile: Profile,
                    rom: str) -> None:
  """Offers Basilisk II the disk for real Macs."""
  disk = PROJ / "out/linux-se30.dsk"
  if not disk.exists():
    checks.note(f"no {disk}: the loader's refusal of it was not tested")
    return
  tag = f"basilisk-{profile.name}"
  font = read_font(PROJ / "src/linux-mackerel/lib/fonts/font_8x8.c", 8)
  banner = f"se30-linux for the {profile.label} in Basilisk II"
  refusal = "Basilisk II needs the linux-basilisk disk"
  with Basilisk(profile, disk, rom) as mac:
    try:
      lines = mac.wait_for(
          lambda lines: any(refusal in line for line in lines), 30,
          font, height=8, width=8, ink_is_white=False)
      seen_model = any(banner in line for line in lines)
      checks.record(
          f"the loader sees a {profile.label} in Basilisk II and refuses the "
          "real-Mac disk", seen_model,
          f"screen saved as {mac.picture(f'{tag}-wrong-disk')}"
          if seen_model else f"{profile.label} banner missing")
    except (TimeoutError, OSError, subprocess.CalledProcessError) as e:
      checks.record(
          f"the loader sees a {profile.label} in Basilisk II and refuses the "
          "real-Mac disk", False, str(e).splitlines()[0])
      print(str(e), file=sys.stderr)
      if mac.proc.poll() is None:
        print(f"screen saved as {mac.picture(f'{tag}-failed')}",
              file=sys.stderr)


def main() -> int:
  machine = os.environ.get("MACHINE", "iici")
  if machine not in PROFILES:
    sys.exit(f"unknown MACHINE {machine!r} (use iici or se30)")
  profile = PROFILES[machine]
  rom = os.environ.get("ROM", str(PROJ / "roms/basilisk/maciici.rom"))
  if not os.path.exists(rom):
    sys.exit(f"no ROM at {rom}")
  disk = PROJ / "out/linux-basilisk.dsk"
  if not disk.exists():
    sys.exit(f"no disk image at {disk} (run scripts/make-disk.sh basilisk)")
  timeout = float(os.environ.get("BOOT_TIMEOUT", "90"))
  emulators.LOGS.mkdir(parents=True, exist_ok=True)

  checks = emulators.Checks()
  linux_test(checks, profile, rom, timeout)
  wrong_disk_test(checks, profile, rom)
  print(checks.summary())
  return 0 if checks.all_passed() else 1


if __name__ == "__main__":
  sys.exit(main())
