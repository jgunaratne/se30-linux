#!/usr/bin/env bash
# Generates System 8's Macintosh alert sounds using the ElevenLabs Sound
# Effects API and writes 22257 Hz 8-bit unsigned mono WAV files into
# system8/sounds/<Name>.wav (native Apple Sound Chip sample format).
#
# Usage:
#   ELEVENLABS_API_KEY=... bash scripts/generate-sounds.sh
#   FORCE=1 bash scripts/generate-sounds.sh   # regenerate existing files
set -euo pipefail

PROJ="$(cd "$(dirname "$0")/.." && pwd)"
OUT="${PROJ}/system8/sounds"
FORCE="${FORCE:-0}"

# Load the key from .env (project or ~/git/gothic/.env) when not exported.
for envfile in "${PROJ}/.env" "${HOME}/git/gothic/.env"; do
  if [ -z "${ELEVENLABS_API_KEY:-}" ] && [ -z "${ELEVENLABS:-}" ] && [ -f "${envfile}" ]; then
    set -a
    # shellcheck disable=SC1090
    . "${envfile}"
    set +a
  fi
done
ELEVENLABS_API_KEY="${ELEVENLABS_API_KEY:-${ELEVENLABS:-}}"
: "${ELEVENLABS_API_KEY:?Set ELEVENLABS_API_KEY in the environment or .env}"

command -v curl >/dev/null || { echo "curl is required" >&2; exit 1; }
command -v ffmpeg >/dev/null || { echo "ffmpeg is required" >&2; exit 1; }
mkdir -p "${OUT}"

# Name | duration_seconds | max_trim_seconds | prompt
# Keep each short, crisp, dry, and clearly distinct on an 8-bit Mac speaker.
SOUNDS=(
  "Simple Beep|0.6|0.55|short warm vintage 1990s personal computer single-tone alert chime beep, clean soft rounded harmonic tone, dry, studio quality"
  "Marimba|0.7|0.65|bright crisp two-note rising wooden marimba xylophone desktop notification chime, playful clean acoustic percussion, dry, short"
  "Droplet|0.8|0.65|clear resonant water droplet plop with a bright acoustic hollow bubble pop and brief gentle echo into a pool, classic computer alert chime"
  "Indigo|1.0|0.95|warm shimmering two-note crystalline retro 1990s synthesizer bell chord chime, gentle futuristic desktop alert, clean decay"
  "Quack|0.6|0.55|single short playful crisp duck quack sound effect, bright comical studio foley, dry, classic computer alert"
  "Boing|0.8|0.75|snappy playful metallic coiled spring boing sound effect, crisp resonant cartoon twang, short, dry, classic computer alert"
  "Temple Bell|1.0|0.95|single clear strike of a small bright bronze temple chime bell with a clean warm shimmering decay, dry, desktop alert"
  "Wild Eep|0.7|0.65|short quirky playful ascending retro computer synth chirp-honk alert sound, bright cheeky character, clean and dry"
)

for entry in "${SOUNDS[@]}"; do
  IFS='|' read -r name dur trim prompt <<< "${entry}"
  dst="${OUT}/${name}.wav"
  if [ "${FORCE}" != "1" ] && [ -s "${dst}" ]; then
    echo "= ${name}.wav exists (set FORCE=1 to regenerate)"
    continue
  fi

  tmp_mp3="$(mktemp "/tmp/s8_snd_XXXXXX.mp3")"
  tmp_wav="$(mktemp "/tmp/s8_snd_XXXXXX.wav")"
  dur="$(python3 -c 'import sys; print(max(0.5, min(22.0, float(sys.argv[1]))))' "${dur}")"
  echo "> Generating '${name}' (${dur}s) via ElevenLabs..."

  body="$(python3 -c 'import json,sys; print(json.dumps({"text": sys.argv[1], "duration_seconds": float(sys.argv[2]), "prompt_influence": 0.6}))' "${prompt}" "${dur}")"
  if ! curl -sS --fail-with-body -X POST "https://api.elevenlabs.io/v1/sound-generation" \
      -H "xi-api-key: ${ELEVENLABS_API_KEY}" \
      -H "Content-Type: application/json" \
      -d "${body}" \
      -o "${tmp_mp3}"; then
    echo "ERROR generating '${name}': $(head -c 400 "${tmp_mp3}")" >&2
    rm -f "${tmp_mp3}" "${tmp_wav}"
    exit 1
  fi

  # Trim leading/trailing silence gently, apply a brief fade-out to avoid end
  # clicks, peak-normalize for crisp 8-bit DAC dynamic range, and convert to
  # native Apple Sound Chip format: 22257 Hz, mono, unsigned 8-bit PCM WAV.
  fade_start="$(python3 -c 'import sys; print(max(0.05, float(sys.argv[1]) - 0.03))' "${trim}")"
  ffmpeg -y -hide_banner -loglevel error -i "${tmp_mp3}" \
    -af "silenceremove=start_periods=1:start_silence=0.01:start_threshold=-55dB,areverse,silenceremove=start_periods=1:start_silence=0.06:start_threshold=-55dB,areverse,atrim=0:${trim}" \
    -ar 22257 -ac 1 -c:a pcm_s16le "${tmp_wav}"

  # Fall back without silence trimming if a very brief percussive sound got eaten.
  frames="$(python3 -c 'import sys, wave; w=wave.open(sys.argv[1],"rb"); print(w.getnframes()); w.close()' "${tmp_wav}")"
  if [ "${frames}" -lt 2200 ]; then
    ffmpeg -y -hide_banner -loglevel error -i "${tmp_mp3}" \
      -af "atrim=0:${trim}" \
      -ar 22257 -ac 1 -c:a pcm_s16le "${tmp_wav}"
  fi

  python3 - "${tmp_wav}" "${dst}" << 'PYEOF'
import struct, sys, wave

src, dst = sys.argv[1], sys.argv[2]
with wave.open(src, "rb") as w:
  sr = w.getframerate()
  raw = w.readframes(w.getnframes())
samples = list(struct.unpack(f"<{len(raw) // 2}h", raw))
if not samples:
  raise SystemExit(f"empty audio in {src}")
# Trim near-silent outer tails gently while preserving attack and decay.
peak = max(abs(s) for s in samples) or 1
thresh = max(120, int(peak * 0.015))
lo = 0
while lo < len(samples) and abs(samples[lo]) < thresh:
  lo += 1
hi = len(samples)
while hi > lo and abs(samples[hi - 1]) < thresh:
  hi -= 1
lo = max(0, lo - 64)
hi = min(len(samples), hi + 440)
samples = samples[lo:hi]
# Apply a 20 ms linear fade-out so the tail lands cleanly on silence (0x80).
fade = min(len(samples) // 4, int(sr * 0.02))
for i in range(fade):
  idx = len(samples) - 1 - i
  samples[idx] = int(samples[idx] * (i / max(1, fade)))
# Normalize peak to ~88% full-scale 8-bit unsigned PCM (128 +/- 112).
peak = max(abs(s) for s in samples) or 1
scale = 112.0 / peak
u8 = bytearray(len(samples))
for i, s in enumerate(samples):
  v = int(round(128.0 + s * scale))
  u8[i] = 0 if v < 0 else (255 if v > 255 else v)
with wave.open(dst, "wb") as out:
  out.setnchannels(1)
  out.setsampwidth(1)
  out.setframerate(sr)
  out.writeframes(bytes(u8))
PYEOF
  chmod 644 "${dst}"
  rm -f "${tmp_mp3}" "${tmp_wav}"
done

echo
echo "Generated alert sounds in ${OUT}:"
ls -lh "${OUT}"/*.wav
