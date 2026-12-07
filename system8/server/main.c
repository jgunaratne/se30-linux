/* SPDX-License-Identifier: GPL-2.0 */
/*
 * System: the window server of System 8.
 *
 *   System [-fb SPEC] [-root DIR] [-socket PATH] [-nofinder] [-noinput]
 *
 * It owns the screen, the mouse and the keyboard. Programs connect to it
 * over a socket, show windows through it and hear from it what the user
 * does. Started with nothing else running, it shows the desktop and starts
 * the Finder, and starts it again should it ever go away.
 *
 *   -fb SPEC      the screen: "fbdev" (the default, Linux's /dev/fb0), or
 *                 "mem:WIDTHxHEIGHTxDEPTH" for one that is only memory
 *   -root DIR     the disk System 8 lives on, the one with the System
 *                 Folder (default: worked out from where this program is)
 *   -socket PATH  where programs find us (default /tmp/.system8)
 *   -nofinder     do not start the Finder
 *   -noinput      do not read the mouse and keyboard
 *
 * S8_FB, S8_ROOT and S8_SOCKET in the environment do the same as the
 * first three. It ends with status 10 when the user chose Shut Down and
 * 11 for Restart; whoever started it is expected to act on that.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <libgen.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>

#include "server.h"
#include "s8/macbin.h"

#define MAX_QUEUED	400	/* messages waiting for a program that is not
				 * listening, before it is given up on */
#define MAX_STARTED	32
#define FINDER_AGAIN_MS	1500
#define QUIT_WAIT_MS	4000

Client *clients;
const char *s8_root = "/";
int quitting;
S8ClassicCfg classic_cfg = { 1, { 0, 0, 0 }, S8_CLASSIC_MEM_DEFAULT,
			     S8_CLASSIC_SYS_755 };

static char socket_path[108] = S8_SOCKET_DEFAULT;
static int listen_fd = -1;
static volatile sig_atomic_t signalled;
static int exit_status;
static uint32_t quit_at;
static int want_finder = 1;
static uint32_t finder_at;	/* when to start it (again); 0: not due */
static uint32_t ping_serial;
static char *scrap;
static int scrap_len;

/* Programs we started that have not said hello yet. */
static struct {
	int pid;
	uint32_t when;
	char path[S8_PATH_MAX];
} started[MAX_STARTED];
#define STARTING_MS	15000	/* after that long, it is not one of ours */

void logf_(const char *fmt, ...)
{
	va_list ap;

	fputs("system8: ", stderr);
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
	fflush(stderr);
}

uint32_t now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint32_t)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

const char *root_prefix(void)
{
	return strcmp(s8_root, "/") ? s8_root : "";
}

/* ---- talking to programs ---- */

/* 1: sent. 0: it is not reading just now. -1: it is gone. */
static int try_send(Client *c, const void *data, int size)
{
	if (send(c->fd, data, size, MSG_DONTWAIT | MSG_NOSIGNAL) == size)
		return 1;
	return errno == EAGAIN || errno == EWOULDBLOCK ? 0 : -1;
}

void client_send(Client *c, const void *msg)
{
	int size = ((const S8Header *)msg)->size;
	Out *out;
	int sent;

	if (c->gone)
		return;
	if (!c->out_head) {
		sent = try_send(c, msg, size);
		if (sent > 0)
			return;
		if (sent < 0) {
			c->gone = 1;
			return;
		}
	}
	out = malloc(sizeof(*out) + size);
	if (!out || c->out_count >= MAX_QUEUED) {
		LOG("%s is not listening: letting it go", c->name);
		free(out);
		c->gone = 1;
		return;
	}
	out->next = 0;
	out->size = size;
	memcpy(out->data, msg, size);
	if (c->out_tail)
		c->out_tail->next = out;
	else
		c->out_head = out;
	c->out_tail = out;
	c->out_count++;
}

void client_send_droppable(Client *c, const void *msg)
{
	/* Where the pointer was is not worth keeping once it has moved. */
	if (c->gone || c->out_head)
		return;
	if (try_send(c, msg, ((const S8Header *)msg)->size) < 0)
		c->gone = 1;
}

static void client_flush(Client *c)
{
	while (c->out_head && !c->gone) {
		Out *out = c->out_head;
		int sent = try_send(c, out->data, out->size);

		if (sent == 0)
			return;
		if (sent < 0) {
			c->gone = 1;
			return;
		}
		c->out_head = out->next;
		if (!c->out_head)
			c->out_tail = 0;
		c->out_count--;
		free(out);
	}
}

Client *client_finder(void)
{
	Client *c;

	for (c = clients; c; c = c->next)
		if (c->said_hello && (c->flags & S8_APP_FINDER) && !c->gone)
			return c;
	return 0;
}

static Client *client_named(const char *name)
{
	Client *c;

	for (c = clients; c; c = c->next)
		if (c->said_hello && !c->gone && !strcmp(c->name, name))
			return c;
	return 0;
}

uint32_t ping_all(void)
{
	S8Ping m = { { S8_S_PING, sizeof(m) }, ++ping_serial };
	Client *c;

	for (c = clients; c; c = c->next)
		if (c->said_hello)
			client_send(c, &m);
	return ping_serial;
}

int pongs_in(uint32_t serial)
{
	Client *c;

	for (c = clients; c; c = c->next)
		if (c->said_hello && !c->gone &&
		    (int32_t)(c->pong - serial) < 0)
			return 0;
	return 1;
}

/* Whether a program that was started has yet to say that it is here: it
 * has not caught up with anything. One that has said nothing for a good
 * while is taken to be no program of ours, and is not waited for. */
int programs_starting(void)
{
	uint32_t now = now_ms();
	Client *c;
	int i;

	for (i = 0; i < MAX_STARTED; i++) {
		if (!started[i].pid ||
		    (int32_t)(now - started[i].when) > STARTING_MS)
			continue;
		if (!kill(started[i].pid, 0))
			return 1;
		started[i].pid = 0;	/* it ended without a word */
	}
	for (c = clients; c; c = c->next)
		if (!c->said_hello && !c->gone)
			return 1;
	return 0;
}

void look_changed(void)
{
	S8Look m = { { S8_S_LOOK, sizeof(m) }, theme };
	Client *c;

	for (c = clients; c; c = c->next)
		if (c->said_hello)
			client_send(c, &m);
	menu_layout();
}

int classic_running_count(void)
{
	Client *c;
	int n = 0;

	for (c = clients; c; c = c->next)
		if (c->said_hello && !c->gone && (c->flags & S8_APP_CLASSIC))
			n++;
	return n;
}

static void classic_changed(void)
{
	S8ClassicState m = { { S8_S_CLASSIC, sizeof(m) } };
	Client *c;

	m.cfg = classic_cfg;
	m.running = classic_running_count();
	for (c = clients; c; c = c->next)
		if (c->said_hello && !c->gone)
			client_send(c, &m);
}

static void classic_prefs_path(char *path, int size, int make_dir)
{
	snprintf(path, size, "%s/System Folder/Preferences", root_prefix());
	if (make_dir)
		mkdir(path, 0755);
	snprintf(path, size, "%s/System Folder/Preferences/Classic",
		 root_prefix());
}

static void classic_prefs_load(void)
{
	char path[S8_PATH_MAX + 64], line[64];
	int enabled = 1;
	unsigned mem_kb = S8_CLASSIC_MEM_DEFAULT;
	unsigned sys_ver = S8_CLASSIC_SYS_755;
	FILE *f;

	classic_prefs_path(path, sizeof(path), 0);
	f = fopen(path, "r");
	while (f && fgets(line, sizeof(line), f)) {
		sscanf(line, "enabled=%d", &enabled);
		sscanf(line, "mem_kb=%u", &mem_kb);
		sscanf(line, "sys_ver=0x%x", &sys_ver);
	}
	if (f)
		fclose(f);
	classic_cfg.enabled = enabled ? 1 : 0;
	if (mem_kb < S8_CLASSIC_MEM_MIN)
		mem_kb = S8_CLASSIC_MEM_MIN;
	if (mem_kb > S8_CLASSIC_MEM_MAX)
		mem_kb = S8_CLASSIC_MEM_MAX;
	classic_cfg.mem_kb = (uint16_t)mem_kb;
	if (sys_ver != S8_CLASSIC_SYS_71 && sys_ver != S8_CLASSIC_SYS_755 &&
	    sys_ver != S8_CLASSIC_SYS_80)
		sys_ver = S8_CLASSIC_SYS_755;
	classic_cfg.sys_ver = (uint16_t)sys_ver;
}

static void classic_prefs_save(void)
{
	char path[S8_PATH_MAX + 64];
	FILE *f;

	classic_prefs_path(path, sizeof(path), 1);
	f = fopen(path, "w");
	if (!f)
		return;
	fprintf(f, "enabled=%d\nmem_kb=%u\nsys_ver=0x%04x\n",
		classic_cfg.enabled, classic_cfg.mem_kb, classic_cfg.sys_ver);
	fclose(f);
}

void classic_set(const S8ClassicCfg *cfg, int action)
{
	if (cfg) {
		uint16_t mem = cfg->mem_kb;
		uint16_t ver = cfg->sys_ver;

		if (mem < S8_CLASSIC_MEM_MIN)
			mem = S8_CLASSIC_MEM_MIN;
		if (mem > S8_CLASSIC_MEM_MAX)
			mem = S8_CLASSIC_MEM_MAX;
		if (ver != S8_CLASSIC_SYS_71 && ver != S8_CLASSIC_SYS_755 &&
		    ver != S8_CLASSIC_SYS_80)
			ver = S8_CLASSIC_SYS_755;
		classic_cfg.enabled = cfg->enabled ? 1 : 0;
		classic_cfg.mem_kb = mem;
		classic_cfg.sys_ver = ver;
		classic_prefs_save();
	}
	if (!classic_cfg.enabled || action == S8_CLASSIC_STOP) {
		S8AppEvent q = { { S8_S_APP, sizeof(q) }, S8_AE_QUIT };
		Client *c;

		for (c = clients; c; c = c->next)
			if (c->said_hello && !c->gone &&
			    (c->flags & S8_APP_CLASSIC))
				client_send(c, &q);
	}
	classic_changed();
}

/* ---- settings that outlast a restart ---- */

static void prefs_path(char *path, int size, int make_dir)
{
	snprintf(path, size, "%s/System Folder/Preferences", root_prefix());
	if (make_dir)
		mkdir(path, 0755);
	snprintf(path, size, "%s/System Folder/Preferences/Appearance",
		 root_prefix());
}

static void prefs_load(void)
{
	char path[S8_PATH_MAX + 64], line[64];
	int look = 0, accent = 0, pattern = 0;
	FILE *f;

	prefs_path(path, sizeof(path), 0);
	f = fopen(path, "r");
	while (f && fgets(line, sizeof(line), f)) {
		sscanf(line, "look=%d", &look);
		sscanf(line, "accent=%d", &accent);
		sscanf(line, "pattern=%d", &pattern);
	}
	if (f)
		fclose(f);
	s8_theme_make(&theme, look, accent, pattern, screen_depth == 1);
	screen_mono(theme.mono);
	classic_prefs_load();
}

void prefs_save(void)
{
	char path[S8_PATH_MAX + 64];
	FILE *f;

	prefs_path(path, sizeof(path), 1);
	f = fopen(path, "w");
	if (!f)
		return;		/* a disk that cannot be written: so be it */
	fprintf(f, "look=%d\naccent=%d\npattern=%d\n", theme.look,
		theme.accent_no, theme.pattern_no);
	fclose(f);
}

static void set_oom_score_adj(int score)
{
	char buf[16];
	int fd, n;

	fd = open("/proc/self/oom_score_adj", O_WRONLY | O_CLOEXEC);
	if (fd < 0)
		return;
	n = snprintf(buf, sizeof(buf), "%d\n", score);
	if (n > 0 && write(fd, buf, (size_t)n) < 0) {
		/* best effort (requires CAP_SYS_RESOURCE for negative values) */
	}
	close(fd);
}

/* ---- starting programs ---- */

int launch(const char *path, const char *arg)
{
	char real[PATH_MAX], runner[PATH_MAX];
	Client *c;
	int pid, i, slot = -1, is_mac = 0;

	/* An alias leads to the program itself. */
	if (!realpath(path, real)) {
		LOG("cannot start %s: %s", path, strerror(errno));
		return -1;
	}
	if (s8_mac_is_app(real)) {
		if (!classic_cfg.enabled) {
			LOG("Classic compatibility is off: not starting %s",
			    real);
			return -1;
		}
		snprintf(runner, sizeof(runner), "%s/System Folder/Classic",
			 root_prefix());
		is_mac = 1;
	}
	for (c = clients; c; c = c->next) {
		if (c->gone || strcmp(c->path, real))
			continue;
		/* It is running already: bring it forward instead. */
		wm_client_front(c);
		if (arg && *arg) {
			S8AppEvent m = { { S8_S_APP, sizeof(m) }, S8_AE_OPEN };

			snprintf(m.text, sizeof(m.text), "%s", arg);
			client_send(c, &m);
		}
		return 0;
	}
	for (i = 0; i < MAX_STARTED; i++) {
		if (started[i].pid && kill(started[i].pid, 0)) {
			started[i].pid = 0;	/* it ended without a word */
		} else if (started[i].pid && !strcmp(started[i].path, real) &&
			   !(arg && *arg)) {
			return 0;		/* still on its way up */
		}
		if (!started[i].pid && slot < 0)
			slot = i;
	}
	pid = fork();
	if (pid < 0) {
		LOG("cannot start %s: %s", real, strerror(errno));
		return -1;
	}
	if (pid == 0) {
		int null = open("/dev/null", O_RDONLY);

		set_oom_score_adj(0);
		if (null >= 0) {
			dup2(null, 0);
			if (null > 0)
				close(null);
		}
		signal(SIGCHLD, SIG_DFL);
		signal(SIGPIPE, SIG_DFL);
		if (chdir(s8_root)) {
			/* It starts wherever we are, then. */
		}
		if (is_mac) {
			if (arg && *arg)
				execl(runner, runner, real, arg, (char *)0);
			else
				execl(runner, runner, real, (char *)0);
			fprintf(stderr, "system8: cannot run %s: %s\n", runner,
				strerror(errno));
			_exit(127);
		}
		if (arg && *arg)
			execl(real, real, arg, (char *)0);
		else
			execl(real, real, (char *)0);
		fprintf(stderr, "system8: cannot run %s: %s\n", real,
			strerror(errno));
		_exit(127);
	}
	if (slot >= 0) {
		started[slot].pid = pid;
		started[slot].when = now_ms();
		snprintf(started[slot].path, sizeof(started[slot].path), "%s",
			 real);
	}
	return 0;
}

static void start_finder(void)
{
	char path[S8_PATH_MAX + 32];

	finder_at = 0;
	if (!want_finder || quitting || client_finder())
		return;
	snprintf(path, sizeof(path), "%s/System Folder/Finder", root_prefix());
	if (launch(path, ""))
		LOG("no Finder: the desktop stays empty");
}

void begin_shut_down(int how)
{
	S8AppEvent m = { { S8_S_APP, sizeof(m) }, S8_AE_QUIT };
	Client *c;

	if (quitting)
		return;
	quitting = 1;
	exit_status = how == S8_RESTART ? 11 : 10;
	quit_at = now_ms() + QUIT_WAIT_MS;
	for (c = clients; c; c = c->next)
		client_send(c, &m);
}

void quit_now(int status)
{
	char path[sizeof(socket_path) + 8];

	if (status == 10 || status == 11) {
		wm_shutdown_screen(status == 11 ? WM_SHUT_RESTART
						: WM_SHUT_DOWN);
		wm_paint();
		screen_flush();
		sound_close();
		screen_close_keep();
	} else {
		sound_close();
		screen_close();
	}
	input_close();
	unlink(socket_path);
	snprintf(path, sizeof(path), "%s.ctl", socket_path);
	unlink(path);
	exit(status);
}

/* ---- what programs ask for ---- */

static void say_welcome(Client *c)
{
	S8Welcome m = { { S8_S_WELCOME, sizeof(m) } };

	m.version = S8_PROTO_VERSION;
	m.screen_w = screen.w;
	m.screen_h = screen.h;
	m.depth = screen_depth;
	m.theme = theme;
	m.classic = classic_cfg;
	m.classic_running = classic_running_count();
	m.sound = sound_cfg;
	client_send(c, &m);
}

static void hello(Client *c, const S8Hello *m)
{
	struct ucred cred;
	socklen_t len = sizeof(cred);
	char link[40];
	int i, n;

	if (m->version != S8_PROTO_VERSION) {
		LOG("a program speaks version %d, not %d: turned away",
		    m->version, S8_PROTO_VERSION);
		c->gone = 1;
		return;
	}
	c->flags = m->flags;
	memcpy(c->name, m->name, sizeof(c->name));
	c->name[sizeof(c->name) - 1] = 0;
	memcpy(c->icon, m->icon, sizeof(c->icon));
	c->icon[sizeof(c->icon) - 1] = 0;
	/* Who is at the other end is for the kernel to say. */
	c->pid = m->pid;
	if (!getsockopt(c->fd, SOL_SOCKET, SO_PEERCRED, &cred, &len))
		c->pid = cred.pid;
	for (i = 0; i < MAX_STARTED; i++) {
		if (started[i].pid == c->pid) {
			snprintf(c->path, sizeof(c->path), "%s",
				 started[i].path);
			started[i].pid = 0;
		}
	}
	if (!c->path[0]) {
		snprintf(link, sizeof(link), "/proc/%d/exe", c->pid);
		n = readlink(link, c->path, sizeof(c->path) - 1);
		c->path[n > 0 ? n : 0] = 0;
	}
	c->said_hello = 1;
	c->pong = ping_serial;
	say_welcome(c);
	if (c->flags & S8_APP_FINDER)
		wm_splash_progress(96, "Loading desktop\xE2\x80\xA6");
	if (c->flags & S8_APP_CLASSIC)
		classic_changed();
	if (!active_client)
		wm_set_active_client(c);
	LOG("%s is running (pid %d)", c->name, c->pid);
}

static void list_apps(Client *to)
{
	S8Apps m = { { S8_S_APPS, sizeof(m) } };
	Client *c;

	for (c = clients; c && m.count < S8_APPS_MAX; c = c->next) {
		if (!c->said_hello || c->gone)
			continue;
		m.apps[m.count].pid = c->pid;
		m.apps[m.count].flags = c->flags;
		memcpy(m.apps[m.count].name, c->name, S8_NAME_MAX);
		memcpy(m.apps[m.count].icon, c->icon, S8_NAME_MAX);
		m.count++;
	}
	client_send(to, &m);
}

/* One message from c. fd is the file that came with it, or -1. Returns
 * nonzero if it kept the file. */
static int handle(Client *c, const char *buf, int n, int fd)
{
	const S8Header *h = (const S8Header *)buf;
	Window *w;

#define NEED(T) \
	if (n < (int)sizeof(T)) { \
		LOG("%s: message %d is too short", c->name, h->type); \
		return 0; \
	}
	if (h->type == S8_C_HELLO) {
		NEED(S8Hello);
		hello(c, (const S8Hello *)buf);
		return 0;
	}
	if (!c->said_hello)
		return 0;
	switch (h->type) {
	case S8_C_WINDOW_NEW: {
		NEED(S8WindowNew);
		if (wm_find(c, ((const S8WindowNew *)buf)->id)) {
			LOG("%s: window made twice", c->name);
			return 0;
		}
		wm_window_new(c, (const S8WindowNew *)buf, fd);
		return 1;
	}
	case S8_C_WINDOW_FREE:
		NEED(S8WindowRef);
		w = wm_find(c, ((const S8WindowRef *)buf)->id);
		if (w)
			wm_window_free(w);
		break;
	case S8_C_WINDOW_SHOW:
		NEED(S8WindowShow);
		w = wm_find(c, ((const S8WindowShow *)buf)->id);
		if (w)
			wm_window_show(w, ((const S8WindowShow *)buf)->show);
		break;
	case S8_C_WINDOW_FRONT:
		NEED(S8WindowRef);
		w = wm_find(c, ((const S8WindowRef *)buf)->id);
		if (w)
			wm_window_front(w);
		break;
	case S8_C_WINDOW_TITLE: {
		S8WindowTitle m;

		NEED(S8WindowTitle);
		memcpy(&m, buf, sizeof(m));
		m.title[sizeof(m.title) - 1] = 0;
		w = wm_find(c, m.id);
		if (w)
			wm_window_title(w, m.title);
		break;
	}
	case S8_C_WINDOW_PLACE:
		NEED(S8WindowPlace);
		w = wm_find(c, ((const S8WindowPlace *)buf)->id);
		if (!w)
			break;
		wm_window_place(w, (const S8WindowPlace *)buf, fd);
		return 1;
	case S8_C_WINDOW_DAMAGE: {
		const S8WindowDamage *m = (const S8WindowDamage *)buf;

		NEED(S8WindowDamage);
		w = wm_find(c, m->id);
		if (w) {
			const S8DamageRect *more =
				(const S8DamageRect *)(buf + sizeof(*m));
			int k, extra = (n - (int)sizeof(*m)) /
				       (int)sizeof(*more);

			wm_window_damage(w, s8_rect(m->x, m->y, m->w, m->h));
			for (k = 0; k < extra; k++)
				wm_window_damage(w, s8_rect(more[k].x,
							    more[k].y,
							    more[k].w,
							    more[k].h));
		}
		break;
	}
	case S8_C_WINDOW_LIMITS: {
		const S8WindowLimits *m = (const S8WindowLimits *)buf;

		NEED(S8WindowLimits);
		w = wm_find(c, m->id);
		if (w) {
			w->min_w = m->min_w;
			w->min_h = m->min_h;
			w->max_w = m->max_w;
			w->max_h = m->max_h;
		}
		break;
	}
	case S8_C_MENUS:
		NEED(S8Menus);
		menu_client_set(c, buf + sizeof(S8Menus), n - sizeof(S8Menus),
				((const S8Menus *)buf)->count);
		break;
	case S8_C_POPUP:
		NEED(S8Popup);
		menu_popup(c, (const S8Popup *)buf, buf + sizeof(S8Popup),
			   n - sizeof(S8Popup));
		wm_menu_took_mouse();
		break;
	case S8_C_CURSOR:
		NEED(S8CursorSet);
		c->cursor = ((const S8CursorSet *)buf)->cursor;
		wm_cursor_changed();
		break;
	case S8_C_DRAG:
		NEED(S8Drag);
		wm_drag_begin(c, (const S8Drag *)buf);
		break;
	case S8_C_BEEP:
		wm_beep();
		break;
	case S8_C_ZOOM:
		NEED(S8Zoom);
		wm_zoom((const S8Zoom *)buf);
		break;
	case S8_C_LAUNCH: {
		S8Launch m;

		NEED(S8Launch);
		memcpy(&m, buf, sizeof(m));
		m.path[sizeof(m.path) - 1] = 0;
		m.arg[sizeof(m.arg) - 1] = 0;
		launch(m.path, m.arg);
		break;
	}
	case S8_C_SEND: {
		S8AppEvent m;
		Client *to;

		NEED(S8AppEvent);
		memcpy(&m, buf, sizeof(m));
		m.app[sizeof(m.app) - 1] = 0;
		m.text[sizeof(m.text) - 1] = 0;
		m.hdr.type = S8_S_APP;
		to = m.app[0] ? client_named(m.app) : client_finder();
		if (to)
			client_send(to, &m);
		break;
	}
	case S8_C_LOOK: {
		const S8LookSet *m = (const S8LookSet *)buf;

		NEED(S8LookSet);
		wm_look(m->look, m->accent, m->pattern);
		prefs_save();
		break;
	}
	case S8_C_SHUT_DOWN:
		NEED(S8ShutDown);
		begin_shut_down(((const S8ShutDown *)buf)->how);
		break;
	case S8_C_PONG:
		NEED(S8Ping);
		c->pong = ((const S8Ping *)buf)->serial;
		break;
	case S8_C_APPS:
		list_apps(c);
		break;
	case S8_C_SCRAP_SET: {
		const S8Scrap *m = (const S8Scrap *)buf;
		int room = n - (int)offsetof(S8Scrap, text);

		if (room < 0 || m->length > room)
			break;
		free(scrap);
		scrap = malloc(m->length + 1);
		scrap_len = scrap ? m->length : 0;
		if (scrap)
			memcpy(scrap, m->text, m->length);
		break;
	}
	case S8_C_SCRAP_GET: {
		S8Scrap *m = calloc(1, sizeof(*m));

		if (!m)
			break;
		m->hdr.type = S8_S_SCRAP;
		m->hdr.size = offsetof(S8Scrap, text) + scrap_len;
		m->length = scrap_len;
		if (scrap_len)
			memcpy(m->text, scrap, scrap_len);
		client_send(c, m);
		free(m);
		break;
	}
	case S8_C_CLASSIC_SET: {
		const S8ClassicSet *m = (const S8ClassicSet *)buf;

		NEED(S8ClassicSet);
		classic_set(&m->cfg, m->action);
		break;
	}
	case S8_C_SOUND_SET: {
		S8SoundSet m;

		NEED(S8SoundSet);
		memcpy(&m, buf, sizeof(m));
		m.cfg.alert[sizeof(m.cfg.alert) - 1] = 0;
		sound_set(&m.cfg, m.action);
		break;
	}
	case S8_C_SOUND_LIST:
		sound_list_send(c);
		break;
	case S8_C_SOUND_PLAY: {
		S8SoundPlay m;

		NEED(S8SoundPlay);
		memcpy(&m, buf, sizeof(m));
		m.name[sizeof(m.name) - 1] = 0;
		if (!sound_play(m.name))
			menu_flash_bar();
		break;
	}
	case S8_C_SOUND_PCM: {
		S8SoundPcm m;
		const size_t hdr_sz = offsetof(S8SoundPcm, samples);

		if (n < (int)hdr_sz)
			break;
		memcpy(&m, buf, hdr_sz);
		if (m.count == 0 || m.count > S8_SOUND_PCM_MAX ||
		    hdr_sz + m.count > (size_t)n)
			break;
		sound_pcm((const uint8_t *)buf + hdr_sz, (int)m.count);
		break;
	}
	default:
		LOG("%s: unknown message %d", c->name, h->type);
		break;
	}
#undef NEED
	return 0;
}

static void client_read(Client *c)
{
	/* Aligned, since the messages are read in place as structures. */
	static union {
		char bytes[S8_MAX_MSG];
		uint32_t align;
	} buf;

	while (!c->gone) {
		union {
			char bytes[CMSG_SPACE(4 * sizeof(int))];
			struct cmsghdr align;
		} control;
		struct iovec iov = { buf.bytes, sizeof(buf.bytes) };
		struct msghdr mh = { 0 };
		struct cmsghdr *cm;
		int fd = -1, n, i;

		mh.msg_iov = &iov;
		mh.msg_iovlen = 1;
		mh.msg_control = control.bytes;
		mh.msg_controllen = sizeof(control.bytes);
		n = recvmsg(c->fd, &mh, MSG_DONTWAIT | MSG_CMSG_CLOEXEC);
		if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
			return;
		if (n <= 0) {
			c->gone = 1;
			return;
		}
		for (cm = CMSG_FIRSTHDR(&mh); cm; cm = CMSG_NXTHDR(&mh, cm)) {
			int count, fds[4];

			if (cm->cmsg_level != SOL_SOCKET ||
			    cm->cmsg_type != SCM_RIGHTS)
				continue;
			count = (cm->cmsg_len - CMSG_LEN(0)) / sizeof(int);
			memcpy(fds, CMSG_DATA(cm), count * sizeof(int));
			/* One file a message; any more are not wanted. */
			for (i = 0; i < count; i++) {
				if (fd < 0)
					fd = fds[i];
				else
					close(fds[i]);
			}
		}
		if ((mh.msg_flags & MSG_TRUNC) || n < (int)sizeof(S8Header) ||
		    ((S8Header *)buf.bytes)->size != n) {
			LOG("%s: a message of %d bytes that does not add up",
			    c->name[0] ? c->name : "a program", n);
			if (fd >= 0)
				close(fd);
			continue;
		}
		if (!handle(c, buf.bytes, n, fd) && fd >= 0)
			close(fd);
	}
}

static void client_free(Client *c)
{
	Client **link;
	int was_finder = c->said_hello && (c->flags & S8_APP_FINDER);
	int was_classic = c->said_hello && (c->flags & S8_APP_CLASSIC);

	if (c->said_hello)
		LOG("%s has quit", c->name);
	wm_client_gone(c);
	menu_client_free(c);
	for (link = &clients; *link; link = &(*link)->next) {
		if (*link == c) {
			*link = c->next;
			break;
		}
	}
	while (c->out_head) {
		Out *out = c->out_head;

		c->out_head = out->next;
		free(out);
	}
	close(c->fd);
	free(c);
	menu_layout();
	if (was_classic)
		classic_changed();
	if (was_finder && !quitting && want_finder) {
		/* The desktop is not optional. */
		finder_at = now_ms() + FINDER_AGAIN_MS;
		if (!finder_at)
			finder_at = 1;
	}
}

static void accept_client(void)
{
	int fd = accept4(listen_fd, 0, 0, SOCK_CLOEXEC | SOCK_NONBLOCK);
	Client *c;

	if (fd < 0)
		return;
	c = calloc(1, sizeof(*c));
	if (!c) {
		close(fd);
		return;
	}
	c->fd = fd;
	c->next = clients;
	clients = c;
}

/* ---- starting up, and the loop ---- */

static int listen_at(const char *path, int type)
{
	struct sockaddr_un addr = { .sun_family = AF_UNIX };
	int fd = socket(AF_UNIX, type | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);

	if (fd < 0)
		return -1;
	snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);
	unlink(path);
	if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) ||
	    listen(fd, 16)) {
		LOG("%s: %s", path, strerror(errno));
		close(fd);
		return -1;
	}
	return fd;
}

static void on_signal(int sig)
{
	signalled = sig;
}

static void on_crash(int sig)
{
	/* Give the text console back before going down, or whatever comes
	 * after has a screen nobody can read. */
	screen_close();
	signal(sig, SIG_DFL);
	raise(sig);
}

/* The disk we are on, from where this program is: the folder that holds
 * the folder that holds it. */
static const char *root_from_self(void)
{
	static char path[PATH_MAX];
	char *slash;
	int n = readlink("/proc/self/exe", path, sizeof(path) - 1);

	if (n <= 0)
		return "/";
	path[n] = 0;
	slash = strrchr(path, '/');
	if (!slash || slash == path)
		return "/";
	*slash = 0;
	slash = strrchr(path, '/');
	if (!slash || strcmp(slash, "/System Folder"))
		return "/";
	*slash = 0;
	return path[0] ? path : "/";
}

static int soonest(int a, int b)
{
	if (a < 0)
		return b;
	if (b < 0)
		return a;
	return a < b ? a : b;
}

static int until(uint32_t when, uint32_t now)
{
	int wait;

	if (!when)
		return -1;
	wait = (int32_t)(when - now);
	return wait > 0 ? wait : 0;
}

int main(int argc, char **argv)
{
	const char *fb_spec = getenv("S8_FB");
	const char *audio_spec = getenv("S8_AUDIO");
	const char *root = getenv("S8_ROOT");
	const char *shot_path = 0;
	char ctl_path[sizeof(socket_path) + 8];
	int use_input = 1;
	int shut_mode = SHUT_MODE_NONE;
	int i;

	if (getenv(S8_SOCKET_ENV))
		snprintf(socket_path, sizeof(socket_path), "%s",
			 getenv(S8_SOCKET_ENV));
	for (i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "-fb") && i + 1 < argc)
			fb_spec = argv[++i];
		else if (!strcmp(argv[i], "-audio") && i + 1 < argc)
			audio_spec = argv[++i];
		else if (!strcmp(argv[i], "-root") && i + 1 < argc)
			root = argv[++i];
		else if (!strcmp(argv[i], "-socket") && i + 1 < argc)
			snprintf(socket_path, sizeof(socket_path), "%s",
				 argv[++i]);
		else if (!strcmp(argv[i], "-shot") && i + 1 < argc)
			shot_path = argv[++i];
		else if (!strcmp(argv[i], "-nofinder"))
			want_finder = 0;
		else if (!strcmp(argv[i], "-noinput"))
			use_input = 0;
		else if (!strcmp(argv[i], "-poweroff"))
			shut_mode = SHUT_MODE_POWEROFF;
		else if (!strcmp(argv[i], "-restart"))
			shut_mode = SHUT_MODE_RESTART;
		else if (!strcmp(argv[i], "-unmount"))
			shut_mode = SHUT_MODE_UNMOUNT;
		else if (!strcmp(argv[i], "-safe-off"))
			shut_mode = SHUT_MODE_SAFE_OFF;
		else if (!strcmp(argv[i], "-shutting-down"))
			shut_mode = SHUT_MODE_SHUTTING_DOWN;
		else {
			fprintf(stderr, "usage: %s [-fb SPEC] [-audio SPEC] "
				"[-root DIR] [-socket PATH] [-nofinder] "
				"[-noinput] [-poweroff|-restart|-unmount|"
				"-safe-off|-shutting-down] [-shot PATH]\n",
				argv[0]);
			return 2;
		}
	}
	s8_root = root ? root : root_from_self();
	if (!fb_spec)
		fb_spec = "fbdev";
	if (shut_mode != SHUT_MODE_NONE)
		return shutdown_run(shut_mode, fb_spec, shot_path);

	signal(SIGPIPE, SIG_IGN);
	signal(SIGCHLD, SIG_IGN);	/* children are not waited for */
	signal(SIGINT, on_signal);
	signal(SIGTERM, on_signal);
	signal(SIGHUP, on_signal);
	set_oom_score_adj(-500);	/* keep display server alive under OOM */

	sound_open(audio_spec, fb_spec, socket_path);
	if (screen_open(fb_spec)) {
		sound_close();
		LOG("no screen to draw on");
		return 1;
	}
	signal(SIGSEGV, on_crash);
	signal(SIGBUS, on_crash);
	signal(SIGABRT, on_crash);
	signal(SIGFPE, on_crash);
	signal(SIGILL, on_crash);
	LOG("screen: %s; sound: %s; disk: %s", screen_describe(),
	    sound_describe(), s8_root);

	listen_fd = listen_at(socket_path, SOCK_SEQPACKET);
	if (listen_fd < 0) {
		screen_close();
		return 1;
	}
	snprintf(ctl_path, sizeof(ctl_path), "%s.ctl", socket_path);
	control_open(ctl_path);
	setenv(S8_SOCKET_ENV, socket_path, 1);
	setenv("S8_ROOT", s8_root, 1);

	prefs_load();
	if (use_input && strncmp(fb_spec, "mem:", 4))
		input_open();
	mouse_x = screen.w / 2;
	mouse_y = screen.h / 2;
	wm_init();
	menu_layout();
	wm_splash(want_finder);
	finder_at = want_finder ? now_ms() | 1 : 0;

	for (;;) {
		struct pollfd fds[8 + 8 + 8 + 64];
		Client *who[64];
		Client *c, *next;
		int input[8], control[8];
		int ninput, ncontrol, nclients = 0, n = 0, wait;
		uint32_t now;

		wm_flush_motion();
		wm_refresh();

		now = now_ms();
		wait = soonest(wm_next_tick(now), menu_next_tick(now));
		wait = soonest(wait, control_next_tick(now));
		wait = soonest(wait, until(finder_at, now));
		if (quitting)
			wait = soonest(wait, until(quit_at, now));

		fds[n++] = (struct pollfd){ listen_fd, POLLIN, 0 };
		ninput = input_fds(input, 8);
		for (i = 0; i < ninput; i++)
			fds[n++] = (struct pollfd){ input[i], POLLIN, 0 };
		ncontrol = control_fds(control, 8);
		for (i = 0; i < ncontrol; i++)
			fds[n++] = (struct pollfd){ control[i], POLLIN, 0 };
		for (c = clients; c && nclients < 64; c = c->next) {
			who[nclients++] = c;
			fds[n++] = (struct pollfd){
				c->fd, POLLIN | (c->out_head ? POLLOUT : 0), 0 };
		}
		if (poll(fds, n, wait) < 0 && errno != EINTR) {
			LOG("poll: %s", strerror(errno));
			quit_now(1);
		}
		if (signalled)
			quit_now(0);

		n = 0;
		if (fds[n++].revents & POLLIN)
			accept_client();
		for (i = 0; i < ninput; i++, n++)
			if (fds[n].revents & POLLIN)
				input_read(input[i]);
		for (i = 0; i < ncontrol; i++, n++)
			if (fds[n].revents & (POLLIN | POLLHUP))
				control_ready(control[i]);
		for (i = 0; i < nclients; i++, n++) {
			if (fds[n].revents & POLLOUT)
				client_flush(who[i]);
			if (fds[n].revents & (POLLIN | POLLHUP | POLLERR))
				client_read(who[i]);
		}
		for (c = clients; c; c = next) {
			next = c->next;
			if (c->gone)
				client_free(c);
		}

		now = now_ms();
		wm_tick(now);
		menu_tick(now);
		control_tick(now);
		if (finder_at && (int32_t)(now - finder_at) >= 0)
			start_finder();
		if (quitting && (!clients || (int32_t)(now - quit_at) >= 0))
			quit_now(exit_status);
	}
}
