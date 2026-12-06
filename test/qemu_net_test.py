#!/usr/bin/env python3
"""Boots Linux on QEMU's Quadra 800 and tests networking end to end.

  test/qemu_net_test.py                          the kernel alone
  DISK=out/linux-se30.hda test/qemu_net_test.py  a boot disk, from the ROM

Without DISK, QEMU loads build/linux/vmlinux by itself: no Mac ROM and no
boot loader are involved. With DISK, the machine starts from a real Quadra
800 ROM (ROM=..., default roms/qemu/quadra800.rom) with that image as its
SCSI disk, so the ROM, both stages of the boot loader and the kernel run in
turn, as they would on a Mac. Either way the guest has a user-mode network,
which needs no privileges, and over the serial console the test checks that

  * the system reaches a root shell,
  * the Ethernet driver found a card and DHCP configured eth0,
  * the guest can ping its gateway,
  * the guest can fetch a file from an HTTP server on this host, and the
    contents match,
  * the host can fetch a page from the guest's own httpd,
  * the guest can run a command on the host over SSH (Dropbear client to
    OpenSSH server),
  * the host can run a command and copy a file into the guest over SSH/SCP
    (OpenSSH client to the guest's Dropbear server).

What this does not cover: anything specific to the 68030 or to SE/30
hardware. QEMU's Quadra 800 has a 68040 and an on-board SONIC Ethernet
chip; see test/mame_boot_test.py for the 68030.

Other settings (KERNEL, MEM, LOG, BOOT_TIMEOUT) also come from the
environment; see emulators.py. Exit status is 0 only if every check passed.
"""

import http.server
import os
import pathlib
import re
import secrets
import subprocess
import sys
import tempfile
import threading
import time
import urllib.request

import emulators

HTTPD_PAGE_TEXT = "Hello from a Macintosh SE/30"


def start_host_http(directory: pathlib.Path) -> http.server.HTTPServer:
  """Serves directory over HTTP on a free loopback port, in a thread."""

  class Quiet(http.server.SimpleHTTPRequestHandler):

    def __init__(self, *args, **kwargs) -> None:
      super().__init__(*args, directory=str(directory), **kwargs)

    def log_message(self, *args) -> None:
      pass

  server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Quiet)
  threading.Thread(target=server.serve_forever, daemon=True).start()
  return server


def run_checks(qemu: emulators.Qemu, checks: emulators.Checks, token: str,
               http_port: int, guest_http_port: int,
               host_ssh: emulators.HostSshServer,
               guest_ssh_port: int) -> None:
  """Drives the guest through every check.

  Args:
    qemu: The running emulator.
    checks: Where results are recorded.
    token: Contents of the file the guest must fetch from the host.
    http_port: Port of the host's HTTP server.
    guest_http_port: Host port that QEMU forwards to the guest's port 80.
    host_ssh: Loopback OpenSSH server on the host.
    guest_ssh_port: Host port that QEMU forwards to the guest's port 22.
  """
  con = qemu.console
  seconds = qemu.wait_for_shell()
  checks.record("boots to a root shell", True, f"{seconds:.1f}s")

  out, _ = con.run("grep -E '^(CPU|MMU|FPU)' /proc/cpuinfo; uname -rm")
  # DHCP is still chatting on the same console: pick out what was asked for.
  facts = re.findall(r"(?:CPU|MMU|FPU):\s*\S+|\S+ m68k", out)
  checks.note(" | ".join(" ".join(f.split()) for f in facts))

  out, _ = con.run("ls /sys/class/net/")
  checks.record("an Ethernet interface exists", "eth0" in out.split())

  # DHCP runs in the background at boot; give it time to finish.
  addr = ""
  for _ in range(20):
    out, _ = con.run("ifconfig eth0")
    if "inet addr:" in out:
      addr = out.split("inet addr:")[1].split()[0]
      break
    time.sleep(1)
  checks.record("DHCP configured eth0", bool(addr), addr or "no address")

  out, rc = con.run("ping -c 3 -W 2 10.0.2.2", timeout=20)
  summary = next((l.strip() for l in out.splitlines() if "packets" in l),
                 "no summary")
  checks.record("ping the gateway", rc == 0, summary)

  out, rc = con.run(f"wget -q -O - http://10.0.2.2:{http_port}/token.txt")
  checks.record("guest fetches a file from the host over HTTP",
                rc == 0 and out.strip() == token)

  con.run("httpd -h /www")
  # The page is on this machine's loopback interface: never via a proxy.
  opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
  try:
    url = f"http://127.0.0.1:{guest_http_port}/"
    with opener.open(url, timeout=15) as response:
      page = response.read().decode(errors="replace")
  except OSError as e:
    page = f"error: {e}"
  ok = HTTPD_PAGE_TEXT in page
  checks.record("host fetches a page from the guest's httpd", ok,
                "" if ok else page.strip()[:120])

  # Outbound SSH: guest Dropbear client -> host OpenSSH server.
  ssh_out_token = secrets.token_hex(8)
  out, rc = con.run(
      f"wget -q -O /tmp/id_dropbear http://10.0.2.2:{http_port}/id_dropbear"
      " && chmod 600 /tmp/id_dropbear"
      f" && ssh -yy -q -i /tmp/id_dropbear -p {host_ssh.port}"
      f" -l {host_ssh.user} 10.0.2.2 'echo {ssh_out_token}'",
      timeout=60,
  )
  checks.record(
      "guest runs a command on the host over SSH",
      rc == 0 and ssh_out_token in out.splitlines(),
      f"rc={rc}" if rc else f"echo {ssh_out_token}",
  )

  # Inbound SSH + SCP: host OpenSSH client -> guest Dropbear server.
  _, rc = con.run(
      "wget -q -O /root/.ssh/authorized_keys"
      f" http://10.0.2.2:{http_port}/authorized_keys"
      " && chmod 600 /root/.ssh/authorized_keys && dropbear -R",
      timeout=30,
  )
  ssh_in_token = secrets.token_hex(8)
  ssh_opts = [
      "-i", str(host_ssh.client_key_path),
      "-o", "StrictHostKeyChecking=no",
      "-o", "UserKnownHostsFile=/dev/null",
      "-o", "BatchMode=yes",
      "-o", "LogLevel=ERROR",
      "-o", "ConnectTimeout=30",
  ]
  if rc == 0:
    res = subprocess.run(
        [
            "/usr/bin/ssh", "-p", str(guest_ssh_port), *ssh_opts,
            "root@127.0.0.1", f"uname -m; echo {ssh_in_token}",
        ],
        capture_output=True,
        text=True,
        timeout=60,
    )
    in_lines = [line.strip() for line in res.stdout.splitlines()]
    in_ok = (
        res.returncode == 0
        and "m68k" in in_lines
        and ssh_in_token in in_lines
    )
    detail = "m68k" if in_ok else (res.stderr.strip() or f"rc={res.returncode}")
  else:
    in_ok = False
    detail = f"dropbear failed to start (rc={rc})"
  checks.record("host runs a command on the guest over SSH (dropbear)",
                in_ok, detail[:120])

  scp_token = secrets.token_hex(8)
  with tempfile.NamedTemporaryFile("w", prefix="se30-scp-") as tf:
    tf.write(scp_token + "\n")
    tf.flush()
    scp_res = subprocess.run(
        [
            "/usr/bin/scp", "-O", "-P", str(guest_ssh_port), *ssh_opts,
            tf.name, "root@127.0.0.1:/tmp/scp_in.txt",
        ],
        capture_output=True,
        text=True,
        timeout=60,
    )
  out, rc = con.run("cat /tmp/scp_in.txt")
  scp_ok = (
      scp_res.returncode == 0
      and rc == 0
      and scp_token in out.splitlines()
  )
  checks.record(
      "host copies a file to the guest over SCP",
      scp_ok,
      "ok" if scp_ok else (
          scp_res.stderr.strip() or f"scp_rc={scp_res.returncode} cat_rc={rc}"
      )[:120],
  )

  out, _ = con.run("free | sed -n 2p")
  checks.note(" ".join(out.split()) + "  (KB: total used free ...)")


def main() -> int:
  # Files served to the guest over HTTP (random token + ephemeral SSH keys).
  token = secrets.token_hex(16)
  served = emulators.PROJ / "build/qemu-net-test-www"
  served.mkdir(parents=True, exist_ok=True)
  (served / "token.txt").write_text(token + "\n")

  guest_http_port = emulators.free_port()
  guest_ssh_port = emulators.free_port()
  nic = (
      f"user,model=dp83932,hostfwd=tcp:127.0.0.1:{guest_http_port}-:80,"
      f"hostfwd=tcp:127.0.0.1:{guest_ssh_port}-:22"
  )
  args = ["-nic", nic]
  rom = None
  disk = os.environ.get("DISK")
  if disk:
    rom = os.environ.get(
        "ROM", str(emulators.PROJ / "roms/qemu/quadra800.rom"))
    for path in (disk, rom):
      if not os.path.exists(path):
        sys.exit(f"no file at {path}")
    # snapshot=on: whatever the guest writes, the image file stays as built.
    args += ["-drive", f"file={disk},format=raw,if=none,id=hd0,snapshot=on",
             "-device", "scsi-hd,scsi-id=0,drive=hd0"]
    print(f"from the ROM, {os.path.basename(disk)}:")
  else:
    print("kernel loaded by QEMU:")

  checks = emulators.Checks()
  with emulators.HostSshServer("qemu-sshd.log") as host_ssh:
    (served / "id_dropbear").write_bytes(host_ssh.client_dropbear_key)
    (served / "authorized_keys").write_text(host_ssh.client_pubkey + "\n")
    host_http = start_host_http(served)
    try:
      with emulators.Qemu(args, rom=rom) as qemu:
        try:
          run_checks(qemu, checks, token, host_http.server_address[1],
                     guest_http_port, host_ssh, guest_ssh_port)
        except (TimeoutError, OSError, subprocess.SubprocessError) as e:
          checks.record("test ran to completion", False,
                        str(e).splitlines()[0])
          print(str(e), file=sys.stderr)
        log_path = qemu.log_path
    finally:
      host_http.shutdown()
      host_http.server_close()

  print(f"{checks.summary()}; serial log: {log_path}")
  return 0 if checks.all_passed() else 1


if __name__ == "__main__":
  sys.exit(main())
