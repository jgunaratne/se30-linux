/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Sound engine for System 8's window server.
 *
 * Drives three output backends behind one small interface:
 *   asc       Macintosh Apple Sound Chip (ASC) / Enhanced ASC (EASC) via
 *             /dev/mem (0x50F14000 on SE/30, IIx, IIcx, Quadra 800; 0x50010000
 *             on IIfx). Streams 22257 Hz unsigned 8-bit PCM from a persistent
 *             worker process so playback never stalls window painting.
 *   host      Native Linux audio via pw-play, paplay, or aplay (when trying
 *             System 8 on the host desktop).
 *   wav:PATH  Appends volume-scaled 22257 Hz 8-bit WAV audio to PATH, for
 *             deterministic host tests.
 *   null      No audio hardware; tracks configuration and playback stats and
 *             flashes the menu bar on alerts.
 *
 * Alert sounds are WAV files in <root>/System Folder/Sounds/. Settings live
 * in <root>/System Folder/Preferences/Sound.
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include "server.h"
#include "s8/sound.h"

/* Apple Sound Chip / Enhanced ASC register offsets (8 KB window). */
#define ASC_PHYS_DEFAULT	0x50F14000UL
#define ASC_PHYS_IIFX		0x50010000UL
#define ASC_MAP_SIZE		0x2000u

#define ASC_FIFO_A		0x000
#define ASC_FIFO_B		0x400
#define ASC_VERSION		0x800
#define ASC_MODE		0x801
#define ASC_CONTROL		0x802
#define ASC_FIFOMODE		0x803
#define ASC_FIFOIRQ		0x804
#define ASC_VOLUME		0x806
#define ASC_CLOCK		0x807

/* Enhanced ASC (Quadra / EASC, version >= 0x10) extended registers. */
#define EASC_PLAYREC		0x80A
#define EASC_INT_MASK		0x80F
#define EASC_FIFO_A_CTRL	0xF04
#define EASC_FIFO_A_EXT		0xF08
#define EASC_FIFO_A_IRQ		0xF09
#define EASC_FIFO_B_CTRL	0xF24
#define EASC_FIFO_B_EXT		0xF28
#define EASC_FIFO_B_IRQ		0xF29

#define ASC_IRQ_A_HALF		0x01
#define ASC_IRQ_A_FULLEMPTY	0x02

#define ASC_PREFILL		920u	/* > 511, well below 1023 */
#define ASC_REFILL_ORIG		512u	/* original ASC: 0..511 + 512 = 512..1023 */
#define ASC_REFILL_EASC		400u	/* EASC: 511 + 400 = 911 < 1023 */
#define ASC_PROACTIVE		100u	/* EASC: 911 + 100 = 1011 < 1023 */
#define ASC_TAIL_SILENCE	1024u	/* flushes full 1 KB FIFO before stop */
#define ASC_RING_SIZE		16384u	/* ~0.73 s live PCM ring buffer */
/* Live PCM comes a 60 Hz frame (370 samples) at a time from a program that
 * the kernel's 10 ms clock, and the window server's painting, let run late
 * by a few frames, which it then makes up (classic/mem.c, vm_ticks_refresh).
 * Playing is held back until this much is waiting, so that late frames find
 * the chip still fed; if the ring runs dry all the same, it is held again. */
#define ASC_RING_CUSHION	1110u	/* three frames, 50 ms */
#define ASC_RING_HOLD_MS	75	/* ... or what there is after this long */
/* More than this waiting is latency: the producer's clock runs faster than
 * the chip's, or frames arrived in a burst. Skip ahead to the cushion. */
#define ASC_RING_HIGH		3330u	/* nine frames, 150 ms */
#define ASC_WAV_CACHE_MAX	65536u	/* cache small alert WAVs off slow SCSI */

enum {
	BE_NONE,
	BE_ASC,
	BE_HOST,
	BE_WAV,
};

enum {
	WCMD_PLAY = 1,
	WCMD_VOLUME,
	WCMD_PCM,
	WCMD_QUIT,
};

typedef struct {
	uint8_t cmd;
	uint8_t volume;
	uint16_t len;
	union {
		char path[S8_PATH_MAX + 64];
		uint8_t pcm[S8_SOUND_PCM_MAX];
	} u;
} WorkerCmd;

S8SoundCfg sound_cfg = {
	S8_SOUND_VOL_DEFAULT, 0, 0, 0, "Simple Beep"
};

static int backend = BE_NONE;
static char backend_desc[64] = "none";
static unsigned long asc_phys_addr = ASC_PHYS_DEFAULT;
static char wav_out_path[S8_PATH_MAX + 64];
static char host_player[64];

static int worker_fd = -1;
static pid_t worker_pid = -1;

/* Live PCM does not have to come through the server. Beside the server's
 * socket there is a named pipe, PATH.pcm, that programs write 22257 Hz
 * 8-bit samples into (lib/app.c, s8_sound_pcm) and the worker reads: a
 * 60 Hz stream then costs one write and one read a frame, where by way of
 * the server it was a message, a wake of the server, a second message and
 * a wake of the worker, which a 16 MHz 68030 cannot afford 60 times a
 * second. It is there only with a chip to play on; without it, programs
 * send S8_C_SOUND_PCM as before. */
static char socket_path[108];
static char pcm_pipe_path[sizeof(socket_path) + 8];
static int pcm_pipe_fd = -1;

/* How live playback is holding up, kept where both the server and its
 * worker process can see it (shared anonymous memory, mapped before the
 * fork) and reported by "s8ctl sound". */
typedef struct {
	uint32_t starts;	/* times the chip was started from idle */
	uint32_t gaps;		/* holes: silence fed between two sounds */
	uint32_t gap_samples;	/* ... and how many samples of it */
	uint32_t fifo_empty;	/* times the chip's FIFO was found run dry */
	uint32_t trimmed;	/* samples skipped to bound latency */
	uint32_t direct;	/* samples that came by the PCM pipe */
	uint32_t dropped;	/* PCM messages the worker's pipe refused */
} SoundStats;

static SoundStats stats_fallback;
static SoundStats *wstats = &stats_fallback;

static void stats_map(void)
{
	void *p;

	if (wstats != &stats_fallback) {
		memset(wstats, 0, sizeof(*wstats));
		return;
	}
	p = mmap(0, sizeof(SoundStats), PROT_READ | PROT_WRITE,
		 MAP_SHARED | MAP_ANONYMOUS, -1, 0);
	if (p != MAP_FAILED)
		wstats = p;
}

static char sound_names[S8_SOUNDS_MAX][S8_SOUND_NAME_MAX];
static int nsound_names;

static unsigned play_count;
static unsigned flash_count;
static unsigned long pcm_samples_count;
static char last_played[S8_SOUND_NAME_MAX];
static uint32_t playing_until_ms;

/* ---- alert sound discovery & preferences ---- */

static int cmp_name(const void *a, const void *b)
{
	return strcasecmp((const char *)a, (const char *)b);
}

static void sounds_dir(char *buf, int size)
{
	snprintf(buf, size, "%s/System Folder/Sounds", root_prefix());
}

static void sound_file_path(const char *name, char *buf, int size)
{
	char dir[S8_PATH_MAX + 32];

	sounds_dir(dir, sizeof(dir));
	snprintf(buf, size, "%s/%s.wav", dir, name);
}

static int valid_sound_name(const char *name)
{
	if (!name || !*name)
		return 0;
	if (strchr(name, '/') || strstr(name, ".."))
		return 0;
	return 1;
}

void sound_rescan(void)
{
	char dir[S8_PATH_MAX + 32];
	DIR *d;
	struct dirent *de;

	nsound_names = 0;
	sounds_dir(dir, sizeof(dir));
	d = opendir(dir);
	if (d) {
		while ((de = readdir(d)) && nsound_names < S8_SOUNDS_MAX) {
			size_t len = strlen(de->d_name);

			if (de->d_name[0] == '.' || len <= 4 ||
			    strcasecmp(de->d_name + len - 4, ".wav"))
				continue;
			len -= 4;
			if (len >= S8_SOUND_NAME_MAX)
				len = S8_SOUND_NAME_MAX - 1;
			memcpy(sound_names[nsound_names], de->d_name, len);
			sound_names[nsound_names][len] = 0;
			nsound_names++;
		}
		closedir(d);
	}
	if (nsound_names > 1)
		qsort(sound_names, (size_t)nsound_names, S8_SOUND_NAME_MAX,
		      cmp_name);
	if (nsound_names == 0) {
		snprintf(sound_names[0], S8_SOUND_NAME_MAX, "Simple Beep");
		nsound_names = 1;
	}
}

static int sound_exists(const char *name)
{
	int i;

	if (!valid_sound_name(name))
		return 0;
	for (i = 0; i < nsound_names; i++)
		if (!strcmp(sound_names[i], name))
			return 1;
	return 0;
}

static void pick_valid_alert(void)
{
	if (sound_exists(sound_cfg.alert))
		return;
	if (sound_exists("Simple Beep")) {
		snprintf(sound_cfg.alert, sizeof(sound_cfg.alert),
			 "Simple Beep");
		return;
	}
	snprintf(sound_cfg.alert, sizeof(sound_cfg.alert), "%s",
		 sound_names[0]);
}

static void sound_prefs_path(char *path, int size, int make_dir)
{
	snprintf(path, size, "%s/System Folder/Preferences", root_prefix());
	if (make_dir)
		mkdir(path, 0755);
	snprintf(path, size, "%s/System Folder/Preferences/Sound",
		 root_prefix());
}

void sound_prefs_load(void)
{
	char path[S8_PATH_MAX + 64], line[128];
	int vol = S8_SOUND_VOL_DEFAULT, muted = 0;
	char alert[S8_SOUND_NAME_MAX] = "Simple Beep";
	FILE *f;

	sound_rescan();
	sound_prefs_path(path, sizeof(path), 0);
	f = fopen(path, "r");
	while (f && fgets(line, sizeof(line), f)) {
		char *nl = strpbrk(line, "\r\n");

		if (nl)
			*nl = 0;
		if (!strncmp(line, "volume=", 7))
			vol = atoi(line + 7);
		else if (!strncmp(line, "muted=", 6))
			muted = atoi(line + 6);
		else if (!strncmp(line, "alert=", 6) && line[6])
			snprintf(alert, sizeof(alert), "%s", line + 6);
	}
	if (f)
		fclose(f);
	if (vol < S8_SOUND_VOL_MIN)
		vol = S8_SOUND_VOL_MIN;
	if (vol > S8_SOUND_VOL_MAX)
		vol = S8_SOUND_VOL_MAX;
	sound_cfg.volume = (uint8_t)vol;
	sound_cfg.muted = (muted || vol == 0) ? 1 : 0;
	snprintf(sound_cfg.alert, sizeof(sound_cfg.alert), "%s", alert);
	pick_valid_alert();
}

static void sound_prefs_save(void)
{
	char path[S8_PATH_MAX + 64];
	FILE *f;

	sound_prefs_path(path, sizeof(path), 1);
	f = fopen(path, "w");
	if (!f)
		return;
	fprintf(f, "volume=%u\nmuted=%u\nalert=%s\n",
		sound_cfg.volume, sound_cfg.muted, sound_cfg.alert);
	fclose(f);
}

/* ---- Apple Sound Chip (ASC / EASC) playback in worker ---- */

static uint8_t asc_vol_reg(int volume)
{
	if (volume <= 0)
		return 0;
	if (volume > 7)
		volume = 7;
	/* Bits 5..7 drive the Sony sound chip; bits 2..4 drive internal ASC. */
	return (uint8_t)(((volume & 7) << 5) | ((volume & 7) << 2));
}

static int read_exact_cmd(int fd, WorkerCmd *cmd)
{
	size_t got = 0;
	char *p = (char *)cmd;

	while (got < sizeof(*cmd)) {
		ssize_t n = read(fd, p + got, sizeof(*cmd) - got);

		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			return -1;
		got += (size_t)n;
	}
	return 0;
}

/* Resets ASC/EASC to classic 8-bit unsigned PCM FIFO mode with IRQs off.
 * On Quadra 800 ROM boot, the startup chime leaves EASC extended FIFO mode
 * and per-channel IRQs (0x80A, 0xF08/0xF28, 0xF09/0xF29) enabled, which
 * otherwise triggers an unhandled level-5 autovector 29 (IRQ 116) storm. */
static void asc_reset_chip(volatile uint8_t *asc)
{
	asc[ASC_MODE] = 0;
	if (asc[ASC_VERSION] & 0xF0) {
		asc[EASC_PLAYREC] = 0;
		asc[EASC_INT_MASK] = 0;
		asc[EASC_FIFO_A_EXT] = 0;
		asc[EASC_FIFO_B_EXT] = 0;
		asc[EASC_FIFO_A_IRQ] = 0;
		asc[EASC_FIFO_B_IRQ] = 0;
		asc[EASC_FIFO_A_CTRL] = 0;
		asc[EASC_FIFO_A_CTRL + 1] = 0;
		asc[EASC_FIFO_B_CTRL] = 0;
		asc[EASC_FIFO_B_CTRL + 1] = 0;
	}
	asc[ASC_FIFOMODE] = 0x80;
	asc[ASC_FIFOMODE] = 0x00;
	(void)asc[ASC_FIFOIRQ];
}

typedef struct {
	uint8_t data[ASC_RING_SIZE];
	size_t head;
	size_t tail;
	size_t used;
	int hold;		/* not played from until the cushion is there */
	uint32_t hold_ms;	/* when the first of what is held arrived, or 0 */
} PcmRing;

static void ring_clear(PcmRing *r)
{
	r->head = r->tail = r->used = 0;
	r->hold = 1;
	r->hold_ms = 0;
}

static void ring_push(PcmRing *r, const uint8_t *src, size_t n)
{
	size_t first;

	if (n >= ASC_RING_SIZE) {
		src += n - ASC_RING_SIZE;
		n = ASC_RING_SIZE;
		ring_clear(r);
	}
	if (r->used + n > ASC_RING_SIZE) {
		size_t drop = r->used + n - ASC_RING_SIZE;

		r->head = (r->head + drop) % ASC_RING_SIZE;
		r->used -= drop;
	}
	first = ASC_RING_SIZE - r->tail;
	if (first > n)
		first = n;
	memcpy(r->data + r->tail, src, first);
	memcpy(r->data, src + first, n - first);
	r->tail = (r->tail + n) % ASC_RING_SIZE;
	r->used += n;
	if (r->used > ASC_RING_HIGH) {
		size_t skip = r->used - ASC_RING_CUSHION - 370u;

		r->head = (r->head + skip) % ASC_RING_SIZE;
		r->used -= skip;
		wstats->trimmed += (uint32_t)skip;
	}
	if (r->hold && !r->hold_ms)
		r->hold_ms = now_ms() | 1u;
}

/* Lets a held ring play once its cushion has gathered (a larger one when
 * the chip is idle, since its FIFO is then primed out of the ring too), or
 * when what there is has waited long enough: a short sound is all there. */
static void ring_release(PcmRing *r, size_t cushion)
{
	if (!r->hold || !r->used)
		return;
	if (r->used >= cushion ||
	    (int32_t)(now_ms() - r->hold_ms) >= ASC_RING_HOLD_MS)
		r->hold = 0;
}

static uint8_t next_mixed_sample(S8Pcm *clip, size_t *clip_pos, PcmRing *ring,
				 int *had_audio)
{
	int have_c = (*clip_pos < clip->count);
	int have_r = (ring->used > 0 && !ring->hold);
	uint8_t a = 0x80, b = 0x80;

	if (have_c)
		a = clip->samples[(*clip_pos)++];
	if (have_r) {
		b = ring->data[ring->head];
		ring->head = (ring->head + 1u) % ASC_RING_SIZE;
		if (--ring->used == 0) {
			ring->hold = 1;
			ring->hold_ms = 0;
		}
	}
	if (!have_c && !have_r) {
		*had_audio = 0;
		return 0x80;
	}
	*had_audio = 1;
	if (have_c && have_r) {
		int v = (int)a + (int)b - 128;

		if (v < 0)
			v = 0;
		if (v > 255)
			v = 255;
		return (uint8_t)v;
	}
	return have_c ? a : b;
}

/* Enters classic 8-bit unsigned PCM stereo FIFO mode in the hardware-verified
 * order (ASCTester): preserve bit 0 (ANAPWM) set by the Mac ROM, enter FIFO
 * mode, then strobe FIFO clear and drain any clear status bits. */
static void asc_start_fifo(volatile uint8_t *asc, uint8_t asc_ctrl, int vol)
{
	asc_reset_chip(asc);
	asc[ASC_CLOCK] = 0;		/* 22257 Hz native */
	asc[ASC_CONTROL] = asc_ctrl;	/* stereo, preserving ROM ANAPWM bit */
	asc[ASC_VOLUME] = asc_vol_reg(vol);
	asc[ASC_MODE] = 1;
	asc[ASC_FIFOMODE] = 0x80;
	asc[ASC_FIFOMODE] = 0x00;
	(void)asc[ASC_FIFOIRQ];
}

/* Softens an abrupt DC step at the start of an alert WAV (~1.4 ms ramp). */
static void pcm_soft_attack(S8Pcm *pcm)
{
	size_t i, ramp = 32;

	if (!pcm || !pcm->samples || pcm->count < 2)
		return;
	if (pcm->samples[0] >= 120 && pcm->samples[0] <= 136)
		return;
	if (ramp > pcm->count)
		ramp = pcm->count;
	for (i = 0; i < ramp; i++) {
		int d = (int)pcm->samples[i] - 128;

		pcm->samples[i] = (uint8_t)(128 + (d * (int)i) / (int)ramp);
	}
}

static void asc_ramp_silence_stop(volatile uint8_t *asc, uint8_t last_sample)
{
	int i;

	asc[ASC_VOLUME] = 0;
	if (last_sample != 0x80) {
		for (i = 1; i <= 32; i++) {
			int v = (int)last_sample +
				((128 - (int)last_sample) * i) / 32;

			asc[ASC_FIFO_A] = (uint8_t)v;
			asc[ASC_FIFO_B] = (uint8_t)v;
		}
	}
	asc[ASC_MODE] = 0;
	(void)asc[ASC_FIFOIRQ];
}

static void asc_feed(volatile uint8_t *asc, S8Pcm *clip, size_t *clip_pos,
		     PcmRing *ring, size_t n, size_t *tail_silence,
		     uint8_t *last_sample)
{
	size_t i = 0;

	while (i < n) {
		int had = 0;
		uint8_t s;

		/* Nothing to mix with: straight from the ring to the chip,
		 * a run at a time. This is what a game's sound comes to,
		 * 22257 times a second. */
		if (*clip_pos >= clip->count && ring->used && !ring->hold) {
			size_t run = n - i, k;
			const uint8_t *p = ring->data + ring->head;

			if (run > ring->used)
				run = ring->used;
			if (run > ASC_RING_SIZE - ring->head)
				run = ASC_RING_SIZE - ring->head;
			for (k = 0; k < run; k++) {
				s = p[k];
				asc[ASC_FIFO_A] = s;
				asc[ASC_FIFO_B] = s;
			}
			*last_sample = p[run - 1];
			ring->head = (ring->head + run) % ASC_RING_SIZE;
			ring->used -= run;
			if (!ring->used) {
				ring->hold = 1;
				ring->hold_ms = 0;
			}
			if (*tail_silence) {
				wstats->gaps++;
				wstats->gap_samples += (uint32_t)*tail_silence;
				*tail_silence = 0;
			}
			i += run;
			continue;
		}
		s = next_mixed_sample(clip, clip_pos, ring, &had);
		asc[ASC_FIFO_A] = s;
		asc[ASC_FIFO_B] = s;
		*last_sample = s;
		if (had) {
			if (*tail_silence) {
				wstats->gaps++;
				wstats->gap_samples += (uint32_t)*tail_silence;
			}
			*tail_silence = 0;
		} else {
			(*tail_silence)++;
		}
		i++;
	}
}

static void asc_worker_loop(int cmd_fd, int pcm_fd, volatile uint8_t *asc)
{
	PcmRing ring;
	S8Pcm clip = { 0, 0 };
	S8Pcm cache_pcm = { 0, 0 };
	char cache_path[S8_PATH_MAX + 64];
	size_t clip_pos = 0, tail_silence = 0;
	int active = 0, cur_vol = S8_SOUND_VOL_DEFAULT, proactive_done = 0;
	int underflow_probed = 0, blind_refills = 0;
	uint8_t last_sample = 0x80;
	uint8_t ver = asc[ASC_VERSION];
	int is_easc = (ver & 0xF0) != 0;
	/* Preserve bit 0 (ANAPWM) configured by the Mac ROM; select stereo. */
	uint8_t asc_ctrl = (uint8_t)((asc[ASC_CONTROL] & 0x01u) | 0x02u);
	uint32_t last_feed = 0, last_half_ms = 0;
	struct sched_param sp;

	memset(&ring, 0, sizeof(ring));
	ring_clear(&ring);
	cache_path[0] = 0;
	memset(&sp, 0, sizeof(sp));
	sp.sched_priority = 50;
	if (sched_setscheduler(0, SCHED_FIFO, &sp) < 0) {
		if (nice(-10) < 0) {
			/* best effort */
		}
	}

	asc_reset_chip(asc);

	for (;;) {
		struct pollfd pfd = { cmd_fd, POLLIN, 0 };
		struct pollfd both[2] = { { cmd_fd, POLLIN, 0 },
					  { pcm_fd, POLLIN, 0 } };
		int timeout = active ? 1 : (ring.used > 0 ? 10 : -1);
		int quit = 0;

		/* While the chip plays, this loop comes round every clock
		 * tick as it is, and takes what is in the PCM pipe then:
		 * only when idle does a frame arriving have to wake it. */
		if (poll(both, (pcm_fd >= 0 && !active) ? 2 : 1, timeout) > 0)
			pfd.revents = both[0].revents;
		if (pfd.revents & (POLLIN | POLLHUP)) {
			do {
				WorkerCmd cmd;

				if (read_exact_cmd(cmd_fd, &cmd) < 0 ||
				    cmd.cmd == WCMD_QUIT) {
					quit = 1;
					break;
				}
				if (cmd.cmd == WCMD_VOLUME) {
					cur_vol = cmd.volume;
					if (active)
						asc[ASC_VOLUME] =
							asc_vol_reg(cur_vol);
					if (cur_vol == 0) {
						if (active) {
							asc_ramp_silence_stop(
								asc,
								last_sample);
							last_sample = 0x80;
							active = 0;
						}
						tail_silence = 0;
						blind_refills = 0;
						s8_pcm_free(&clip);
						clip_pos = 0;
						ring_clear(&ring);
					}
				} else if (cmd.cmd == WCMD_PLAY) {
					S8Pcm fresh = { 0, 0 };
					int ok = -1;

					cur_vol = cmd.volume;
					if (cmd.u.path[0] &&
					    !strcmp(cmd.u.path, cache_path) &&
					    cache_pcm.samples &&
					    cache_pcm.count > 0) {
						fresh.samples =
							malloc(cache_pcm.count);
						if (fresh.samples) {
							memcpy(fresh.samples,
							       cache_pcm.samples,
							       cache_pcm.count);
							fresh.count =
								cache_pcm.count;
							ok = 0;
						}
					} else if (cmd.u.path[0]) {
						ok = s8_wav_load_file(
							cmd.u.path, &fresh);
						if (ok == 0) {
							pcm_soft_attack(&fresh);
							if (fresh.count <=
							    ASC_WAV_CACHE_MAX) {
								uint8_t *cp = malloc(
									fresh.count);

								if (cp) {
									memcpy(cp,
									       fresh.samples,
									       fresh.count);
									s8_pcm_free(
										&cache_pcm);
									cache_pcm.samples =
										cp;
									cache_pcm.count =
										fresh.count;
									snprintf(
										cache_path,
										sizeof(cache_path),
										"%s",
										cmd.u.path);
								}
							}
						}
					}
					if (ok < 0)
						ok = s8_pcm_fallback_beep(
							&fresh);
					if (ok == 0 && cur_vol > 0 &&
					    fresh.count > 0) {
						s8_pcm_free(&clip);
						clip = fresh;
						clip_pos = 0;
						tail_silence = 0;
						if (active) {
							/* If slow SCSI disk I/O
							 * let the FIFO drain
							 * while loading, prime
							 * cleanly from scratch. */
							if ((int32_t)(now_ms() -
								      last_feed) >=
							    34) {
								asc_start_fifo(
									asc,
									asc_ctrl,
									cur_vol);
								asc_feed(
									asc,
									&clip,
									&clip_pos,
									&ring,
									ASC_PREFILL,
									&tail_silence,
									&last_sample);
								last_feed =
									now_ms();
								last_half_ms =
									last_feed;
								proactive_done = 1;
								underflow_probed = 0;
								blind_refills = 0;
							} else {
								asc[ASC_VOLUME] =
									asc_vol_reg(
										cur_vol);
							}
						}
					} else {
						s8_pcm_free(&fresh);
					}
				} else if (cmd.cmd == WCMD_PCM) {
					if (cmd.volume > 0 && cmd.len > 0 &&
					    cmd.len <= S8_SOUND_PCM_MAX) {
						cur_vol = cmd.volume;
						ring_push(&ring, cmd.u.pcm,
							  cmd.len);
						if (active)
							asc[ASC_VOLUME] =
								asc_vol_reg(
									cur_vol);
					}
				}
				pfd.revents = 0;
			} while (poll(&pfd, 1, 0) > 0 &&
				 (pfd.revents & (POLLIN | POLLHUP)));
		}

		if (quit)
			break;

		if (pcm_fd >= 0) {
			uint8_t buf[1480];
			ssize_t got;

			while ((got = read(pcm_fd, buf, sizeof(buf))) > 0) {
				wstats->direct += (uint32_t)got;
				if (cur_vol > 0)
					ring_push(&ring, buf, (size_t)got);
				if ((size_t)got < sizeof(buf))
					break;
			}
		}

		ring_release(&ring, active ? ASC_RING_CUSHION
					   : ASC_PREFILL + ASC_RING_CUSHION);

		if (!active) {
			int want_start = 0;

			if (cur_vol > 0) {
				if (clip_pos < clip.count)
					want_start = 1;
				else if (ring.used > 0 && !ring.hold)
					want_start = 1;
			}
			if (want_start) {
				asc_start_fifo(asc, asc_ctrl, cur_vol);
				tail_silence = 0;
				asc_feed(asc, &clip, &clip_pos, &ring,
					 ASC_PREFILL, &tail_silence,
					 &last_sample);
				last_feed = now_ms();
				last_half_ms = last_feed;
				proactive_done = 1;	/* already at 920 */
				underflow_probed = 0;
				blind_refills = 0;
				active = 1;
				wstats->starts++;
			}
		} else if (!is_easc) {
			/* Original SE/30 / Mac II ASC (344S0053/344S0063):
			 * 0x804 bit 0 (A_HALF) latches only on the falling
			 * edge across 511 and clears on read; bit 1 is never
			 * set on underrun. Feeding 512 samples guarantees
			 * crossing back above 512 even from an empty FIFO
			 * (0..511 + 512 = 512..1023), and a 48 ms timer
			 * fallback recovers from any missed edge under slow
			 * SCSI or 16 MHz 68030 load. */
			uint8_t st = asc[ASC_FIFOIRQ];
			uint32_t now = now_ms();

			if (st & ASC_IRQ_A_HALF) {
				size_t want = ((int32_t)(now - last_feed) >= 46)
						      ? ASC_PREFILL
						      : ASC_REFILL_ORIG;

				if (want == ASC_PREFILL)
					wstats->fifo_empty++;

				asc_feed(asc, &clip, &clip_pos, &ring, want,
					 &tail_silence, &last_sample);
				last_feed = now;
				last_half_ms = now;
				blind_refills = 0;
				if (tail_silence >= ASC_TAIL_SILENCE) {
					asc[ASC_MODE] = 0;
					(void)asc[ASC_FIFOIRQ];
					last_sample = 0x80;
					active = 0;
					tail_silence = 0;
					s8_pcm_free(&clip);
					clip_pos = 0;
				}
			} else if ((int32_t)(now - last_feed) >= 48) {
				if (++blind_refills >= 6) {
					asc_ramp_silence_stop(asc, last_sample);
					last_sample = 0x80;
					active = 0;
					tail_silence = 0;
					blind_refills = 0;
					s8_pcm_free(&clip);
					clip_pos = 0;
					ring_clear(&ring);
				} else {
					asc_feed(asc, &clip, &clip_pos, &ring,
						 ASC_PREFILL, &tail_silence,
						 &last_sample);
					last_feed = now;
					if (tail_silence >= ASC_TAIL_SILENCE) {
						asc[ASC_MODE] = 0;
						(void)asc[ASC_FIFOIRQ];
						last_sample = 0x80;
						active = 0;
						tail_silence = 0;
						blind_refills = 0;
						s8_pcm_free(&clip);
						clip_pos = 0;
					}
				}
			}
		} else {
			/* Enhanced ASC (Quadra / EASC, version >= 0x10). */
			uint8_t st = asc[ASC_FIFOIRQ];
			uint32_t now = now_ms();

			if (st & ASC_IRQ_A_HALF) {
				size_t want = (st & ASC_IRQ_A_FULLEMPTY)
						      ? ASC_PREFILL
						      : ASC_REFILL_EASC;

				if (st & ASC_IRQ_A_FULLEMPTY)
					wstats->fifo_empty++;

				asc_feed(asc, &clip, &clip_pos, &ring, want,
					 &tail_silence, &last_sample);
				last_feed = now;
				last_half_ms = now;
				proactive_done = 0;
				underflow_probed = 0;
				if (tail_silence >= ASC_TAIL_SILENCE) {
					asc[ASC_MODE] = 0;
					(void)asc[ASC_FIFOIRQ];
					last_sample = 0x80;
					active = 0;
					tail_silence = 0;
					s8_pcm_free(&clip);
					clip_pos = 0;
				}
			} else if (!proactive_done &&
				   (int32_t)(now - last_feed) >= 10) {
				/* One overflow-proof proactive top-up (911+100
				 * = 1011 < 1023 even at zero drain) keeps FIFO
				 * headroom > 35 ms under heavy CPU load. */
				asc_feed(asc, &clip, &clip_pos, &ring,
					 ASC_PROACTIVE, &tail_silence,
					 &last_sample);
				last_feed = now;
				proactive_done = 1;
				underflow_probed = 0;
				if (tail_silence >= ASC_TAIL_SILENCE) {
					asc[ASC_MODE] = 0;
					(void)asc[ASC_FIFOIRQ];
					last_sample = 0x80;
					active = 0;
					tail_silence = 0;
					s8_pcm_free(&clip);
					clip_pos = 0;
				}
			} else if (!underflow_probed &&
				   (int32_t)(now - last_feed) >= 48) {
				/* If a kernel stall drained the FIFO and the
				 * level-5 IRQ handler already read ASC_FIFOIRQ,
				 * int_status reads 0. Writing one sample
				 * re-latches HALF_FULL when cnt == 0 without
				 * overflowing a stalled FIFO (max 1012 < 1023). */
				asc_feed(asc, &clip, &clip_pos, &ring, 1,
					 &tail_silence, &last_sample);
				underflow_probed = 1;
				if (asc[ASC_FIFOIRQ] & ASC_IRQ_A_HALF) {
					asc_feed(asc, &clip, &clip_pos, &ring,
						 ASC_REFILL_EASC, &tail_silence,
						 &last_sample);
					last_feed = now;
					last_half_ms = now;
					proactive_done = 0;
					underflow_probed = 0;
					if (tail_silence >= ASC_TAIL_SILENCE) {
						asc[ASC_MODE] = 0;
						(void)asc[ASC_FIFOIRQ];
						last_sample = 0x80;
						active = 0;
						tail_silence = 0;
						s8_pcm_free(&clip);
						clip_pos = 0;
					}
				}
			} else if ((int32_t)(now - last_half_ms) > 250) {
				/* Audio backend stalled: stop cleanly. */
				asc_ramp_silence_stop(asc, last_sample);
				last_sample = 0x80;
				active = 0;
				tail_silence = 0;
				s8_pcm_free(&clip);
				clip_pos = 0;
				ring_clear(&ring);
			}
		}
	}

	s8_pcm_free(&clip);
	s8_pcm_free(&cache_pcm);
	asc_reset_chip(asc);
	munmap((void *)asc, ASC_MAP_SIZE);
}

static char host_tmp_path[64];

static void host_stop_child(pid_t *child)
{
	if (*child > 0) {
		kill(*child, SIGTERM);
		waitpid(*child, 0, 0);
		*child = -1;
	}
	if (host_tmp_path[0]) {
		unlink(host_tmp_path);
		host_tmp_path[0] = 0;
	}
}

static void host_stream_close(int *fd, pid_t *pid)
{
	if (*fd >= 0) {
		close(*fd);
		*fd = -1;
	}
	if (*pid > 0) {
		waitpid(*pid, 0, 0);
		*pid = -1;
	}
}

static int host_stream_open(int *fd, pid_t *pid)
{
	int pfd[2];
	pid_t child;

	if (*fd >= 0)
		return 0;
	if (!host_player[0] || pipe2(pfd, O_CLOEXEC) < 0)
		return -1;
	child = fork();
	if (child < 0) {
		close(pfd[0]);
		close(pfd[1]);
		return -1;
	}
	if (child == 0) {
		int nullfd = open("/dev/null", O_RDWR);

		dup2(pfd[0], 0);
		close(pfd[0]);
		close(pfd[1]);
		if (nullfd >= 0) {
			dup2(nullfd, 1);
			dup2(nullfd, 2);
			if (nullfd > 2)
				close(nullfd);
		}
		if (!strcmp(host_player, "pw-play"))
			execlp("pw-play", "pw-play", "--raw", "--rate", "22257",
			       "--channels", "1", "--format", "u8", "-",
			       (char *)0);
		else if (!strcmp(host_player, "paplay"))
			execlp("paplay", "paplay", "--raw", "--rate=22257",
			       "--channels=1", "--format=u8", (char *)0);
		else
			execlp("aplay", "aplay", "-q", "-t", "raw", "-f", "U8",
			       "-r", "22257", "-c", "1", (char *)0);
		_exit(127);
	}
	close(pfd[0]);
	*fd = pfd[1];
	*pid = child;
	return 0;
}

static void host_play_pcm(const S8Pcm *pcm, int volume, pid_t *child)
{
	char tmp[] = "/tmp/.s8-snd-XXXXXX";
	uint8_t *scaled;
	int fd;
	pid_t pid;

	host_stop_child(child);
	if (volume <= 0 || pcm->count == 0 || !host_player[0])
		return;
	fd = mkstemp(tmp);
	if (fd < 0)
		return;
	close(fd);
	scaled = malloc(pcm->count);
	if (!scaled) {
		unlink(tmp);
		return;
	}
	s8_pcm_scale(scaled, pcm->samples, pcm->count, volume);
	if (s8_wav_append_file(tmp, scaled, pcm->count, S8_AUDIO_RATE) < 0) {
		free(scaled);
		unlink(tmp);
		return;
	}
	free(scaled);

	pid = fork();
	if (pid == 0) {
		int nullfd = open("/dev/null", O_RDWR);

		if (nullfd >= 0) {
			dup2(nullfd, 0);
			dup2(nullfd, 1);
			dup2(nullfd, 2);
			if (nullfd > 2)
				close(nullfd);
		}
		if (!strcmp(host_player, "aplay"))
			execlp("aplay", "aplay", "-q", tmp, (char *)0);
		else
			execlp(host_player, host_player, tmp, (char *)0);
		_exit(127);
	}
	if (pid > 0) {
		*child = pid;
		snprintf(host_tmp_path, sizeof(host_tmp_path), "%s", tmp);
	} else {
		unlink(tmp);
	}
}

static void host_worker_loop(int cmd_fd)
{
	pid_t host_child = -1, stream_pid = -1;
	int stream_fd = -1;
	uint32_t stream_last_ms = 0;

	for (;;) {
		struct pollfd pfd = { cmd_fd, POLLIN, 0 };
		int timeout = (stream_fd >= 0) ? 200 : -1;
		int r = poll(&pfd, 1, timeout);

		if (r == 0) {
			if (stream_fd >= 0 &&
			    (int32_t)(now_ms() - stream_last_ms) >= 500)
				host_stream_close(&stream_fd, &stream_pid);
			continue;
		}
		if (r < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		if (pfd.revents & (POLLIN | POLLHUP)) {
			WorkerCmd cmd;

			if (read_exact_cmd(cmd_fd, &cmd) < 0 ||
			    cmd.cmd == WCMD_QUIT)
				break;
			if (cmd.cmd == WCMD_VOLUME) {
				if (cmd.volume == 0) {
					host_stop_child(&host_child);
					host_stream_close(&stream_fd,
							  &stream_pid);
				}
			} else if (cmd.cmd == WCMD_PLAY) {
				S8Pcm pcm;
				int ok = -1;

				if (cmd.u.path[0])
					ok = s8_wav_load_file(cmd.u.path, &pcm);
				if (ok < 0)
					ok = s8_pcm_fallback_beep(&pcm);
				if (ok == 0) {
					host_play_pcm(&pcm, cmd.volume,
						      &host_child);
					s8_pcm_free(&pcm);
				}
			} else if (cmd.cmd == WCMD_PCM) {
				if (cmd.volume > 0 && cmd.len > 0 &&
				    cmd.len <= S8_SOUND_PCM_MAX &&
				    host_stream_open(&stream_fd,
						     &stream_pid) == 0) {
					uint8_t scaled[S8_SOUND_PCM_MAX];

					s8_pcm_scale(scaled, cmd.u.pcm,
						     cmd.len, cmd.volume);
					if (write(stream_fd, scaled, cmd.len) !=
					    (ssize_t)cmd.len)
						host_stream_close(&stream_fd,
								  &stream_pid);
					else
						stream_last_ms = now_ms();
				}
			}
		}
	}

	host_stop_child(&host_child);
	host_stream_close(&stream_fd, &stream_pid);
}

static void worker_loop(int cmd_fd, volatile uint8_t *asc)
{
	signal(SIGPIPE, SIG_IGN);
	signal(SIGCHLD, SIG_DFL);
	if (asc)
		asc_worker_loop(cmd_fd, pcm_pipe_fd, asc);
	else
		host_worker_loop(cmd_fd);
	close(cmd_fd);
	_exit(0);
}

static void send_worker(const WorkerCmd *cmd, int nonblock);
static void pcm_pipe_open(void);

static int start_worker(volatile uint8_t *asc)
{
	int pfd[2];
	pid_t pid;

	if (pipe2(pfd, O_CLOEXEC) < 0)
		return -1;
	pid = fork();
	if (pid < 0) {
		close(pfd[0]);
		close(pfd[1]);
		return -1;
	}
	if (pid == 0) {
		int fd;

		/* Do not hold the server's sockets or framebuffer open. */
		for (fd = 3; fd < 128; fd++)
			if (fd != pfd[0] && fd != pcm_pipe_fd)
				close(fd);
		worker_loop(pfd[0], asc);
	}
	close(pfd[0]);
	if (asc)
		munmap((void *)asc, ASC_MAP_SIZE);
	worker_fd = pfd[1];
	worker_pid = pid;
	{
		/* The worker starts out not knowing how loud to be. */
		WorkerCmd cmd;

		memset(&cmd, 0, sizeof(cmd));
		cmd.cmd = WCMD_VOLUME;
		cmd.volume = sound_cfg.muted ? 0 : sound_cfg.volume;
		send_worker(&cmd, 0);
	}
	return 0;
}

static void pcm_pipe_close(void)
{
	if (pcm_pipe_fd >= 0) {
		close(pcm_pipe_fd);
		pcm_pipe_fd = -1;
	}
	if (pcm_pipe_path[0]) {
		unlink(pcm_pipe_path);
		pcm_pipe_path[0] = 0;
	}
}

/* Both ends are opened here, so that a program's write never finds the
 * pipe without a reader, whatever becomes of the worker. */
static void pcm_pipe_open(void)
{
	pcm_pipe_close();
	if (!socket_path[0])
		return;
	snprintf(pcm_pipe_path, sizeof(pcm_pipe_path), "%s.pcm", socket_path);
	unlink(pcm_pipe_path);
	if (mkfifo(pcm_pipe_path, 0600) == 0)
		pcm_pipe_fd = open(pcm_pipe_path,
				   O_RDWR | O_NONBLOCK | O_CLOEXEC);
	if (pcm_pipe_fd < 0) {
		unlink(pcm_pipe_path);
		pcm_pipe_path[0] = 0;
	}
}

static volatile uint8_t *open_asc_mmio(unsigned long phys, uint8_t *ver_out);

static int ensure_worker(void)
{
	volatile uint8_t *asc = 0;

	if (worker_fd >= 0)
		return 0;
	if (backend == BE_ASC) {
		asc = open_asc_mmio(asc_phys_addr, 0);
		if (!asc)
			return -1;
	} else if (backend != BE_HOST) {
		return -1;
	}
	if (start_worker(asc) < 0) {
		if (asc)
			munmap((void *)asc, ASC_MAP_SIZE);
		return -1;
	}
	return 0;
}

static void send_worker(const WorkerCmd *cmd, int nonblock)
{
	if (worker_fd < 0)
		return;
	if (nonblock) {
		struct pollfd pfd = { worker_fd, POLLOUT, 0 };

		if (poll(&pfd, 1, 0) <= 0 || !(pfd.revents & POLLOUT)) {
			wstats->dropped++;
			return;
		}
	}
	if (write(worker_fd, cmd, sizeof(*cmd)) != (ssize_t)sizeof(*cmd)) {
		close(worker_fd);
		worker_fd = -1;
	}
}

/* ---- backend detection ---- */

static unsigned long detect_asc_phys(void)
{
	FILE *f = fopen("/proc/hardware", "r");
	char line[128];

	if (!f)
		return ASC_PHYS_DEFAULT;
	while (fgets(line, sizeof(line), f)) {
		if (strstr(line, "IIfx")) {
			fclose(f);
			return ASC_PHYS_IIFX;
		}
	}
	fclose(f);
	return ASC_PHYS_DEFAULT;
}

static volatile uint8_t *open_asc_mmio(unsigned long phys, uint8_t *ver_out)
{
	int fd = open("/dev/mem", O_RDWR | O_SYNC | O_CLOEXEC);
	void *map;

	if (fd < 0)
		return 0;
	map = mmap(0, ASC_MAP_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fd,
		   (off_t)phys);
	close(fd);
	if (map == MAP_FAILED)
		return 0;
	if (ver_out)
		*ver_out = ((volatile uint8_t *)map)[ASC_VERSION];
	return (volatile uint8_t *)map;
}

static int find_host_player(char *out, int size)
{
	static const char *const players[] = { "pw-play", "paplay", "aplay" };
	const char *path = getenv("PATH");
	char copy[1024];
	unsigned i;

	if (!path || !*path)
		path = "/usr/bin:/bin";
	for (i = 0; i < sizeof(players) / sizeof(players[0]); i++) {
		char *p, *dir;

		snprintf(copy, sizeof(copy), "%s", path);
		p = copy;
		while ((dir = strsep(&p, ":"))) {
			char cand[512];

			if (!*dir)
				continue;
			snprintf(cand, sizeof(cand), "%s/%s", dir, players[i]);
			if (!access(cand, X_OK)) {
				snprintf(out, size, "%s", players[i]);
				return 1;
			}
		}
	}
	return 0;
}

/* ---- public server interface ---- */

void sound_open(const char *spec, const char *fb_spec, const char *socket)
{
	volatile uint8_t *asc = 0;
	int want_auto = !spec || !*spec || !strcmp(spec, "auto");

	backend = BE_NONE;
	snprintf(backend_desc, sizeof(backend_desc), "none");
	wav_out_path[0] = 0;
	host_player[0] = 0;
	play_count = 0;
	flash_count = 0;
	pcm_samples_count = 0;
	last_played[0] = 0;
	playing_until_ms = 0;
	stats_map();
	snprintf(socket_path, sizeof(socket_path), "%s", socket ? socket : "");

	sound_prefs_load();

	if (!want_auto && (!strcmp(spec, "none") || !strcmp(spec, "null"))) {
		sound_cfg.hw_available = 0;
		return;
	}

	if (!want_auto && !strncmp(spec, "wav:", 4) && spec[4]) {
		backend = BE_WAV;
		snprintf(wav_out_path, sizeof(wav_out_path), "%s", spec + 4);
		snprintf(backend_desc, sizeof(backend_desc), "wav");
		sound_cfg.hw_available = 1;
		return;
	}

	if ((!want_auto && !strncmp(spec, "asc", 3))
#ifdef __m68k__
	    || want_auto
#endif
	) {
		unsigned long phys = detect_asc_phys();
		uint8_t ver = 0;

		if (!want_auto && spec[3] == ':' && spec[4])
			phys = strtoul(spec + 4, 0, 0);
		asc = open_asc_mmio(phys, &ver);
		if (asc) {
			asc_reset_chip(asc);
			asc_phys_addr = phys;
			backend = BE_ASC;
			snprintf(backend_desc, sizeof(backend_desc),
				 "%s@0x%lx",
				 (ver & 0xF0) ? "easc" : "asc", phys);
			sound_cfg.hw_available = 1;
			pcm_pipe_open();
			/* Fork the ASC worker now, before screen_open() and
			 * any client windows exist, so it never inherits or
			 * COW-duplicates screen/window mappings on 8 MB Macs. */
			if (start_worker(asc) < 0)
				munmap((void *)asc, ASC_MAP_SIZE);
			return;
		}
	}

	if ((!want_auto && !strcmp(spec, "host")) ||
	    (want_auto && fb_spec && strncmp(fb_spec, "mem:", 4))) {
		if (find_host_player(host_player, sizeof(host_player))) {
			backend = BE_HOST;
			snprintf(backend_desc, sizeof(backend_desc), "host:%s",
				 host_player);
			sound_cfg.hw_available = 1;
			return;
		}
	}

	sound_cfg.hw_available = 0;
}

void sound_close(void)
{
	if (worker_fd >= 0) {
		WorkerCmd quit;

		memset(&quit, 0, sizeof(quit));
		quit.cmd = WCMD_QUIT;
		send_worker(&quit, 0);
		close(worker_fd);
		worker_fd = -1;
	}
	if (worker_pid > 0) {
		worker_pid = -1;
	}
	pcm_pipe_close();
	backend = BE_NONE;
}

const char *sound_describe(void)
{
	return backend_desc;
}

static void broadcast_sound(void)
{
	S8SoundState m = { { S8_S_SOUND, sizeof(m) } };
	Client *c;

	m.cfg = sound_cfg;
	for (c = clients; c; c = c->next)
		if (c->said_hello && !c->gone)
			client_send(c, &m);
}

void sound_list_send(Client *to)
{
	S8SoundList m = { { S8_S_SOUND_LIST, sizeof(m) } };
	int i;

	sound_rescan();
	pick_valid_alert();
	m.count = (uint16_t)nsound_names;
	for (i = 0; i < nsound_names && i < S8_SOUNDS_MAX; i++)
		snprintf(m.names[i], S8_SOUND_NAME_MAX, "%s", sound_names[i]);
	client_send(to, &m);
}

int sound_play(const char *name)
{
	const char *chosen = (name && *name) ? name : sound_cfg.alert;
	char path[S8_PATH_MAX + 64];
	int vol = sound_cfg.muted ? 0 : (int)sound_cfg.volume;

	if (vol <= 0) {
		flash_count++;
		return 0;	/* muted: caller flashes menu bar */
	}

	path[0] = 0;
	if (valid_sound_name(chosen)) {
		sound_file_path(chosen, path, sizeof(path));
		if (access(path, R_OK))
			path[0] = 0;
	}

	play_count++;
	snprintf(last_played, sizeof(last_played), "%s", chosen);

	if (backend == BE_WAV) {
		S8Pcm pcm;
		int ok = path[0] ? s8_wav_load_file(path, &pcm) : -1;

		if (ok < 0)
			ok = s8_pcm_fallback_beep(&pcm);
		if (ok == 0) {
			s8_pcm_scale(pcm.samples, pcm.samples, pcm.count, vol);
			s8_wav_append_file(wav_out_path, pcm.samples,
					   pcm.count, S8_AUDIO_RATE);
			s8_pcm_free(&pcm);
		}
		return 1;
	}

	if (backend == BE_ASC || backend == BE_HOST) {
		WorkerCmd cmd;
		struct stat st;
		uint32_t est_ms = 350;

		if (ensure_worker() < 0) {
			flash_count++;
			return 0;
		}
		memset(&cmd, 0, sizeof(cmd));
		cmd.cmd = WCMD_PLAY;
		cmd.volume = (uint8_t)vol;
		snprintf(cmd.u.path, sizeof(cmd.u.path), "%s", path);
		if (path[0] && !stat(path, &st) && st.st_size > 44)
			est_ms = (uint32_t)(((uint64_t)(st.st_size - 44) * 1000u)
					    / S8_AUDIO_RATE) + 120u;
		playing_until_ms = now_ms() + est_ms;
		send_worker(&cmd, 0);
		return 1;
	}

	/* No hardware backend: caller flashes menu bar as visual feedback. */
	flash_count++;
	return 0;
}

void sound_pcm(const uint8_t *samples, int count)
{
	int vol = sound_cfg.muted ? 0 : (int)sound_cfg.volume;

	if (!samples || count <= 0 || vol <= 0)
		return;
	if (count > S8_SOUND_PCM_MAX)
		count = S8_SOUND_PCM_MAX;
	pcm_samples_count += (unsigned long)count;

	if (backend == BE_WAV) {
		uint8_t scaled[S8_SOUND_PCM_MAX];

		s8_pcm_scale(scaled, samples, (size_t)count, vol);
		s8_wav_append_file(wav_out_path, scaled, (size_t)count,
				   S8_AUDIO_RATE);
		return;
	}

	if (backend == BE_ASC || backend == BE_HOST) {
		WorkerCmd cmd;
		uint32_t est_ms;

		if (ensure_worker() < 0)
			return;
		memset(&cmd, 0, sizeof(cmd));
		cmd.cmd = WCMD_PCM;
		cmd.volume = (uint8_t)vol;
		cmd.len = (uint16_t)count;
		memcpy(cmd.u.pcm, samples, (size_t)count);
		est_ms = (uint32_t)(((uint64_t)count * 1000u) / S8_AUDIO_RATE) +
			 100u;
		playing_until_ms = now_ms() + est_ms;
		send_worker(&cmd, 1);
	}
}

void sound_set(const S8SoundCfg *cfg, int action)
{
	if (cfg) {
		int vol = cfg->volume;

		if (vol < S8_SOUND_VOL_MIN)
			vol = S8_SOUND_VOL_MIN;
		if (vol > S8_SOUND_VOL_MAX)
			vol = S8_SOUND_VOL_MAX;
		sound_cfg.volume = (uint8_t)vol;
		sound_cfg.muted = (cfg->muted || vol == 0) ? 1 : 0;
		if (cfg->alert[0] && valid_sound_name(cfg->alert)) {
			sound_rescan();
			if (sound_exists(cfg->alert))
				snprintf(sound_cfg.alert,
					 sizeof(sound_cfg.alert), "%s",
					 cfg->alert);
		}
		pick_valid_alert();
		sound_prefs_save();

		if (worker_fd >= 0) {
			WorkerCmd cmd;

			memset(&cmd, 0, sizeof(cmd));
			cmd.cmd = WCMD_VOLUME;
			cmd.volume = sound_cfg.muted ? 0 : sound_cfg.volume;
			send_worker(&cmd, 0);
		}
	}
	broadcast_sound();
	if (action == S8_SOUND_PREVIEW)
		wm_beep();
}

int sound_status(char *out, int room)
{
	int playing = playing_until_ms &&
		      (int32_t)(playing_until_ms - now_ms()) > 0;

	return snprintf(out, room,
			"sound\tvolume=%u\tmuted=%u\talert=%s\tbackend=%s\t"
			"hw=%u\tplays=%u\tflashes=%u\tlast=%s\tplaying=%d\t"
			"pcm=%lu\tstarts=%u\tgaps=%u\tgap_samples=%u\t"
			"fifo_empty=%u\ttrimmed=%u\tdropped=%u\n",
			sound_cfg.volume, sound_cfg.muted, sound_cfg.alert,
			backend_desc, sound_cfg.hw_available, play_count,
			flash_count, last_played, playing,
			pcm_samples_count + wstats->direct,
			wstats->starts, wstats->gaps, wstats->gap_samples,
			wstats->fifo_empty, wstats->trimmed, wstats->dropped);
}

int sound_list_text(char *out, int room)
{
	int used = 0, i;

	sound_rescan();
	for (i = 0; i < nsound_names && used < room - 64; i++)
		used += snprintf(out + used, room - used, "alert\tname=%s\n",
				 sound_names[i]);
	return used;
}
