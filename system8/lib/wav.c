/* SPDX-License-Identifier: GPL-2.0 */
/* WAV loader/writer and 8-bit unsigned PCM helpers for System 8 audio. */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

#include "s8/sound.h"

static uint16_t rd16_le(const uint8_t *p)
{
	return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t rd32_le(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void wr16_le(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v & 0xFF);
	p[1] = (uint8_t)((v >> 8) & 0xFF);
}

static void wr32_le(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v & 0xFF);
	p[1] = (uint8_t)((v >> 8) & 0xFF);
	p[2] = (uint8_t)((v >> 16) & 0xFF);
	p[3] = (uint8_t)((v >> 24) & 0xFF);
}

static uint8_t clamp_u8(int v)
{
	if (v < 0)
		return 0;
	if (v > 255)
		return 255;
	return (uint8_t)v;
}

static int read_mono_s16(const uint8_t *src, size_t frame, int channels,
			 int bits)
{
	if (bits == 8) {
		size_t off = frame * (size_t)channels;
		int sum = 0, ch;

		for (ch = 0; ch < channels; ch++)
			sum += ((int)src[off + ch] - 128) << 8;
		return sum / channels;
	} else {
		size_t off = frame * (size_t)channels * 2u;
		int sum = 0, ch;

		for (ch = 0; ch < channels; ch++) {
			int16_t s = (int16_t)rd16_le(src + off + ch * 2u);

			sum += (int)s;
		}
		return sum / channels;
	}
}

int s8_wav_load_mem(const uint8_t *data, size_t len, S8Pcm *out)
{
	size_t pos = 12;
	int have_fmt = 0, have_data = 0;
	uint16_t format = 0, channels = 0, bits = 0;
	uint32_t rate = 0;
	const uint8_t *pcm = 0;
	size_t pcm_bytes = 0;
	size_t frame_bytes, src_frames, dst_frames, i;
	uint8_t *buf;

	memset(out, 0, sizeof(*out));
	if (!data || len < 44)
		return -1;
	if (memcmp(data, "RIFF", 4) || memcmp(data + 8, "WAVE", 4))
		return -1;

	while (pos + 8 <= len) {
		const uint8_t *hdr = data + pos;
		uint32_t csize = rd32_le(hdr + 4);
		size_t body = pos + 8;

		if (csize > len - body)
			csize = (uint32_t)(len - body);
		if (!memcmp(hdr, "fmt ", 4) && csize >= 16) {
			format = rd16_le(data + body + 0);
			channels = rd16_le(data + body + 2);
			rate = rd32_le(data + body + 4);
			bits = rd16_le(data + body + 14);
			have_fmt = 1;
		} else if (!memcmp(hdr, "data", 4)) {
			pcm = data + body;
			pcm_bytes = csize;
			have_data = 1;
		}
		pos = body + csize + (csize & 1u);
	}

	if (!have_fmt || !have_data || format != 1 ||
	    (channels != 1 && channels != 2) ||
	    (bits != 8 && bits != 16) ||
	    rate < 2000 || rate > 96000)
		return -1;

	frame_bytes = (size_t)channels * (size_t)(bits / 8);
	src_frames = pcm_bytes / frame_bytes;
	if (src_frames == 0)
		return -1;

	/* Fast path: already native ASC format (22257 Hz, 8-bit unsigned mono). */
	if (rate == S8_AUDIO_RATE && channels == 1 && bits == 8) {
		if (src_frames > S8_AUDIO_MAX_SAMPLES)
			src_frames = S8_AUDIO_MAX_SAMPLES;
		buf = malloc(src_frames);
		if (!buf)
			return -1;
		memcpy(buf, pcm, src_frames);
		out->samples = buf;
		out->count = src_frames;
		return 0;
	}

	dst_frames = (size_t)(((uint64_t)src_frames * S8_AUDIO_RATE + rate / 2)
			      / rate);
	if (dst_frames == 0)
		return -1;
	if (dst_frames > S8_AUDIO_MAX_SAMPLES)
		dst_frames = S8_AUDIO_MAX_SAMPLES;

	buf = malloc(dst_frames);
	if (!buf)
		return -1;

	/* Linear interpolation resampling + mono downmix + 8-bit conversion. */
	for (i = 0; i < dst_frames; i++) {
		uint64_t scaled = ((uint64_t)i * rate << 16) / S8_AUDIO_RATE;
		size_t idx = (size_t)(scaled >> 16);
		uint32_t frac = (uint32_t)(scaled & 0xFFFFu);
		int s0, s1, interp;

		if (idx >= src_frames)
			idx = src_frames - 1;
		s0 = read_mono_s16(pcm, idx, channels, bits);
		s1 = (idx + 1 < src_frames)
			     ? read_mono_s16(pcm, idx + 1, channels, bits)
			     : s0;
		interp = s0 + (int)(((int64_t)(s1 - s0) * (int64_t)frac) >> 16);
		buf[i] = clamp_u8(128 + ((interp + 128) >> 8));
	}

	out->samples = buf;
	out->count = dst_frames;
	return 0;
}

int s8_wav_load_file(const char *path, S8Pcm *out)
{
	struct stat st;
	uint8_t *raw;
	int fd, rc;
	ssize_t got = 0;

	memset(out, 0, sizeof(*out));
	fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return -1;
	if (fstat(fd, &st) || st.st_size < 44 || st.st_size > 4 * 1024 * 1024) {
		close(fd);
		return -1;
	}
	raw = malloc((size_t)st.st_size);
	if (!raw) {
		close(fd);
		return -1;
	}
	while (got < st.st_size) {
		ssize_t n = read(fd, raw + got, (size_t)(st.st_size - got));

		if (n <= 0)
			break;
		got += n;
	}
	close(fd);
	rc = (got == st.st_size) ? s8_wav_load_mem(raw, (size_t)got, out) : -1;
	free(raw);
	return rc;
}

void s8_pcm_free(S8Pcm *pcm)
{
	if (!pcm)
		return;
	free(pcm->samples);
	pcm->samples = 0;
	pcm->count = 0;
}

int s8_pcm_fallback_beep(S8Pcm *out)
{
	/* Warm 523 Hz (C5) triangle-like chime with smooth attack/decay, 0.25s. */
	const size_t n = S8_AUDIO_RATE / 4;
	const uint32_t period = S8_AUDIO_RATE / 523u;
	uint8_t *buf = malloc(n);
	size_t i;

	memset(out, 0, sizeof(*out));
	if (!buf)
		return -1;
	for (i = 0; i < n; i++) {
		uint32_t ph = (uint32_t)(i % period);
		int tri = (ph < period / 2)
				  ? (int)(ph * 4 * 96 / period) - 96
				  : 96 - (int)((ph - period / 2) * 4 * 96 / period);
		int env = 256;

		if (i < 220)
			env = (int)(i * 256 / 220);
		else if (i > n / 3)
			env = (int)((n - i) * 256 / (n - n / 3));
		buf[i] = clamp_u8(128 + ((tri * env) >> 8));
	}
	out->samples = buf;
	out->count = n;
	return 0;
}

void s8_volume_lut(uint8_t lut[256], int volume)
{
	/* Classic Macintosh 0..7 volume steps with gentle perceptual curve. */
	static const uint8_t gain[8] = { 0, 36, 64, 96, 132, 172, 214, 255 };
	int g, i;

	if (volume < 0)
		volume = 0;
	if (volume > 7)
		volume = 7;
	g = gain[volume];
	for (i = 0; i < 256; i++) {
		int s = ((i - 128) * g) / 255;

		lut[i] = clamp_u8(128 + s);
	}
}

void s8_pcm_scale(uint8_t *dst, const uint8_t *src, size_t count, int volume)
{
	uint8_t lut[256];
	size_t i;

	s8_volume_lut(lut, volume);
	for (i = 0; i < count; i++)
		dst[i] = lut[src[i]];
}

int s8_wav_append_file(const char *path, const uint8_t *samples, size_t count,
		       uint32_t rate)
{
	uint8_t hdr[44];
	struct stat st;
	uint32_t data_bytes = 0;
	int fd;

	fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
	if (fd < 0)
		return -1;
	if (fstat(fd, &st)) {
		close(fd);
		return -1;
	}
	if (st.st_size < 44) {
		memset(hdr, 0, sizeof(hdr));
		memcpy(hdr + 0, "RIFF", 4);
		wr32_le(hdr + 4, 36u);
		memcpy(hdr + 8, "WAVE", 4);
		memcpy(hdr + 12, "fmt ", 4);
		wr32_le(hdr + 16, 16u);
		wr16_le(hdr + 20, 1u);		/* PCM */
		wr16_le(hdr + 22, 1u);		/* mono */
		wr32_le(hdr + 24, rate);
		wr32_le(hdr + 28, rate);	/* byte rate */
		wr16_le(hdr + 32, 1u);		/* block align */
		wr16_le(hdr + 34, 8u);		/* bits per sample */
		memcpy(hdr + 36, "data", 4);
		wr32_le(hdr + 40, 0u);
		if (lseek(fd, 0, SEEK_SET) < 0 ||
		    write(fd, hdr, sizeof(hdr)) != (ssize_t)sizeof(hdr)) {
			close(fd);
			return -1;
		}
		data_bytes = 0;
	} else {
		if (pread(fd, hdr, sizeof(hdr), 0) != (ssize_t)sizeof(hdr)) {
			close(fd);
			return -1;
		}
		data_bytes = rd32_le(hdr + 40);
		if (lseek(fd, (off_t)(44u + data_bytes), SEEK_SET) < 0) {
			close(fd);
			return -1;
		}
	}

	if (count > 0) {
		size_t off = 0;

		while (off < count) {
			ssize_t n = write(fd, samples + off, count - off);

			if (n <= 0) {
				close(fd);
				return -1;
			}
			off += (size_t)n;
		}
		data_bytes += (uint32_t)count;
	}

	wr32_le(hdr + 4, 36u + data_bytes);
	wr32_le(hdr + 40, data_bytes);
	if (pwrite(fd, hdr, sizeof(hdr), 0) != (ssize_t)sizeof(hdr)) {
		close(fd);
		return -1;
	}
	close(fd);
	return 0;
}
