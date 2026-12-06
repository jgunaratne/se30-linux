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

#define ASC_IRQ_A_HALF		0x01
#define ASC_IRQ_A_FULLEMPTY	0x02

#define ASC_PREFILL		896u	/* > 511, well below 1023 */
#define ASC_REFILL		448u	/* 511 + 448 = 959 < 1023 */
#define ASC_TAIL_SILENCE	1024u	/* flushes full 1 KB FIFO before stop */

enum {
	BE_NONE,
	BE_ASC,
	BE_HOST,
	BE_WAV,
};

enum {
	WCMD_PLAY = 1,
	WCMD_VOLUME,
	WCMD_QUIT,
};

typedef struct {
	uint8_t cmd;
	uint8_t volume;
	uint8_t pad[2];
	char path[S8_PATH_MAX + 64];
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

static char sound_names[S8_SOUNDS_MAX][S8_SOUND_NAME_MAX];
static int nsound_names;

static unsigned play_count;
static unsigned flash_count;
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

static void asc_push(volatile uint8_t *asc, const uint8_t *pcm, size_t count,
		     size_t *pos, size_t n)
{
	size_t i;

	for (i = 0; i < n; i++) {
		uint8_t s = (*pos < count) ? pcm[*pos] : 0x80;

		asc[ASC_FIFO_A] = s;
		asc[ASC_FIFO_B] = s;
		(*pos)++;
	}
}

/* Streams one PCM clip into the ASC FIFO. Returns:
 *   0  completed cleanly,
 *   1  interrupted by a new WCMD_PLAY placed in *next_cmd,
 *  -1  worker should quit. */
static int asc_stream(volatile uint8_t *asc, const S8Pcm *pcm, int volume,
		      int cmd_fd, WorkerCmd *next_cmd)
{
	size_t pos = 0, total = pcm->count + ASC_TAIL_SILENCE;
	uint32_t last_feed;
	int cur_vol = volume;

	if (cur_vol <= 0 || pcm->count == 0)
		return 0;

	asc[ASC_MODE] = 0;
	asc[ASC_CLOCK] = 0;		/* 22257 Hz Mac native rate */
	asc[ASC_CONTROL] = 0x02;	/* stereo analog FIFO output */
	asc[ASC_FIFOMODE] = 0x80;	/* clear both FIFOs */
	asc[ASC_FIFOMODE] = 0x00;
	asc[ASC_VOLUME] = asc_vol_reg(cur_vol);
	(void)asc[ASC_FIFOIRQ];		/* clear stale status */
	asc[ASC_MODE] = 1;		/* enable FIFO playback */

	asc_push(asc, pcm->samples, pcm->count, &pos, ASC_PREFILL);
	last_feed = now_ms();

	/* Keep the FIFO between ~450 and ~895 bytes throughout the sound plus
	 * a full 1024-byte silence tail, then turn ASC_MODE off before cnt can
	 * hit 0: on Quadra A/UX IRQ routing an empty FIFO asserts CPU level-5
	 * autovector 29 (vector 116), which Linux has no handler for. */
	while (pos < total) {
		struct pollfd pfd = { cmd_fd, POLLIN, 0 };
		uint8_t st;
		uint32_t now;

		if (poll(&pfd, 1, 2) > 0 && (pfd.revents & (POLLIN | POLLHUP))) {
			WorkerCmd incoming;

			if (read_exact_cmd(cmd_fd, &incoming) < 0 ||
			    incoming.cmd == WCMD_QUIT) {
				asc[ASC_MODE] = 0;
				(void)asc[ASC_FIFOIRQ];
				return -1;
			}
			if (incoming.cmd == WCMD_VOLUME) {
				cur_vol = incoming.volume;
				asc[ASC_VOLUME] = asc_vol_reg(cur_vol);
				if (cur_vol == 0) {
					asc[ASC_MODE] = 0;
					(void)asc[ASC_FIFOIRQ];
					return 0;
				}
			} else if (incoming.cmd == WCMD_PLAY) {
				asc[ASC_MODE] = 0;
				(void)asc[ASC_FIFOIRQ];
				*next_cmd = incoming;
				return 1;
			}
		}

		st = asc[ASC_FIFOIRQ];
		now = now_ms();
		if (st & ASC_IRQ_A_HALF) {
			size_t want = (st & ASC_IRQ_A_FULLEMPTY)
					      ? ASC_PREFILL
					      : ASC_REFILL;
			size_t chunk = total - pos;

			if (chunk > want)
				chunk = want;
			asc_push(asc, pcm->samples, pcm->count, &pos, chunk);
			last_feed = now;
		} else if ((int32_t)(now - last_feed) > 250) {
			/* Audio backend is stalled: stop cleanly. */
			break;
		}
	}

	asc[ASC_MODE] = 0;
	(void)asc[ASC_FIFOIRQ];
	return 0;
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

static void worker_loop(int cmd_fd, volatile uint8_t *asc)
{
	WorkerCmd cmd;
	int have_pending = 0;
	pid_t host_child = -1;

	signal(SIGPIPE, SIG_IGN);
	signal(SIGCHLD, SIG_DFL);
	if (asc) {
		if (nice(-10) < 0) {
			/* best effort */
		}
	}

	for (;;) {
		if (!have_pending) {
			if (read_exact_cmd(cmd_fd, &cmd) < 0)
				break;
		}
		have_pending = 0;

		if (cmd.cmd == WCMD_QUIT)
			break;
		if (cmd.cmd == WCMD_VOLUME) {
			if (asc)
				asc[ASC_VOLUME] = asc_vol_reg(cmd.volume);
			continue;
		}
		if (cmd.cmd == WCMD_PLAY) {
			S8Pcm pcm;
			int ok = -1;

			if (cmd.path[0])
				ok = s8_wav_load_file(cmd.path, &pcm);
			if (ok < 0)
				ok = s8_pcm_fallback_beep(&pcm);
			if (ok < 0)
				continue;

			if (asc) {
				WorkerCmd next;
				int r = asc_stream(asc, &pcm, cmd.volume,
						   cmd_fd, &next);

				s8_pcm_free(&pcm);
				if (r < 0)
					break;
				if (r > 0) {
					cmd = next;
					have_pending = 1;
				}
			} else {
				host_play_pcm(&pcm, cmd.volume, &host_child);
				s8_pcm_free(&pcm);
			}
		}
	}

	if (asc) {
		asc[ASC_MODE] = 0;
		munmap((void *)asc, ASC_MAP_SIZE);
	}
	host_stop_child(&host_child);
	close(cmd_fd);
	_exit(0);
}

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
			if (fd != pfd[0])
				close(fd);
		worker_loop(pfd[0], asc);
	}
	close(pfd[0]);
	if (asc)
		munmap((void *)asc, ASC_MAP_SIZE);
	worker_fd = pfd[1];
	worker_pid = pid;
	return 0;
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

static void send_worker(const WorkerCmd *cmd)
{
	if (worker_fd < 0)
		return;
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

void sound_open(const char *spec, const char *fb_spec)
{
	volatile uint8_t *asc = 0;
	int want_auto = !spec || !*spec || !strcmp(spec, "auto");

	backend = BE_NONE;
	snprintf(backend_desc, sizeof(backend_desc), "none");
	wav_out_path[0] = 0;
	host_player[0] = 0;
	play_count = 0;
	flash_count = 0;
	last_played[0] = 0;
	playing_until_ms = 0;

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
			munmap((void *)asc, ASC_MAP_SIZE);
			asc_phys_addr = phys;
			backend = BE_ASC;
			snprintf(backend_desc, sizeof(backend_desc),
				 "%s@0x%lx",
				 (ver & 0xF0) ? "easc" : "asc", phys);
			sound_cfg.hw_available = 1;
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
		WorkerCmd quit = { WCMD_QUIT, 0, { 0, 0 }, "" };

		send_worker(&quit);
		close(worker_fd);
		worker_fd = -1;
	}
	if (worker_pid > 0) {
		worker_pid = -1;
	}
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
		snprintf(cmd.path, sizeof(cmd.path), "%s", path);
		if (path[0] && !stat(path, &st) && st.st_size > 44)
			est_ms = (uint32_t)(((uint64_t)(st.st_size - 44) * 1000u)
					    / S8_AUDIO_RATE) + 120u;
		playing_until_ms = now_ms() + est_ms;
		send_worker(&cmd);
		return 1;
	}

	/* No hardware backend: caller flashes menu bar as visual feedback. */
	flash_count++;
	return 0;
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
			send_worker(&cmd);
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
			"hw=%u\tplays=%u\tflashes=%u\tlast=%s\tplaying=%d\n",
			sound_cfg.volume, sound_cfg.muted, sound_cfg.alert,
			backend_desc, sound_cfg.hw_available, play_count,
			flash_count, last_played, playing);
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
