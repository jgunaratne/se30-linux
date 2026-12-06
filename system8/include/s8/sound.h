/* SPDX-License-Identifier: GPL-2.0 */
/*
 * PCM audio helpers shared between the window server's sound engine and
 * tests: loading WAV files into the Apple Sound Chip's native format
 * (22257 Hz, mono, unsigned 8-bit PCM), scaling by the classic 0..7 volume
 * curve, and writing standard WAV files.
 */
#ifndef S8_SOUND_H
#define S8_SOUND_H

#include <stddef.h>
#include <stdint.h>

#define S8_AUDIO_RATE		22257u	/* Apple Sound Chip native rate */
#define S8_AUDIO_MAX_SAMPLES	(S8_AUDIO_RATE * 10u)

typedef struct {
	uint8_t *samples;	/* unsigned 8-bit mono PCM (0x80 = silence) */
	size_t count;		/* number of samples at S8_AUDIO_RATE */
} S8Pcm;

/* Loads a RIFF/WAVE PCM file (8-bit unsigned or 16-bit signed, mono or
 * stereo, any positive sample rate) and converts it to S8_AUDIO_RATE 8-bit
 * unsigned mono. Returns 0 on success, -1 on error. */
int s8_wav_load_mem(const uint8_t *data, size_t len, S8Pcm *out);
int s8_wav_load_file(const char *path, S8Pcm *out);
void s8_pcm_free(S8Pcm *pcm);

/* Generates a short built-in fallback alert beep when no WAV files are on
 * disk. Returns 0 on success, -1 on allocation failure. */
int s8_pcm_fallback_beep(S8Pcm *out);

/* Fills a 256-entry lookup table mapping unsigned 8-bit PCM samples around
 * 0x80 for classic Macintosh volume levels 0..7. */
void s8_volume_lut(uint8_t lut[256], int volume);

/* Applies volume 0..7 to src[0..count-1] into dst (may alias src). */
void s8_pcm_scale(uint8_t *dst, const uint8_t *src, size_t count, int volume);

/* Appends PCM samples to a WAV file on disk, creating the RIFF header if the
 * file does not exist yet and updating its chunk sizes. Returns 0 or -1. */
int s8_wav_append_file(const char *path, const uint8_t *samples, size_t count,
		       uint32_t rate);

#endif
