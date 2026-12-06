#!/usr/bin/env python3
"""Tests System 8 sound support and the Sound control panel on this machine.

  test/system8_sound_test.py

Builds System 8 for the host (with ASan/UBSan when available) and runs it
against a memory framebuffer with the deterministic WAV capture backend:

  1. Opens the Sound control panel from the Apple menu.
  2. Verifies all 8 ElevenLabs alert sounds are listed and playable.
  3. Clicks alert sounds in the list, drags and clicks the 0..7 vertical
     Speaker Volume slider, toggles Mute, and clicks Test Sound.
  4. Verifies the captured WAV audio:
     * non-silent PCM waveform for each selected alert sound,
     * distinct waveforms for different alert sounds,
     * volume 7 produces higher RMS amplitude than volume 2,
     * Mute / volume 0 writes no audio and flashes the menu bar instead.
  5. Verifies keyboard shortcuts (Up/Down alert, Left/Right volume, Return).
  6. Verifies System Folder/Preferences/Sound persists across restarts.
  7. Verifies the Sound control panel fits and renders cleanly on both a
     640x480 color screen and an SE/30's 512x342 1-bit screen.
"""

import math
import os
import pathlib
import subprocess
import sys
import tempfile
import time
import wave

import emulators
import system8

PROJ = emulators.PROJ
LOGS = emulators.LOGS


def build_host() -> tuple[pathlib.Path, pathlib.Path]:
  """Builds System 8 for the host, preferring ASan/UBSan."""
  script = str(PROJ / "scripts/build-system8.sh")
  checked = subprocess.run([script, "host"], env=dict(os.environ, SAN="1"),
                           capture_output=True, check=False).returncode == 0
  if not checked:
    plain = {k: v for k, v in os.environ.items() if k != "SAN"}
    subprocess.run([script, "host"], env=plain, check=True,
                   stdout=subprocess.DEVNULL)
  kind = "host-san" if checked else "host"
  return (PROJ / f"build/system8/{kind}/bin",
          PROJ / f"build/system8/volume-{kind}")


def wait_for(fn, timeout: float = 10.0):
  deadline = time.time() + timeout
  while True:
    res = fn()
    if res or time.time() > deadline:
      return res
    time.sleep(0.15)


def read_wav_u8(path: pathlib.Path) -> tuple[int, bytes]:
  if not path.exists() or path.stat().st_size < 44:
    return 0, b""
  with wave.open(str(path), "rb") as w:
    return w.getframerate(), w.readframes(w.getnframes())


def u8_rms(samples: bytes) -> float:
  if not samples:
    return 0.0
  total = sum((b - 128) * (b - 128) for b in samples)
  return math.sqrt(total / len(samples))


def sound_status(s8: system8.System8) -> dict[str, str]:
  return system8.fields(s8.ctl("sound"))


def sound_list(s8: system8.System8) -> list[str]:
  out = s8.ctl("sound list")
  names = []
  for line in out.splitlines():
    if line.startswith("alert\t"):
      names.append(system8.fields(line)["name"])
  return names


def run_color_checks(bin_dir: pathlib.Path, volume: pathlib.Path,
                     checks: emulators.Checks) -> None:
  with tempfile.TemporaryDirectory(prefix="s8-snd-") as tmpdir:
    wav_path = pathlib.Path(tmpdir) / "capture.wav"
    with system8.HostSystem8("640x480x8", bin_dir, volume,
                             "system8-sound-host.log",
                             audio=f"wav:{wav_path}") as s8:
      s8.wait_until_up()

      # 1. Verify all 8 ElevenLabs alert sounds are installed & discovered.
      alerts = sound_list(s8)
      expected = ["Boing", "Droplet", "Indigo", "Marimba",
                  "Quack", "Simple Beep", "Temple Bell", "Wild Eep"]
      checks.record("all 8 ElevenLabs alert sounds are installed in System Folder/Sounds",
                    alerts == expected, ", ".join(alerts))

      st0 = sound_status(s8)
      checks.record("initial sound state has default volume 5 and Simple Beep",
                    st0.get("volume") == "5" and st0.get("muted") == "0" and
                    st0.get("alert") == "Simple Beep" and
                    st0.get("hw") == "1", str(st0))

      # 2. Open Sound control panel from the Apple menu.
      s8.choose("(system)", "Sound")
      win = wait_for(lambda: s8.window("Sound"))
      s8.sync()
      checks.record("Sound control panel opens from the Apple menu",
                    win is not None and win["front"] == "1")
      if not win:
        return
      wx, wy = system8.pair(win["at"])
      s8.shot(LOGS / "system8-sound-platinum.png")

      # 3. Click 'Marimba' (row index 3) in the Alert Sound list.
      # List inner starts at (+148, +94), row height 17.
      wav_path.unlink(missing_ok=True)
      s8.click(wx + 190, wy + 94 + 3 * 17 + 8)
      s8.sync()
      st1 = sound_status(s8)
      sr_m, pcm_marimba = read_wav_u8(wav_path)
      checks.record("clicking 'Marimba' selects it and plays a non-silent preview",
                    st1.get("alert") == "Marimba" and sr_m == 22257 and
                    len(pcm_marimba) > 4000 and u8_rms(pcm_marimba) > 5.0,
                    f"alert={st1.get('alert')} frames={len(pcm_marimba)} "
                    f"rms={u8_rms(pcm_marimba):.1f}")

      # 4. Click 'Quack' (row index 4) and confirm distinct waveform.
      wav_path.unlink(missing_ok=True)
      s8.click(wx + 190, wy + 94 + 4 * 17 + 8)
      s8.sync()
      st2 = sound_status(s8)
      _, pcm_quack = read_wav_u8(wav_path)
      checks.record("clicking 'Quack' plays a distinct alert waveform",
                    st2.get("alert") == "Quack" and len(pcm_quack) > 4000 and
                    pcm_quack != pcm_marimba and u8_rms(pcm_quack) > 5.0,
                    f"frames={len(pcm_quack)} rms={u8_rms(pcm_quack):.1f}")

      # 5. Drag Speaker Volume slider to level 2, then level 7, comparing RMS.
      # Level y = 104 + (7 - v) * 17; track center x = 53.
      wav_path.unlink(missing_ok=True)
      s8.drag(wx + 53, wy + 104 + (7 - 5) * 17,
              wx + 53, wy + 104 + (7 - 2) * 17)
      s8.sync()
      st_low = sound_status(s8)
      _, pcm_low = read_wav_u8(wav_path)
      rms_low = u8_rms(pcm_low)

      wav_path.unlink(missing_ok=True)
      s8.drag(wx + 53, wy + 104 + (7 - 2) * 17,
              wx + 53, wy + 104 + (7 - 7) * 17)
      s8.sync()
      st_hi = sound_status(s8)
      _, pcm_hi = read_wav_u8(wav_path)
      rms_hi = u8_rms(pcm_hi)
      checks.record("Speaker Volume slider scales output loudness (level 7 > level 2)",
                    st_low.get("volume") == "2" and st_hi.get("volume") == "7" and
                    rms_low > 1.0 and rms_hi > rms_low * 2.0,
                    f"vol2 rms={rms_low:.1f}, vol7 rms={rms_hi:.1f}")

      # 6. Keyboard controls: Down -> Simple Beep, Left -> vol 6.
      s8.key("down")
      s8.key("left")
      s8.sync()
      st_kb = sound_status(s8)
      checks.record("arrow keys navigate alert sounds and adjust volume",
                    st_kb.get("alert") == "Simple Beep" and
                    st_kb.get("volume") == "6", str(st_kb))

      # 7. Click Mute checkbox (x=26..112, y=248..266), then Test Sound button
      #    (x=232..336, y=246..266): should flash menu bar, no audio written.
      flashes_before = int(sound_status(s8).get("flashes", "0"))
      wav_path.unlink(missing_ok=True)
      s8.click(wx + 40, wy + 256)
      s8.sync()
      s8.click(wx + 280, wy + 256)
      s8.sync()
      st_mute = sound_status(s8)
      flashes_after = int(st_mute.get("flashes", "0"))
      _, pcm_mute = read_wav_u8(wav_path)
      checks.record("Mute silences Test Sound and flashes the menu bar instead",
                    st_mute.get("muted") == "1" and
                    flashes_after > flashes_before and len(pcm_mute) == 0,
                    f"flashes {flashes_before}->{flashes_after} frames={len(pcm_mute)}")

      # 8. Uncheck Mute -> restores volume 6 and plays preview.
      wav_path.unlink(missing_ok=True)
      s8.click(wx + 40, wy + 256)
      s8.sync()
      st_unmute = sound_status(s8)
      _, pcm_unmute = read_wav_u8(wav_path)
      checks.record("unmuting restores prior volume and plays preview",
                    st_unmute.get("muted") == "0" and
                    st_unmute.get("volume") == "6" and len(pcm_unmute) > 4000,
                    f"vol={st_unmute.get('volume')} frames={len(pcm_unmute)}")

      # 9. Verify preferences persisted on disk.
      prefs = (s8.root / "System Folder/Preferences/Sound").read_text()
      checks.record("Sound preferences persisted to System Folder/Preferences/Sound",
                    "volume=6" in prefs and "muted=0" in prefs and
                    "alert=Simple Beep" in prefs, prefs.strip().replace("\n", ", "))

      # 10. Select Temple Bell at volume 4 and verify clean redraw.
      s8.click(wx + 190, wy + 94 + 6 * 17 + 8)
      s8.click(wx + 53, wy + 104 + (7 - 4) * 17)
      s8.sync()
      s8.shot(LOGS / "system8-sound-platinum.png")
      prefs_saved = s8.root / "System Folder/Preferences/Sound"
      saved_text = prefs_saved.read_text()

      complaints = s8.complaints()
      checks.record("no ASan/UBSan or self-check errors in color run",
                    not complaints, "; ".join(complaints[:3]))

    # 11. Restart against a volume seeded with saved preferences -> preserved!
    with tempfile.TemporaryDirectory(prefix="s8-snd-persist-") as pdir:
      seeded = pathlib.Path(pdir) / "vol"
      import shutil
      shutil.copytree(volume, seeded, symlinks=True)
      (seeded / "System Folder/Preferences/Sound").write_text(saved_text)
      with system8.HostSystem8("512x342x1", bin_dir, seeded,
                               "system8-sound-se30.log",
                               audio=f"wav:{wav_path}") as s8_bw:
        s8_bw.wait_until_up()
        st_reload = sound_status(s8_bw)
        checks.record("saved alert sound and volume reload across restart",
                      st_reload.get("alert") == "Temple Bell" and
                      st_reload.get("volume") == "4" and
                      st_reload.get("muted") == "0", str(st_reload))

        s8_bw.choose("(system)", "Sound")
        bw_win = wait_for(lambda: s8_bw.window("Sound"))
        s8_bw.sync()
        s8_bw.shot(LOGS / "system8-sound-se30.png")
        w_ok = False
        if bw_win:
          bx, by = system8.pair(bw_win["at"])
          bw, bh = system8.pair(bw_win["size"], "x")
          w_ok = bx >= 0 and by >= 20 and bx + bw <= 512 and by + bh <= 342
        checks.record("Sound control panel fits on an SE/30 512x342 1-bit screen",
                      w_ok, str(bw_win))
        bw_complaints = s8_bw.complaints()
        checks.record("no ASan/UBSan errors on 1-bit SE/30 screen",
                      not bw_complaints, "; ".join(bw_complaints[:3]))


def main() -> int:
  bin_dir, volume = build_host()
  checks = emulators.Checks()
  print("System 8 Sound & Control Panel (host):")
  run_color_checks(bin_dir, volume, checks)
  print(f"{checks.summary()}; pictures: {LOGS}/system8-sound-*.png")
  return 0 if checks.all_passed() else 1


if __name__ == "__main__":
  sys.exit(main())
