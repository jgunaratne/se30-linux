/* SPDX-License-Identifier: GPL-2.0 */
/* Unit tests for System 8 WAV loading, resampling, volume scaling, and alert
 * sound assets. */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "s8/sound.h"

static int passed, failed;

static void check(const char *name, int ok)
{
	if (ok) {
		passed++;
		printf("  PASS  %s\n", name);
	} else {
		failed++;
		printf("  FAIL  %s\n", name);
	}
}

static void wr16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v & 0xFF);
	p[1] = (uint8_t)((v >> 8) & 0xFF);
}

static void wr32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v & 0xFF);
	p[1] = (uint8_t)((v >> 8) & 0xFF);
	p[2] = (uint8_t)((v >> 16) & 0xFF);
	p[3] = (uint8_t)((v >> 24) & 0xFF);
}

static uint8_t *make_wav(uint16_t format, uint16_t channels, uint32_t rate,
			 uint16_t bits, const void *pcm, size_t pcm_len,
			 size_t *out_len)
{
	size_t total = 44 + pcm_len;
	uint8_t *buf = calloc(1, total);

	if (!buf)
		return 0;
	memcpy(buf + 0, "RIFF", 4);
	wr32(buf + 4, (uint32_t)(36 + pcm_len));
	memcpy(buf + 8, "WAVE", 4);
	memcpy(buf + 12, "fmt ", 4);
	wr32(buf + 16, 16);
	wr16(buf + 20, format);
	wr16(buf + 22, channels);
	wr32(buf + 24, rate);
	wr32(buf + 28, rate * channels * (bits / 8));
	wr16(buf + 32, (uint16_t)(channels * (bits / 8)));
	wr16(buf + 34, bits);
	memcpy(buf + 36, "data", 4);
	wr32(buf + 40, (uint32_t)pcm_len);
	if (pcm && pcm_len)
		memcpy(buf + 44, pcm, pcm_len);
	*out_len = total;
	return buf;
}

static double pcm_rms(const uint8_t *s, size_t n)
{
	double sum = 0.0;
	size_t i;

	if (!n)
		return 0.0;
	for (i = 0; i < n; i++) {
		double v = (double)s[i] - 128.0;

		sum += v * v;
	}
	return sqrt(sum / (double)n);
}

static int pcm_peak(const uint8_t *s, size_t n)
{
	int pk = 0;
	size_t i;

	for (i = 0; i < n; i++) {
		int v = abs((int)s[i] - 128);

		if (v > pk)
			pk = v;
	}
	return pk;
}

static void test_wav_formats(void)
{
	/* 1. Native 22257 Hz 8-bit unsigned mono fast path. */
	uint8_t native[100];
	size_t len = 0, i;
	uint8_t *wav;
	S8Pcm pcm;

	for (i = 0; i < sizeof(native); i++)
		native[i] = (uint8_t)(64 + (i % 128));
	wav = make_wav(1, 1, S8_AUDIO_RATE, 8, native, sizeof(native), &len);
	check("native 22257 Hz u8 mono WAV loads exact bytes",
	      wav && s8_wav_load_mem(wav, len, &pcm) == 0 &&
	      pcm.count == sizeof(native) &&
	      memcmp(pcm.samples, native, sizeof(native)) == 0);
	s8_pcm_free(&pcm);
	free(wav);

	/* 2. 44100 Hz 16-bit signed mono downsampled to 22257 Hz. */
	int16_t s16_44k[4410];
	for (i = 0; i < 4410; i++)
		s16_44k[i] = (int16_t)(20000.0 * sin(2.0 * 3.14159265 * 440.0 *
						     (double)i / 44100.0));
	wav = make_wav(1, 1, 44100, 16, s16_44k, sizeof(s16_44k), &len);
	check("44100 Hz s16 mono WAV resamples cleanly to 22257 Hz",
	      wav && s8_wav_load_mem(wav, len, &pcm) == 0 &&
	      pcm.count >= 2220 && pcm.count <= 2232 &&
	      pcm_peak(pcm.samples, pcm.count) >= 70 &&
	      pcm_rms(pcm.samples, pcm.count) >= 45.0);
	s8_pcm_free(&pcm);
	free(wav);

	/* 3. 11025 Hz 16-bit signed stereo (left +16000, right +8000 -> avg +12000). */
	int16_t stereo[200];
	for (i = 0; i < 100; i++) {
		stereo[i * 2] = 16000;
		stereo[i * 2 + 1] = 8000;
	}
	wav = make_wav(1, 2, 11025, 16, stereo, sizeof(stereo), &len);
	check("11025 Hz s16 stereo WAV downmixes to mono and upsamples",
	      wav && s8_wav_load_mem(wav, len, &pcm) == 0 &&
	      pcm.count >= 198 && pcm.count <= 206 &&
	      abs((int)pcm.samples[pcm.count / 2] - (128 + 12000 / 256)) <= 2);
	s8_pcm_free(&pcm);
	free(wav);

	/* 4. Reject invalid / malformed WAVs cleanly. */
	check("rejects truncated buffer",
	      s8_wav_load_mem((const uint8_t *)"RIFF", 4, &pcm) < 0);
	wav = make_wav(3, 1, 22257, 8, native, sizeof(native), &len);
	check("rejects non-PCM format",
	      wav && s8_wav_load_mem(wav, len, &pcm) < 0);
	free(wav);
	wav = make_wav(1, 1, 22257, 24, native, sizeof(native), &len);
	check("rejects unsupported 24-bit WAV",
	      wav && s8_wav_load_mem(wav, len, &pcm) < 0);
	free(wav);
	wav = make_wav(1, 1, 22257, 8, native, 0, &len);
	check("rejects empty data chunk",
	      wav && s8_wav_load_mem(wav, len, &pcm) < 0);
	free(wav);
}

static void test_volume_and_append(void)
{
	S8Pcm beep;
	uint8_t lut[256];
	uint8_t scaled[64];
	uint8_t test_wave[64];
	double prev_rms = -1.0;
	int v, mono_inc = 1, i;

	check("fallback beep generates non-silent audio",
	      s8_pcm_fallback_beep(&beep) == 0 && beep.count > 4000 &&
	      pcm_peak(beep.samples, beep.count) > 40);
	s8_pcm_free(&beep);

	for (i = 0; i < 64; i++)
		test_wave[i] = (uint8_t)(128 + ((i & 1) ? 100 : -100));

	s8_volume_lut(lut, 0);
	for (i = 0; i < 256; i++)
		if (lut[i] != 0x80)
			mono_inc = 0;
	check("volume 0 maps all samples to silence (0x80)", mono_inc);

	mono_inc = 1;
	for (v = 0; v <= 7; v++) {
		double r;

		s8_pcm_scale(scaled, test_wave, sizeof(test_wave), v);
		r = pcm_rms(scaled, sizeof(scaled));
		if (r <= prev_rms)
			mono_inc = 0;
		prev_rms = r;
	}
	check("volume levels 0..7 are strictly monotonic in RMS", mono_inc);

	s8_volume_lut(lut, 7);
	mono_inc = 1;
	for (i = 0; i < 256; i++)
		if (lut[i] != (uint8_t)i)
			mono_inc = 0;
	check("volume 7 is full-scale identity", mono_inc);

	/* Test WAV append & reload roundtrip. */
	{
		char path[] = "/tmp/s8_sound_unit_XXXXXX";
		int fd = mkstemp(path);
		S8Pcm reloaded;

		if (fd >= 0)
			close(fd);
		unlink(path);
		check("s8_wav_append_file concatenates two clips cleanly",
		      s8_wav_append_file(path, test_wave, 64, S8_AUDIO_RATE) == 0 &&
		      s8_wav_append_file(path, test_wave, 32, S8_AUDIO_RATE) == 0 &&
		      s8_wav_load_file(path, &reloaded) == 0 &&
		      reloaded.count == 96 &&
		      memcmp(reloaded.samples, test_wave, 64) == 0 &&
		      memcmp(reloaded.samples + 64, test_wave, 32) == 0);
		s8_pcm_free(&reloaded);
		unlink(path);
	}
}

static void test_elevenlabs_assets(const char *sounds_dir)
{
	static const char *const names[] = {
		"Boing", "Droplet", "Indigo", "Marimba",
		"Quack", "Simple Beep", "Temple Bell", "Wild Eep",
	};
	S8Pcm loaded[8];
	int i, j, all_ok = 1, all_distinct = 1;

	memset(loaded, 0, sizeof(loaded));
	for (i = 0; i < 8; i++) {
		char path[512];

		snprintf(path, sizeof(path), "%s/%s.wav", sounds_dir, names[i]);
		if (s8_wav_load_file(path, &loaded[i]) != 0 ||
		    loaded[i].count < 4000 ||
		    pcm_peak(loaded[i].samples, loaded[i].count) < 80 ||
		    pcm_rms(loaded[i].samples, loaded[i].count) < 8.0) {
			printf("    bad asset: %s (count=%zu peak=%d rms=%.1f)\n",
			       path, loaded[i].count,
			       pcm_peak(loaded[i].samples, loaded[i].count),
			       pcm_rms(loaded[i].samples, loaded[i].count));
			all_ok = 0;
		}
	}
	check("all 8 ElevenLabs alert WAV assets load cleanly and are non-silent",
	      all_ok);

	for (i = 0; i < 8; i++) {
		for (j = i + 1; j < 8; j++) {
			size_t cmp = loaded[i].count < loaded[j].count
					     ? loaded[i].count
					     : loaded[j].count;

			if (cmp > 0 &&
			    memcmp(loaded[i].samples, loaded[j].samples,
				   cmp) == 0)
				all_distinct = 0;
		}
	}
	check("all 8 alert sounds have distinct waveforms", all_distinct);

	for (i = 0; i < 8; i++)
		s8_pcm_free(&loaded[i]);
}

int main(int argc, char **argv)
{
	const char *sounds_dir = argc > 1 ? argv[1] : "system8/sounds";

	printf("System 8 Sound unit tests:\n");
	test_wav_formats();
	test_volume_and_append();
	test_elevenlabs_assets(sounds_dir);
	printf("%d/%d checks passed\n", passed, passed + failed);
	return failed ? 1 : 0;
}
