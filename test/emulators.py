"""Runs the emulators the tests use and talks to the guest's serial port.

Two emulators, for two different jobs:

  Qemu  QEMU's Quadra 800. Fast, and has a network. It can load the kernel
        by itself, or start from a real Quadra 800 ROM and boot a disk image
        through this project's boot loader. Its CPU is a 68040.

  Mame  MAME's 68030 Macintoshes, which run a real ROM on an emulated 68030
        with its MMU. Slow but faithful: this is where the 68030-specific
        parts of the loader and the kernel get exercised.

Both are started with a scrubbed environment and no display, so that they
cannot open a window on a desktop session the calling shell may have
inherited. The guest's first serial port (the Mac's modem port) is connected
to a loopback TCP socket.
"""

import base64
import os
import pathlib
import pwd
import re
import secrets
import shutil
import socket
import struct
import subprocess
import tempfile
import time
from typing import Optional, Sequence

PROJ = pathlib.Path(__file__).resolve().parent.parent
LOGS = PROJ / "build/logs"
PROMPT = b"root@se30:"


def free_port() -> int:
  """Returns a TCP port that is currently free on the loopback interface."""
  with socket.socket() as s:
    s.bind(("127.0.0.1", 0))
    return s.getsockname()[1]


def scrubbed_env(home: pathlib.Path) -> dict[str, str]:
  """Returns an environment with nothing of the caller's session in it."""
  home.mkdir(parents=True, exist_ok=True)
  return {
      "PATH": f"{PROJ}/tools/bin:/usr/bin:/bin",
      "HOME": str(home),
      "SDL_VIDEODRIVER": "dummy",
      "SDL_AUDIODRIVER": "dummy",
  }


def layout() -> dict[str, int]:
  """Returns the numeric #defines of boot/layout.h."""
  values = {}
  pattern = re.compile(r"^#define\s+(\w+)\s+(0x[0-9A-Fa-f]+|\d+)\b")
  for line in (PROJ / "boot/layout.h").read_text().splitlines():
    m = pattern.match(line)
    if m:
      values[m.group(1)] = int(m.group(2), 0)
  return values


def kernel_end() -> Optional[int]:
  """Returns the address the built kernel ends at, where its bootinfo goes.

  Returns:
    The value of _end in build/linux/System.map, or None without a kernel.
  """
  try:
    lines = (PROJ / "build/linux/System.map").read_text().splitlines()
  except OSError:
    return None
  for line in lines:
    fields = line.split()
    if len(fields) == 3 and fields[2] == "_end":
      return int(fields[0], 16)
  return None


def stop_process(proc: subprocess.Popen) -> None:
  """Terminates an emulator, forcibly if it does not go quietly."""
  if proc.poll() is not None:
    return
  proc.terminate()
  try:
    proc.wait(5)
  except subprocess.TimeoutExpired:
    proc.kill()
    proc.wait()


class Checks:
  """Collects and prints pass/fail results."""

  def __init__(self) -> None:
    self.results: list[bool] = []

  def record(self, name: str, ok: bool, detail: str = "") -> None:
    """Records one check and prints it.

    Args:
      name: What was checked.
      ok: Whether it passed.
      detail: Optional evidence, shown in parentheses.
    """
    self.results.append(ok)
    suffix = f"  ({detail})" if detail else ""
    print(f"  {'PASS' if ok else 'FAIL'}  {name}{suffix}", flush=True)

  def note(self, text: str) -> None:
    """Prints a line of supporting detail under the last check."""
    print(f"        {text}", flush=True)

  def all_passed(self) -> bool:
    return bool(self.results) and all(self.results)

  def summary(self) -> str:
    return f"{sum(self.results)}/{len(self.results)} checks passed"


class Console:
  """A guest serial console on a connected socket."""

  def __init__(self, sock: socket.socket, log_path: pathlib.Path) -> None:
    """Wraps the socket.

    Args:
      sock: Connected socket carrying the serial line.
      log_path: File that receives everything the guest prints.
    """
    self._sock = sock
    self._sock.settimeout(0.5)
    self._buf = b""
    log_path.parent.mkdir(parents=True, exist_ok=True)
    self._log = open(log_path, "wb")

  def _pump(self) -> None:
    try:
      data = self._sock.recv(4096)
    except socket.timeout:
      return
    if data:
      self._buf += data
      self._log.write(data)
      self._log.flush()
    else:
      time.sleep(0.1)  # the emulator hung up; do not spin

  def wait_for(self, needle: bytes, timeout: float) -> bytes:
    """Reads until needle appears.

    Args:
      needle: Bytes to wait for.
      timeout: Seconds to wait before giving up.

    Returns:
      Everything received up to and including needle.

    Raises:
      TimeoutError: needle did not appear in time. The message carries the
        tail of the output, which is usually the reason.
    """
    deadline = time.time() + timeout
    while needle not in self._buf:
      if time.time() > deadline:
        tail = self._buf[-800:].decode(errors="replace")
        raise TimeoutError(
            f"no {needle!r} within {timeout:.0f}s; last output:\n{tail}")
      self._pump()
    idx = self._buf.index(needle) + len(needle)
    out, self._buf = self._buf[:idx], self._buf[idx:]
    return out

  def quiet_for(self, seconds: float) -> bool:
    """Returns whether the guest prints nothing for this many seconds."""
    seen = len(self._buf)
    deadline = time.time() + seconds
    while time.time() < deadline:
      self._pump()
      if len(self._buf) != seen:
        return False
    return True

  def send(self, text: str) -> None:
    """Types text on the console."""
    self._sock.sendall(text.encode())

  def wait_for_shell(self, timeout: float) -> float:
    """Waits for the root shell prompt; returns the seconds it took.

    Also turns off the terminal's echo, so that what run() returns is the
    command's output and not a copy of what was typed.

    Args:
      timeout: Seconds to wait for the prompt.
    """
    t0 = time.time()
    self.wait_for(PROMPT, timeout)
    seconds = time.time() - t0
    self.send("stty -echo\n")
    self.wait_for(PROMPT, 30)
    return seconds

  def run(self, cmd: str, timeout: float = 30) -> tuple[str, int]:
    """Runs a shell command in the guest.

    Args:
      cmd: Command line to type at the guest's shell.
      timeout: Seconds to wait for it to finish.

    Returns:
      The command's output and its exit status. Output from background
      jobs that arrives meanwhile is included.
    """
    marker = "END" + secrets.token_hex(4)
    self.send(f"{cmd}; echo {marker}:$?\n")
    # With echo on, the marker also shows up in the echoed command line,
    # followed by "$?" rather than digits: skip that one.
    out = b""
    while True:
      out += self.wait_for(marker.encode() + b":", timeout)
      tail = self.wait_for(b"\n", timeout)
      if tail.strip().isdigit():
        break
      out = b""
    text = out.decode(errors="replace").replace("\r", "")
    text = text[:text.rindex(marker)]
    # Drop the prompt that preceded the output.
    if text.lstrip().startswith(PROMPT.decode()):
      text = text.split("# ", 1)[-1]
    return text.strip("\n"), int(tail.strip())


class Monitor:
  """QEMU's human monitor, on a unix socket."""

  def __init__(self, path: str) -> None:
    deadline = time.time() + 20
    while True:
      self._sock = socket.socket(socket.AF_UNIX)
      try:
        self._sock.connect(path)
        break
      except OSError:
        self._sock.close()
        if time.time() > deadline:
          raise
        time.sleep(0.2)
    self._sock.settimeout(5)
    self._read_to_prompt()

  def _read_to_prompt(self) -> str:
    data = b""
    while not data.endswith(b"(qemu) "):
      try:
        chunk = self._sock.recv(65536)
      except socket.timeout:
        break
      if not chunk:
        break
      data += chunk
    return data.decode(errors="replace")

  def command(self, text: str) -> str:
    """Runs one monitor command and returns its output."""
    self._sock.sendall(text.encode() + b"\n")
    lines = self._read_to_prompt().replace("\r", "").split("\n")
    # Drop the echoed command (the monitor redraws it as it is typed) and
    # the trailing prompt.
    return "\n".join(l for l in lines[1:] if not l.startswith("(qemu)"))

  def screenshot(self, png: pathlib.Path) -> None:
    """Saves the guest's screen as a PNG file."""
    ppm = png.with_suffix(".ppm")
    self.command(f"screendump {ppm}")
    subprocess.run(["convert", str(ppm), str(png)], check=False)
    ppm.unlink(missing_ok=True)


class Qemu:
  """A running qemu-system-m68k -M q800 with its serial console attached."""

  def __init__(self, extra_args: Sequence[str] = (),
               kernel: Optional[str] = None, append: str = "console=ttyS0",
               rom: Optional[str] = None, mem: Optional[str] = None,
               log_path: Optional[pathlib.Path] = None) -> None:
    """Starts QEMU.

    Args:
      extra_args: More qemu arguments, e.g. a -nic or -drive option.
      kernel: vmlinux for QEMU to load by itself. Defaults to $KERNEL, then
        to build/linux/vmlinux. Not used when rom is given.
      append: Kernel command line (only with a kernel).
      rom: Quadra 800 ROM to start from instead of a kernel: the machine
        then boots whatever disk extra_args attach, as a real one would.
      mem: Guest RAM. Defaults to $MEM, then 16M.
      log_path: Serial transcript. Defaults to $LOG, then
        build/logs/qemu-serial.log.
    """
    mem = mem or os.environ.get("MEM", "16M")
    self.log_path = log_path or pathlib.Path(
        os.environ.get("LOG", str(LOGS / "qemu-serial.log")))
    serial_port = free_port()
    # Unix socket paths are short: keep this one out of the project tree.
    self._monitor_path = f"/tmp/se30-qemu-{os.getpid()}-{serial_port}.sock"
    args = ["qemu-system-m68k", "-M", "q800", "-m", mem,
            "-display", "none",
            "-monitor", f"unix:{self._monitor_path},server=on,wait=off",
            "-serial", f"tcp:127.0.0.1:{serial_port},server=on,wait=off",
            "-serial", "null"]
    if rom:
      args += ["-bios", rom]
    else:
      kernel = kernel or os.environ.get(
          "KERNEL", str(PROJ / "build/linux/vmlinux"))
      args += ["-kernel", kernel, "-append", append]
    args += list(extra_args)
    LOGS.mkdir(parents=True, exist_ok=True)
    self.output_path = LOGS / "qemu-output.log"
    self._output = open(self.output_path, "wb")
    self._proc = subprocess.Popen(
        args, env=scrubbed_env(PROJ / "build/qemu-home"),
        stdin=subprocess.DEVNULL, stdout=self._output,
        stderr=subprocess.STDOUT)
    try:
      self.monitor = Monitor(self._monitor_path)
      self.console = Console(self._connect(serial_port), self.log_path)
    except OSError as e:
      self.stop()
      raise OSError(
          "QEMU did not start; its output:\n"
          + self.output_path.read_text(errors="replace")[-2000:]) from e

  @staticmethod
  def _connect(port: int) -> socket.socket:
    deadline = time.time() + 20
    while True:
      try:
        return socket.create_connection(("127.0.0.1", port), timeout=1)
      except OSError:
        if time.time() > deadline:
          raise
        time.sleep(0.2)

  def wait_for_shell(self, timeout: Optional[float] = None) -> float:
    """Waits for the root shell prompt; returns the seconds it took."""
    if timeout is None:
      timeout = float(os.environ.get("BOOT_TIMEOUT", "120"))
    return self.console.wait_for_shell(timeout)

  def stop(self) -> None:
    """Terminates QEMU."""
    stop_process(self._proc)
    self._output.close()
    if os.path.exists(self._monitor_path):
      os.unlink(self._monitor_path)

  def __enter__(self) -> "Qemu":
    return self

  def __exit__(self, *exc) -> None:
    self.stop()


class Mame:
  """A running MAME Macintosh with its serial console attached.

  MAME runs the machine's own ROM, which boots the disk given in extra_args.
  A Lua script (mame_watch.lua) runs inside the emulator and reports what
  the boot loader is doing, since the machines used here may have no screen.
  """

  def __init__(self, machine: str, extra_args: Sequence[str] = (),
               ram: Optional[str] = None, serial_slot: str = "printer",
               seconds: int = 900,
               log_path: Optional[pathlib.Path] = None) -> None:
    """Starts MAME.

    Args:
      machine: MAME's name for the machine, e.g. maciifx.
      extra_args: More MAME arguments: the disk to boot, slot options.
      ram: Guest RAM, e.g. 8M. Defaults to $MEM, then the machine's default.
      serial_slot: MAME's name for the serial port that is the guest's
        channel A. Depends on the machine.
      seconds: Emulated seconds after which MAME exits by itself.
      log_path: Serial transcript. Defaults to $LOG, then
        build/logs/mame-serial.log.
    """
    ram = ram or os.environ.get("MEM")
    self.log_path = log_path or pathlib.Path(
        os.environ.get("LOG", str(LOGS / "mame-serial.log")))
    self.watch_path = LOGS / "mame-watch.log"
    self.output_path = LOGS / "mame-output.log"
    LOGS.mkdir(parents=True, exist_ok=True)
    self.watch_path.unlink(missing_ok=True)
    work = PROJ / "build/mame"
    work.mkdir(parents=True, exist_ok=True)
    # Nothing is kept from one run to the next: every run starts with the
    # parameter RAM of a Mac fresh from the factory, and with MAME's own
    # settings for the machine as MAME ships them.
    state = work / "state"
    shutil.rmtree(state, ignore_errors=True)

    listener = socket.socket()
    listener.bind(("127.0.0.1", 0))
    listener.listen(1)
    listener.settimeout(1)
    serial_port = listener.getsockname()[1]

    values = layout()
    env = scrubbed_env(work / "home")
    env["MAME_WATCH_LOG"] = str(self.watch_path)
    env["MAME_WATCH_STAGE2"] = str(values["STAGE2_ADDR"])
    env["MAME_WATCH_FAILURE"] = str(
        values["STAGE2_ADDR"] + values["S2_FAILURE"])
    env["MAME_WATCH_KERNEL"] = str(values["KERNEL_ADDR"])
    bootinfo = kernel_end()
    if bootinfo is not None:
      env["MAME_WATCH_BOOTINFO"] = str(bootinfo)
    args = ["mame", machine, "-rompath", str(PROJ / "roms"),
            "-video", "none", "-sound", "none", "-nothrottle",
            "-skip_gameinfo", "-nomouse",
            "-nvram_directory", str(state / "nvram"),
            "-cfg_directory", str(state / "cfg"),
            "-seconds_to_run", str(seconds),
            "-autoboot_script", str(PROJ / "test/mame_watch.lua"),
            "-autoboot_delay", "0",
            f"-{serial_slot}", "null_modem",
            "-bitb", f"socket.127.0.0.1:{serial_port}"]
    if ram:
      args += ["-ramsize", ram]
    args += list(extra_args)
    self._output = open(self.output_path, "wb")
    self._proc = subprocess.Popen(
        args, env=env, cwd=work, stdin=subprocess.DEVNULL,
        stdout=self._output, stderr=subprocess.STDOUT)
    sock = None
    deadline = time.time() + 60
    while sock is None and self.running() and time.time() < deadline:
      try:
        sock, _ = listener.accept()
      except socket.timeout:
        pass
    listener.close()
    if sock is None:
      self.stop()
      raise OSError(
          "MAME did not start, or did not connect its serial port. It "
          "said:\n" + self.output_path.read_text(errors="replace")[-2000:])
    self.console = Console(sock, self.log_path)

  def loader_status(self) -> list[tuple[float, str]]:
    """Returns what mame_watch.lua has reported so far, oldest first.

    Returns:
      Pairs of emulated time in seconds and what the machine was doing by
      then; mame_watch.lua lists what that can be.
    """
    if not self.watch_path.exists():
      return []
    status = []
    # The last piece is empty, or a line the script is still writing.
    for line in self.watch_path.read_text(errors="replace").split("\n")[:-1]:
      seconds, _, state = line.partition(" ")
      status.append((float(seconds), state))
    return status

  def running(self) -> bool:
    return self._proc.poll() is None

  def exit_status(self) -> Optional[int]:
    """Returns MAME's exit status once it has exited, else None.

    Returns:
      As subprocess has it: negative for death by that signal.
    """
    return self._proc.poll()

  def stop(self) -> None:
    """Terminates MAME."""
    stop_process(self._proc)
    self._output.close()

  def __enter__(self) -> "Mame":
    return self

  def __exit__(self, *exc) -> None:
    self.stop()


def _read_ssh_string(buf: bytes, offset: int) -> tuple[bytes, int]:
  """Reads one length-prefixed SSH wire string from buf at offset."""
  (length,) = struct.unpack_from(">I", buf, offset)
  start = offset + 4
  end = start + length
  if end > len(buf):
    raise ValueError("truncated SSH wire string")
  return buf[start:end], end


def openssh_ed25519_to_dropbear(path: pathlib.Path) -> bytes:
  """Converts an unencrypted OpenSSH Ed25519 private key to Dropbear format."""
  lines = [
      line.strip()
      for line in path.read_text().splitlines()
      if line.strip() and not line.startswith("-----")
  ]
  raw = base64.b64decode("".join(lines))
  magic = b"openssh-key-v1\x00"
  if not raw.startswith(magic):
    raise ValueError(f"{path}: not an OpenSSH v1 private key")
  pos = len(magic)
  cipher, pos = _read_ssh_string(raw, pos)
  kdf, pos = _read_ssh_string(raw, pos)
  _, pos = _read_ssh_string(raw, pos)  # kdfoptions
  if cipher != b"none" or kdf != b"none":
    raise ValueError(f"{path}: encrypted OpenSSH keys are not supported")
  (nkeys,) = struct.unpack_from(">I", raw, pos)
  pos += 4
  if nkeys != 1:
    raise ValueError(f"{path}: expected 1 key, got {nkeys}")
  _, pos = _read_ssh_string(raw, pos)  # public key blob
  priv_blob, _ = _read_ssh_string(raw, pos)
  check1, check2 = struct.unpack_from(">II", priv_blob, 0)
  if check1 != check2:
    raise ValueError(f"{path}: private key checkints do not match")
  keytype, ppos = _read_ssh_string(priv_blob, 8)
  if keytype != b"ssh-ed25519":
    raise ValueError(f"{path}: expected ssh-ed25519, got {keytype!r}")
  _, ppos = _read_ssh_string(priv_blob, ppos)  # 32-byte public key
  priv_and_pub, _ = _read_ssh_string(priv_blob, ppos)
  if len(priv_and_pub) != 64:
    raise ValueError(f"{path}: expected 64-byte Ed25519 key material")
  return (
      struct.pack(">I", len(keytype))
      + keytype
      + struct.pack(">I", len(priv_and_pub))
      + priv_and_pub
  )


class HostSshServer:
  """Unprivileged loopback OpenSSH server for guest-to-host SSH tests."""

  def __init__(self, log_name: str = "test-sshd.log") -> None:
    self._tmpdir = tempfile.TemporaryDirectory(prefix="se30-sshd-")
    tmp = pathlib.Path(self._tmpdir.name)
    self.user = pwd.getpwuid(os.getuid()).pw_name
    self.port = free_port()

    host_key = tmp / "host_ed25519"
    self.client_key_path = tmp / "client_ed25519"
    subprocess.run(
        ["ssh-keygen", "-q", "-t", "ed25519", "-N", "", "-f", str(host_key)],
        check=True,
    )
    subprocess.run(
        [
            "ssh-keygen", "-q", "-t", "ed25519", "-N", "", "-f",
            str(self.client_key_path),
        ],
        check=True,
    )
    self.client_pubkey = (tmp / "client_ed25519.pub").read_text().strip()
    self.client_dropbear_key = openssh_ed25519_to_dropbear(
        self.client_key_path
    )

    cfg = tmp / "sshd_config"
    cfg.write_text(
        f"Port {self.port}\n"
        "ListenAddress 127.0.0.1\n"
        f"HostKey {host_key}\n"
        f"AuthorizedKeysFile {tmp / 'client_ed25519.pub'}\n"
        "PidFile none\n"
        "UsePAM no\n"
        "StrictModes no\n"
        "PasswordAuthentication no\n"
        "KbdInteractiveAuthentication no\n"
        "PubkeyAuthentication yes\n"
        "PermitEmptyPasswords no\n"
        f"AllowUsers {self.user}\n"
        "PrintMotd no\n"
        "PrintLastLog no\n"
    )

    LOGS.mkdir(parents=True, exist_ok=True)
    self.log_path = LOGS / log_name
    self._log = open(self.log_path, "wb")
    self._proc = subprocess.Popen(
        ["/usr/sbin/sshd", "-D", "-e", "-f", str(cfg)],
        stdin=subprocess.DEVNULL,
        stdout=self._log,
        stderr=subprocess.STDOUT,
    )
    try:
      self._wait_ready()
    except OSError as e:
      self.stop()
      raise OSError(
          "sshd did not start; its output:\n"
          + self.log_path.read_text(errors="replace")[-2000:]
      ) from e

  def _wait_ready(self) -> None:
    deadline = time.monotonic() + 10
    while time.monotonic() < deadline:
      if self._proc.poll() is not None:
        raise OSError(f"sshd exited early with status {self._proc.returncode}")
      try:
        with socket.create_connection(("127.0.0.1", self.port), timeout=1) as s:
          banner = s.recv(64)
          if banner.startswith(b"SSH-2.0-"):
            return
      except OSError:
        time.sleep(0.1)
    raise OSError(f"sshd did not answer on 127.0.0.1:{self.port}")

  def stop(self) -> None:
    """Terminates sshd and removes ephemeral keys."""
    stop_process(self._proc)
    self._log.close()
    self._tmpdir.cleanup()

  def __enter__(self) -> "HostSshServer":
    return self

  def __exit__(self, *exc) -> None:
    self.stop()
