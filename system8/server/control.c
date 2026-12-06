/* SPDX-License-Identifier: GPL-2.0 */
/*
 * The back door: a second socket, where one line of text is a command.
 *
 * It is how the tests work the mouse and keyboard without hands, look at
 * the screen without eyes, and find out what windows there are. tools/
 * s8ctl.c is the other end. Each connection carries one command and gets
 * back whatever the command has to say, then a last line: "ok", or
 * "error: " and why.
 *
 *   move X Y            put the pointer there
 *   down, up            press and release the mouse button
 *   fresh               the next press is a first click, however soon
 *                       after the last one it comes
 *   click X Y [N]       a click there; N of them make a double click
 *   drag X Y X2 Y2      press at one place, let go at the other
 *   key NAME            a key: a character, or return, enter, tab, esc,
 *                       delete, del, left, right, up, down, home, end,
 *                       pageup, pagedown, space; with cmd+, shift+, opt+
 *                       or ctrl+ in front for those held down
 *   type TEXT           the characters, one key each
 *   hold [NAME...]      the modifier keys held from now on (cmd, shift,
 *                       opt, ctrl), for clicks and drags; none lets go
 *   shot FILE           the real screen as it stands, as a PPM picture
 *   census              how many pixels of the real screen are what color
 *   windows             one line for each window, front to back
 *   menus               the menu bar's titles, and an open menu's items
 *   apps                the programs that are running
 *                       (in these three a tab parts one thing from the next)
 *   screen              what the screen is like, where the pointer is, and
 *                       how long this machine takes to paint
 *   sync                answers when every program has caught up and
 *                       nothing on the screen is still moving
 *   time COMMAND...     does what another of these would, waits as sync
 *                       does, and says how long it all took: how fast
 *                       is this machine at opening a window?
 *   look L A P          appearance, accent color and desktop pattern
 *   sound [ARGS...]     inspect or change alert sound and volume (0..7)
 *   quit [STATUS]       stop the window server
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/un.h>

#include "server.h"

#define MAX_CONNS	6
#define SYNC_WAIT_MS	8000
/* Whoever asks how long something takes has more patience: for a copy
 * that goes on behind the scenes on a slow machine, say. */
#define TIME_WAIT_MS	60000
/* What a program does on hearing from us may make us tell it something
 * more, which it then acts on in turn: "caught up" means a few rounds of
 * question and answer with nothing left over. */
#define SYNC_ROUNDS	3

static int listen_fd = -1;
static struct {
	int fd;
	int waiting;		/* rounds of question and answer still to go */
	int timed;		/* the answer is how long it took */
	uint32_t since;
	uint32_t serial;
	uint32_t deadline;
} conns[MAX_CONNS];

int control_open(const char *path)
{
	struct sockaddr_un addr = { .sun_family = AF_UNIX };
	int i;

	for (i = 0; i < MAX_CONNS; i++)
		conns[i].fd = -1;
	listen_fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK,
			   0);
	if (listen_fd < 0)
		return -1;
	snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);
	unlink(path);
	if (bind(listen_fd, (struct sockaddr *)&addr, sizeof(addr)) ||
	    listen(listen_fd, 8)) {
		close(listen_fd);
		listen_fd = -1;
		return -1;
	}
	return 0;
}

int control_fds(int *fds, int max)
{
	int n = 0, i;

	if (listen_fd >= 0 && n < max)
		fds[n++] = listen_fd;
	for (i = 0; i < MAX_CONNS && n < max; i++)
		if (conns[i].fd >= 0 && !conns[i].waiting)
			fds[n++] = conns[i].fd;
	return n;
}

static void reply(int slot, const char *text, const char *error)
{
	char last[160];
	int fd = conns[slot].fd;

	if (text && *text && write(fd, text, strlen(text)) < 0)
		error = 0;
	if (error)
		snprintf(last, sizeof(last), "error: %s\n", error);
	else
		snprintf(last, sizeof(last), "ok\n");
	if (write(fd, last, strlen(last)) < 0) {
		/* Whoever asked has left: nothing to tell. */
	}
	close(fd);
	conns[slot].fd = -1;
	conns[slot].waiting = 0;
}

static const struct {
	const char *name;
	int key;
	unsigned ch;
} keys[] = {
	{ "return", S8_KEY_RETURN, '\r' }, { "enter", S8_KEY_ENTER, '\r' },
	{ "tab", S8_KEY_TAB, '\t' }, { "esc", S8_KEY_ESCAPE, 27 },
	{ "delete", S8_KEY_BACKSPACE, 8 }, { "del", S8_KEY_DELETE, 127 },
	{ "left", S8_KEY_LEFT, 0 }, { "right", S8_KEY_RIGHT, 0 },
	{ "up", S8_KEY_UP, 0 }, { "down", S8_KEY_DOWN, 0 },
	{ "home", S8_KEY_HOME, 0 }, { "end", S8_KEY_END, 0 },
	{ "pageup", S8_KEY_PAGE_UP, 0 }, { "pagedown", S8_KEY_PAGE_DOWN, 0 },
	{ "space", 0, ' ' },
};

static const char *press_key(const char *name)
{
	int mods = 0;
	unsigned i;

	for (;;) {
		if (!strncmp(name, "cmd+", 4))
			mods |= S8_MOD_CMD, name += 4;
		else if (!strncmp(name, "shift+", 6))
			mods |= S8_MOD_SHIFT, name += 6;
		else if (!strncmp(name, "opt+", 4))
			mods |= S8_MOD_OPTION, name += 4;
		else if (!strncmp(name, "ctrl+", 5))
			mods |= S8_MOD_CTRL, name += 5;
		else
			break;
	}
	for (i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
		if (!strcmp(name, keys[i].name)) {
			input_key(keys[i].key, keys[i].ch, mods, 0);
			return 0;
		}
	}
	if (name[0] && !name[1]) {
		unsigned ch = (unsigned char)name[0];

		if (mods & S8_MOD_SHIFT)
			ch = toupper((int)ch);
		input_key(0, ch, mods, 0);
		return 0;
	}
	return "no such key";
}

/* Runs one command. Returns 0 if the answer has to wait. */
static int run(int slot, char *line)
{
	static char out[8192];
	char *cmd = strtok(line, " \t\r\n");
	char *rest = cmd ? strtok(0, "\r\n") : 0;
	const char *error = 0;
	int a = 0, b = 0, c = 0, d = 0, n;

	out[0] = 0;
	if (!rest)
		rest = "";
	while (*rest == ' ')
		rest++;
	if (cmd && !strcmp(cmd, "time")) {
		/* The clock starts; the rest of the line is the command. */
		conns[slot].timed = 1;
		conns[slot].since = now_ms();
		cmd = strtok(rest, " \t\r\n");
		rest = cmd ? strtok(0, "\r\n") : 0;
		if (!rest)
			rest = "";
		while (*rest == ' ')
			rest++;
	}
	if (!cmd) {
		error = "no command";
	} else if (!strcmp(cmd, "move")) {
		if (sscanf(rest, "%d %d", &a, &b) != 2)
			error = "move X Y";
		else
			input_warp(a, b);
	} else if (!strcmp(cmd, "down")) {
		input_button(1);
	} else if (!strcmp(cmd, "up")) {
		input_button(0);
	} else if (!strcmp(cmd, "fresh")) {
		wm_forget_click();
	} else if (!strcmp(cmd, "click")) {
		n = sscanf(rest, "%d %d %d", &a, &b, &c);
		if (n < 2) {
			error = "click X Y [N]";
		} else {
			/* A click of its own, whatever came just before. */
			wm_forget_click();
			input_warp(a, b);
			for (n = n < 3 || c < 1 ? 1 : c; n > 0; n--) {
				input_button(1);
				input_button(0);
			}
		}
	} else if (!strcmp(cmd, "drag")) {
		if (sscanf(rest, "%d %d %d %d", &a, &b, &c, &d) != 4) {
			error = "drag X Y X2 Y2";
		} else {
			wm_forget_click();
			input_warp(a, b);
			input_button(1);
			for (n = 1; n <= 8; n++)
				input_warp(a + (c - a) * n / 8,
					   b + (d - b) * n / 8);
			input_button(0);
		}
	} else if (!strcmp(cmd, "key")) {
		error = press_key(rest);
	} else if (!strcmp(cmd, "type")) {
		for (; *rest; rest++)
			input_key(0, (unsigned char)*rest, 0, 0);
	} else if (!strcmp(cmd, "hold")) {
		input_hold((strstr(rest, "cmd") ? S8_MOD_CMD : 0) |
			   (strstr(rest, "shift") ? S8_MOD_SHIFT : 0) |
			   (strstr(rest, "opt") ? S8_MOD_OPTION : 0) |
			   (strstr(rest, "ctrl") ? S8_MOD_CTRL : 0));
	} else if (!strcmp(cmd, "shot")) {
		/* What is on the glass, so first put everything there. */
		wm_paint();
		screen_flush();
		if (!*rest || screen_shot(rest))
			error = "the picture could not be written";
	} else if (!strcmp(cmd, "census")) {
		wm_paint();
		screen_flush();
		screen_census(out, sizeof(out));
	} else if (!strcmp(cmd, "windows")) {
		wm_list(out, sizeof(out));
	} else if (!strcmp(cmd, "menus")) {
		menu_list(out, sizeof(out));
	} else if (!strcmp(cmd, "apps")) {
		Client *app;

		n = 0;
		for (app = clients; app && n < (int)sizeof(out) - 400;
		     app = app->next)
			if (app->said_hello)
				n += snprintf(out + n, sizeof(out) - n,
					      "app\tpid=%d\tfront=%d\tname=%s\t"
					      "path=%s\tclassic=%d\n", app->pid,
					      app == active_client, app->name,
					      app->path,
					      !!(app->flags & S8_APP_CLASSIC));
	} else if (!strcmp(cmd, "screen")) {
		snprintf(out, sizeof(out), "%s\npointer %d,%d\n"
			 "speed %u ms for 65536 pixels\n",
			 screen_describe(), mouse_x, mouse_y, wm_speed());
	} else if (!strcmp(cmd, "sync")) {
		conns[slot].waiting = SYNC_ROUNDS;
		conns[slot].serial = ping_all();
		conns[slot].deadline = now_ms() + SYNC_WAIT_MS;
		return 0;
	} else if (!strcmp(cmd, "look")) {
		if (sscanf(rest, "%d %d %d", &a, &b, &c) != 3)
			error = "look APPEARANCE ACCENT PATTERN";
		else
			wm_look(a, b, c);
	} else if (!strcmp(cmd, "classic")) {
		if (!*rest) {
			snprintf(out, sizeof(out),
				 "classic\tenabled=%d\tmem_kb=%u\t"
				 "sys_ver=0x%04x\trunning=%d\n",
				 classic_cfg.enabled, classic_cfg.mem_kb,
				 classic_cfg.sys_ver, classic_running_count());
		} else if (!strcmp(rest, "stop")) {
			classic_set(0, S8_CLASSIC_STOP);
		} else {
			S8ClassicCfg cfg = classic_cfg;
			char mode[16] = "";
			unsigned mem = cfg.mem_kb, ver = cfg.sys_ver;

			n = sscanf(rest, "%15s %u %x", mode, &mem, &ver);
			if (n >= 1 && !strcmp(mode, "on"))
				cfg.enabled = 1;
			else if (n >= 1 && !strcmp(mode, "off"))
				cfg.enabled = 0;
			else
				error = "classic [on|off [MEM_KB [SYS_VER]]|stop]";
			if (!error) {
				cfg.mem_kb = (uint16_t)mem;
				cfg.sys_ver = (uint16_t)ver;
				classic_set(&cfg, S8_CLASSIC_APPLY);
			}
		}
	} else if (!strcmp(cmd, "sound")) {
		if (!*rest) {
			sound_status(out, sizeof(out));
		} else if (!strcmp(rest, "list")) {
			sound_list_text(out, sizeof(out));
		} else if (!strcmp(rest, "beep")) {
			wm_beep();
		} else if (!strncmp(rest, "play ", 5)) {
			if (!sound_play(rest + 5))
				menu_flash_bar();
		} else if (!strncmp(rest, "vol ", 4)) {
			S8SoundCfg cfg = sound_cfg;
			int vol = atoi(rest + 4);

			if (vol < S8_SOUND_VOL_MIN || vol > S8_SOUND_VOL_MAX) {
				error = "sound vol 0..7";
			} else {
				cfg.volume = (uint8_t)vol;
				cfg.muted = (vol == 0) ? 1 : 0;
				sound_set(&cfg, S8_SOUND_APPLY);
			}
		} else if (!strncmp(rest, "mute ", 5)) {
			S8SoundCfg cfg = sound_cfg;

			if (!strcmp(rest + 5, "on") || !strcmp(rest + 5, "1"))
				cfg.muted = 1;
			else if (!strcmp(rest + 5, "off") || !strcmp(rest + 5, "0")) {
				cfg.muted = 0;
				if (cfg.volume == 0)
					cfg.volume = 1;
			} else {
				error = "sound mute on|off";
			}
			if (!error)
				sound_set(&cfg, S8_SOUND_APPLY);
		} else if (!strncmp(rest, "alert ", 6) && rest[6]) {
			S8SoundCfg cfg = sound_cfg;

			snprintf(cfg.alert, sizeof(cfg.alert), "%s", rest + 6);
			sound_set(&cfg, S8_SOUND_APPLY);
		} else {
			error = "sound [list|beep|play NAME|vol 0..7|mute on|off|alert NAME]";
		}
	} else if (!strcmp(cmd, "quit")) {
		reply(slot, "", 0);
		quit_now(atoi(rest));
	} else {
		error = "no such command";
	}
	if (conns[slot].timed && !error) {
		/* The answer is the time, when all has settled. */
		conns[slot].waiting = SYNC_ROUNDS;
		conns[slot].serial = ping_all();
		conns[slot].deadline = now_ms() + TIME_WAIT_MS;
		return 0;
	}
	reply(slot, out, error);
	return 1;
}

void control_ready(int fd)
{
	char line[512];
	int i, n;

	if (fd == listen_fd) {
		int conn = accept4(listen_fd, 0, 0, SOCK_CLOEXEC);

		if (conn < 0)
			return;
		for (i = 0; i < MAX_CONNS; i++) {
			if (conns[i].fd < 0) {
				conns[i].fd = conn;
				conns[i].waiting = 0;
				conns[i].timed = 0;
				return;
			}
		}
		close(conn);
		return;
	}
	for (i = 0; i < MAX_CONNS; i++)
		if (conns[i].fd == fd)
			break;
	if (i == MAX_CONNS)
		return;
	/* A command is short and arrives in one piece. */
	n = read(fd, line, sizeof(line) - 1);
	if (n <= 0) {
		close(fd);
		conns[i].fd = -1;
		return;
	}
	line[n] = 0;
	run(i, line);
}

void control_tick(uint32_t now)
{
	int i;

	for (i = 0; i < MAX_CONNS; i++) {
		if (conns[i].fd < 0 || !conns[i].waiting)
			continue;
		if (pongs_in(conns[i].serial) && wm_next_tick(now) < 0 &&
		    !programs_starting()) {
			char took[48] = "";

			if (--conns[i].waiting > 0) {
				conns[i].serial = ping_all();
				continue;
			}
			if (conns[i].timed)
				snprintf(took, sizeof(took), "took %u ms\n",
					 (unsigned)(now - conns[i].since));
			reply(i, took, 0);
		} else if ((int32_t)(now - conns[i].deadline) >= 0) {
			reply(i, "", "a program did not answer in time");
		}
	}
}

int control_next_tick(uint32_t now)
{
	int i;

	/* While somebody waits, look again soon: answers arrive as
	 * messages, which wake the loop anyway, but a deadline does not. */
	for (i = 0; i < MAX_CONNS; i++)
		if (conns[i].fd >= 0 && conns[i].waiting)
			return 50;
	return -1;
}
