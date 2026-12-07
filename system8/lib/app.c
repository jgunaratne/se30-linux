/* SPDX-License-Identifier: GPL-2.0 */
/* A program's side of the conversation with the window server. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>

#include "s8/app.h"

#define MAX_WATCHES	8
#define BLINK_MS	500

typedef struct Msg {
	struct Msg *next;
	int size;
	union {
		S8Header hdr;
		char bytes[1];
	} m;
} Msg;

static int sock = -1;
static int server_gone;
static S8Welcome welcome;
static S8Theme theme;
static S8ClassicCfg classic_cfg;
static int classic_running;
static S8SoundCfg sound_cfg;
static S8Window *windows;
static uint32_t next_id = 1;
static int quit;
static int (*app_handler)(S8Event *ev);
static void (*idle_fn)(void);
static int idle_ms;
static uint32_t idle_next, blink_next;
static struct {
	int fd;
	void (*fn)(int fd);
} watches[MAX_WATCHES];
static int nwatches;
static int cursor_now = -1;
static Msg *q_head, *q_tail;
/* Things going on behind the scenes, and the question whether the program
 * has caught up, which is not answered while there are any. */
static int busy, holding;
static S8Ping held_ping;

static uint32_t now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint32_t)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

/* ---- messages out ---- */

/* msg starts with an S8Header that says how long it is. fd: a file to send
 * along, or -1. */
static void post(const void *msg, int fd)
{
	const S8Header *h = msg;
	struct iovec iov = { (void *)msg, h->size };
	struct msghdr mh = { 0 };
	union {
		char bytes[CMSG_SPACE(sizeof(int))];
		struct cmsghdr align;
	} control;

	if (sock < 0 || server_gone)
		return;
	mh.msg_iov = &iov;
	mh.msg_iovlen = 1;
	if (fd >= 0) {
		struct cmsghdr *cm;

		memset(&control, 0, sizeof(control));
		mh.msg_control = control.bytes;
		mh.msg_controllen = sizeof(control.bytes);
		cm = CMSG_FIRSTHDR(&mh);
		cm->cmsg_level = SOL_SOCKET;
		cm->cmsg_type = SCM_RIGHTS;
		cm->cmsg_len = CMSG_LEN(sizeof(int));
		memcpy(CMSG_DATA(cm), &fd, sizeof(int));
	}
	while (sendmsg(sock, &mh, MSG_NOSIGNAL) < 0) {
		if (errno == EINTR)
			continue;
		server_gone = 1;
		return;
	}
}

static void post_simple(int type)
{
	S8Header h = { type, sizeof(h) };

	post(&h, -1);
}

/* ---- messages in ---- */

static void enqueue(const char *data, int size)
{
	Msg *msg = malloc(offsetof(Msg, m) + size);

	if (!msg)
		return;
	msg->next = 0;
	msg->size = size;
	memcpy(msg->m.bytes, data, size);
	if (q_tail)
		q_tail->next = msg;
	else
		q_head = msg;
	q_tail = msg;
}

/* Takes in whatever the server has sent, without waiting. */
static void receive(void)
{
	static union {
		char bytes[S8_MAX_MSG];
		uint32_t align;
	} buf;

	while (sock >= 0 && !server_gone) {
		int n = recv(sock, buf.bytes, sizeof(buf.bytes), MSG_DONTWAIT);

		if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
			return;
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0) {
			server_gone = 1;
			return;
		}
		if (n >= (int)sizeof(S8Header) &&
		    ((S8Header *)buf.bytes)->size == n)
			enqueue(buf.bytes, n);
	}
}

/* Takes the first waiting message of one type out of the line. */
static Msg *take(int type)
{
	Msg *prev = 0, *msg;

	for (msg = q_head; msg; prev = msg, msg = msg->next) {
		if (msg->m.hdr.type != type)
			continue;
		if (prev)
			prev->next = msg->next;
		else
			q_head = msg->next;
		if (q_tail == msg)
			q_tail = prev;
		return msg;
	}
	return 0;
}

/* Waits for a message of one type, leaving the others for later. The
 * caller frees it. 0 if the server is gone. */
static Msg *wait_for(int type)
{
	for (;;) {
		struct pollfd pfd = { sock, POLLIN, 0 };
		Msg *msg = take(type);

		if (msg)
			return msg;
		if (sock < 0 || server_gone)
			return 0;
		poll(&pfd, 1, -1);
		receive();
	}
}

/* ---- starting ---- */

int s8_init(const char *name, const char *icon, int flags)
{
	struct sockaddr_un addr = { .sun_family = AF_UNIX };
	const char *path = getenv(S8_SOCKET_ENV);
	S8Hello hello = { { S8_C_HELLO, sizeof(hello) } };
	Msg *msg;

	snprintf(addr.sun_path, sizeof(addr.sun_path), "%s",
		 path ? path : S8_SOCKET_DEFAULT);
	sock = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
	if (sock < 0 ||
	    connect(sock, (struct sockaddr *)&addr, sizeof(addr))) {
		if (sock >= 0)
			close(sock);
		sock = -1;
		return -1;
	}
	hello.version = S8_PROTO_VERSION;
	hello.flags = flags;
	hello.pid = getpid();
	snprintf(hello.name, sizeof(hello.name), "%s", name);
	snprintf(hello.icon, sizeof(hello.icon), "%s", icon ? icon : "app");
	post(&hello, -1);
	msg = wait_for(S8_S_WELCOME);
	if (!msg || msg->size < (int)sizeof(welcome)) {
		free(msg);
		close(sock);
		sock = -1;
		return -1;
	}
	memcpy(&welcome, msg->m.bytes, sizeof(welcome));
	theme = welcome.theme;
	classic_cfg = welcome.classic;
	classic_running = welcome.classic_running;
	sound_cfg = welcome.sound;
	free(msg);
	return 0;
}

const S8Theme *s8_theme(void)
{
	return &theme;
}

const S8ClassicCfg *s8_classic(void)
{
	return &classic_cfg;
}

int s8_classic_running(void)
{
	return classic_running;
}

const S8SoundCfg *s8_sound(void)
{
	return &sound_cfg;
}

int s8_screen_w(void)
{
	return welcome.screen_w;
}

int s8_screen_h(void)
{
	return welcome.screen_h;
}

int s8_screen_depth(void)
{
	return welcome.depth;
}

const char *s8_root(void)
{
	const char *root = getenv("S8_ROOT");

	return root && *root ? root : "/";
}

void s8_quit(void)
{
	quit = 1;
}

int s8_quitting(void)
{
	return quit;
}

void s8_on_event(int (*handler)(S8Event *ev))
{
	app_handler = handler;
}

void s8_on_idle(void (*fn)(void), int interval_ms)
{
	idle_fn = interval_ms > 0 ? fn : 0;
	idle_ms = interval_ms;
	idle_next = now_ms() + interval_ms;
}

void s8_watch(int fd, void (*fn)(int fd))
{
	s8_unwatch(fd);
	if (nwatches < MAX_WATCHES) {
		watches[nwatches].fd = fd;
		watches[nwatches].fn = fn;
		nwatches++;
	}
}

void s8_unwatch(int fd)
{
	int i;

	for (i = 0; i < nwatches; i++) {
		if (watches[i].fd == fd) {
			watches[i] = watches[--nwatches];
			return;
		}
	}
}

void s8_busy(int more)
{
	busy += more;
	if (busy > 0 || !holding)
		return;
	/* The question that was waiting for this gets its answer. */
	holding = 0;
	s8_update();
	held_ping.hdr.type = S8_C_PONG;
	post(&held_ping, -1);
}

void s8_forked(void)
{
	/* The line is the parent's. Were this process to keep its end of
	 * it open, the window server would not see the parent go. */
	if (sock >= 0)
		close(sock);
	sock = -1;
}

/* ---- windows ---- */

S8Window *s8_windows(void)
{
	return windows;
}

static S8Window *window_by_id(uint32_t id)
{
	S8Window *w;

	for (w = windows; w; w = w->next)
		if (w->id == id)
			return w;
	return 0;
}

/* Gives w a surface of this size, in memory that can be shared, and
 * leaves its file in w->fd for the server. */
static int new_surface(S8Window *w, int width, int height)
{
	size_t len = (size_t)width * height;
	void *map;
	int fd;

	fd = memfd_create("s8-window", MFD_CLOEXEC);
	if (fd < 0) {
		/* An old kernel: a file that is deleted at once does. */
		char path[] = "/tmp/.s8-window-XXXXXX";

		fd = mkstemp(path);
		if (fd >= 0)
			unlink(path);
	}
	if (fd < 0 || ftruncate(fd, len)) {
		if (fd >= 0)
			close(fd);
		return -1;
	}
	map = mmap(0, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (map == MAP_FAILED) {
		close(fd);
		return -1;
	}
	if (w->surface.pixels)
		munmap(w->surface.pixels, w->map_len);
	if (w->fd >= 0)
		close(w->fd);
	s8_surface_init(&w->surface, map, width, height, width);
	w->map_len = len;
	w->fd = fd;
	w->w = width;
	w->h = height;
	return 0;
}

S8Window *s8_window_new(int kind, int flags, int x, int y, int width,
			int height, const char *title)
{
	S8WindowNew m = { { S8_C_WINDOW_NEW, sizeof(m) } };
	S8Window *w = calloc(1, sizeof(*w));

	if (!w)
		return 0;
	if (width < 1)
		width = 1;
	if (height < 1)
		height = 1;
	w->fd = -1;
	if (new_surface(w, width, height)) {
		free(w);
		return 0;
	}
	w->id = next_id++;
	w->kind = kind;
	w->flags = flags;
	w->x = x;
	w->y = y;
	/* A new window comes to the front when it is shown: drawn that way
	 * from the start, it need not be drawn again when the news comes. */
	w->active = kind != S8_WIN_DESKTOP && kind != S8_WIN_BARE;
	w->dirty[0] = s8_rect(0, 0, width, height);
	w->ndirty = 1;
	w->next = windows;
	windows = w;

	m.id = w->id;
	m.kind = kind;
	/* It is shown once there is something in it: s8_window_show. */
	m.flags = flags | S8_WF_HIDDEN;
	m.x = x;
	m.y = y;
	m.w = width;
	m.h = height;
	snprintf(m.title, sizeof(m.title), "%s", title ? title : "");
	post(&m, w->fd);
	close(w->fd);
	w->fd = -1;
	return w;
}

void s8_window_free(S8Window *w)
{
	S8WindowRef m = { { S8_C_WINDOW_FREE, sizeof(m) }, w->id };
	S8Window **link;

	post(&m, -1);
	while (w->controls)
		s8_control_free(w->controls);
	for (link = &windows; *link; link = &(*link)->next) {
		if (*link == w) {
			*link = w->next;
			break;
		}
	}
	if (w->surface.pixels)
		munmap(w->surface.pixels, w->map_len);
	if (w->fd >= 0)
		close(w->fd);
	free(w);
}

static void update_window(S8Window *w)
{
	S8Rect todo[S8_DIRTY_RECTS];
	int n = w->ndirty, i;

	memcpy(todo, w->dirty, sizeof(todo));
	w->ndirty = 0;
	for (i = 0; i < n; i++) {
		S8Rect r = s8_rect_intersect(todo[i],
					     s8_rect(0, 0, w->w, w->h));

		todo[i] = r;
		if (s8_rect_empty(r))
			continue;
		s8_clip(&w->surface, r);
		if (w->draw)
			w->draw(w, &w->surface, r);
		else
			s8_fill(&w->surface, r, theme.window);
		s8_controls_draw(w, &w->surface, r);
		s8_unclip(&w->surface);
	}
	if (w->fd >= 0) {
		/* A surface of a new size, now with something in it. */
		S8WindowPlace m = { { S8_C_WINDOW_PLACE, sizeof(m) } };

		m.id = w->id;
		m.x = S8_POS_AUTO;
		m.w = w->w;
		m.h = w->h;
		m.has_file = 1;
		post(&m, w->fd);
		close(w->fd);
		w->fd = -1;
		return;
	}
	{
		struct {
			S8WindowDamage m;
			S8DamageRect more[S8_DIRTY_RECTS - 1];
		} d;
		int k = 0;

		memset(&d, 0, sizeof(d));
		d.m.hdr.type = S8_C_WINDOW_DAMAGE;
		d.m.id = w->id;
		for (i = 0; i < n; i++) {
			if (s8_rect_empty(todo[i]))
				continue;
			if (!k) {
				d.m.x = todo[i].x;
				d.m.y = todo[i].y;
				d.m.w = todo[i].w;
				d.m.h = todo[i].h;
			} else {
				d.more[k - 1].x = todo[i].x;
				d.more[k - 1].y = todo[i].y;
				d.more[k - 1].w = todo[i].w;
				d.more[k - 1].h = todo[i].h;
			}
			k++;
		}
		if (!k)
			return;
		d.m.hdr.size = sizeof(S8WindowDamage) +
			       (k - 1) * sizeof(S8DamageRect);
		post(&d, -1);
	}
}

void s8_update(void)
{
	S8Window *w;

	for (w = windows; w; w = w->next)
		if (w->ndirty || w->fd >= 0)
			update_window(w);
}

void s8_invalidate(S8Window *w, S8Rect r)
{
	int i;

	r = s8_rect_intersect(r, s8_rect(0, 0, w->w, w->h));
	if (s8_rect_empty(r))
		return;
	/*
	 * Joined to one that is waiting if the two together cover little
	 * more than they do apart, and to whatever that then lies against.
	 * Otherwise kept apart: a caret in one corner and a scroll bar down
	 * the far edge should not have all that is between them drawn.
	 */
	for (i = 0; i < w->ndirty; i++) {
		S8Rect both = s8_rect_union(w->dirty[i], r);

		if ((long)both.w * both.h >
		    (long)w->dirty[i].w * w->dirty[i].h + (long)r.w * r.h + 256)
			continue;
		w->dirty[i] = w->dirty[--w->ndirty];
		r = both;
		i = -1;
	}
	if (w->ndirty == S8_DIRTY_RECTS) {
		/* No room to keep it apart: all of them in one. */
		for (i = 0; i < w->ndirty; i++)
			r = s8_rect_union(r, w->dirty[i]);
		w->ndirty = 0;
	}
	w->dirty[w->ndirty++] = r;
}

void s8_invalidate_all(S8Window *w)
{
	w->dirty[0] = s8_rect(0, 0, w->w, w->h);
	w->ndirty = 1;
}

void s8_window_show(S8Window *w, int show)
{
	S8WindowShow m = { { S8_C_WINDOW_SHOW, sizeof(m) }, w->id, show };

	if (show)
		update_window(w);	/* never seen empty */
	w->shown = show;
	post(&m, -1);
}

void s8_window_front(S8Window *w)
{
	S8WindowRef m = { { S8_C_WINDOW_FRONT, sizeof(m) }, w->id };

	post(&m, -1);
}

void s8_window_title(S8Window *w, const char *title)
{
	S8WindowTitle m = { { S8_C_WINDOW_TITLE, sizeof(m) }, w->id };

	snprintf(m.title, sizeof(m.title), "%s", title);
	post(&m, -1);
}

void s8_window_move(S8Window *w, int x, int y)
{
	S8WindowPlace m = { { S8_C_WINDOW_PLACE, sizeof(m) } };

	m.id = w->id;
	m.x = x;
	m.y = y;
	m.w = w->w;
	m.h = w->h;
	w->x = x;
	w->y = y;
	post(&m, -1);
}

void s8_window_resize(S8Window *w, int width, int height)
{
	if (width < 1)
		width = 1;
	if (height < 1)
		height = 1;
	if (width == w->w && height == w->h)
		return;
	/* The server hears of it when the new surface has been drawn. */
	if (!new_surface(w, width, height))
		s8_invalidate_all(w);
}

void s8_window_limits(S8Window *w, int min_w, int min_h, int max_w,
		      int max_h)
{
	S8WindowLimits m = { { S8_C_WINDOW_LIMITS, sizeof(m) }, w->id,
			     min_w, min_h, max_w, max_h };

	post(&m, -1);
}

/* ---- events ---- */

/* Turns a message from the server into an event. Returns 0 if it was
 * dealt with here and there is nothing to pass on. */
static int translate(const Msg *msg, S8Event *ev)
{
	memset(ev, 0, sizeof(*ev));
	switch (msg->m.hdr.type) {
	case S8_S_MOUSE: {
		S8Mouse m;

		memcpy(&m, msg->m.bytes, sizeof(m));
		ev->window = window_by_id(m.id);
		if (!ev->window)
			return 0;
		ev->type = m.what == S8_DOWN ? S8_EV_MOUSE_DOWN :
			   m.what == S8_UP ? S8_EV_MOUSE_UP : S8_EV_MOUSE_MOVE;
		ev->x = m.x;
		ev->y = m.y;
		ev->gx = m.gx;
		ev->gy = m.gy;
		ev->mods = m.mods;
		ev->clicks = m.clicks;
		ev->down = m.down;
		return 1;
	}
	case S8_S_KEY: {
		S8Key m;

		memcpy(&m, msg->m.bytes, sizeof(m));
		ev->window = window_by_id(m.id);
		ev->type = S8_EV_KEY;
		ev->mods = m.mods;
		ev->key = m.key;
		ev->ch = m.ch;
		ev->repeat = m.repeat;
		return ev->window != 0;
	}
	case S8_S_WINDOW: {
		S8WindowEvent m;
		S8Window *w;

		memcpy(&m, msg->m.bytes, sizeof(m));
		w = ev->window = window_by_id(m.id);
		if (!w)
			return 0;
		switch (m.what) {
		case S8_WE_CLOSE:
			ev->type = S8_EV_CLOSE;
			break;
		case S8_WE_MOVED:
			w->x = m.x;
			w->y = m.y;
			ev->type = S8_EV_MOVED;
			break;
		case S8_WE_SIZED:
			w->x = m.x;
			w->y = m.y;
			if (m.w == w->w && m.h == w->h)
				return 0;
			if (new_surface(w, m.w, m.h))
				return 0;
			s8_invalidate_all(w);
			ev->type = S8_EV_SIZED;
			break;
		case S8_WE_ACTIVE:
		case S8_WE_IDLE:
			w->active = m.what == S8_WE_ACTIVE;
			ev->type = w->active ? S8_EV_ACTIVE : S8_EV_IDLE;
			break;
		default:
			return 0;
		}
		return 1;
	}
	case S8_S_MENU: {
		S8MenuPick m;

		memcpy(&m, msg->m.bytes, sizeof(m));
		if (m.menu == S8_MENU_POPUP)
			return 0;	/* nobody is waiting for it any more */
		ev->type = S8_EV_MENU;
		ev->menu = m.menu;
		ev->item = m.item;
		return 1;
	}
	case S8_S_APP: {
		S8AppEvent m;

		memcpy(&m, msg->m.bytes, sizeof(m));
		ev->type = S8_EV_APP;
		ev->what = m.what;
		m.text[sizeof(m.text) - 1] = 0;
		strcpy(ev->text, m.text);
		return 1;
	}
	case S8_S_LOOK: {
		S8Look m;
		S8Window *w;

		memcpy(&m, msg->m.bytes, sizeof(m));
		theme = m.theme;
		for (w = windows; w; w = w->next)
			s8_invalidate_all(w);
		ev->type = S8_EV_LOOK;
		return 1;
	}
	case S8_S_CLASSIC: {
		S8ClassicState m;

		memcpy(&m, msg->m.bytes, sizeof(m));
		classic_cfg = m.cfg;
		classic_running = m.running;
		ev->type = S8_EV_CLASSIC;
		return 1;
	}
	case S8_S_SOUND: {
		S8SoundState m;

		memcpy(&m, msg->m.bytes, sizeof(m));
		sound_cfg = m.cfg;
		ev->type = S8_EV_SOUND;
		return 1;
	}
	case S8_S_DRAG: {
		S8DragEvent m;

		memcpy(&m, msg->m.bytes, sizeof(m));
		ev->type = m.what == S8_DRAG_DROP ? S8_EV_DROP
						  : S8_EV_DRAG_OVER;
		ev->window = m.id ? window_by_id(m.id) : 0;
		ev->x = m.x;
		ev->y = m.y;
		ev->gx = m.gx;
		ev->gy = m.gy;
		ev->mods = m.mods;
		return 1;
	}
	case S8_S_PING: {
		S8Ping m;

		/* Answered only now, in its turn: so the answer means that
		 * everything sent before it has been acted on and drawn. And
		 * not while something is still going on: see s8_busy. */
		memcpy(&m, msg->m.bytes, sizeof(m));
		if (busy > 0) {
			held_ping = m;
			holding = 1;
			return 0;
		}
		s8_update();
		m.hdr.type = S8_C_PONG;
		post(&m, -1);
		return 0;
	}
	}
	return 0;
}

/* Whether msg only says where the pointer is, and the one after it says
 * the same thing more recently. */
static int stale(const Msg *msg)
{
	const Msg *next = msg->next;
	S8Mouse a, b;
	S8DragEvent c, d;

	if (!next || next->m.hdr.type != msg->m.hdr.type)
		return 0;
	if (msg->m.hdr.type == S8_S_MOUSE) {
		memcpy(&a, msg->m.bytes, sizeof(a));
		memcpy(&b, next->m.bytes, sizeof(b));
		return a.what == S8_MOVE && b.what == S8_MOVE && a.id == b.id;
	}
	if (msg->m.hdr.type == S8_S_DRAG) {
		memcpy(&c, msg->m.bytes, sizeof(c));
		memcpy(&d, next->m.bytes, sizeof(d));
		return c.what == S8_DRAG_OVER && d.what == S8_DRAG_OVER;
	}
	return 0;
}

static int any_caret(void)
{
	S8Window *w;

	for (w = windows; w; w = w->next)
		if (w->active && w->focus)
			return 1;
	return 0;
}

static int sooner(int a, int b)
{
	if (a < 0)
		return b;
	if (b < 0)
		return a;
	return a < b ? a : b;
}

static int until(uint32_t when, uint32_t now)
{
	int wait = (int32_t)(when - now);

	return wait > 0 ? wait : 0;
}

int s8_next_event(S8Event *ev, int timeout_ms)
{
	uint32_t start = timeout_ms > 0 ? now_ms() : 0;
	int zero_polled = 0;

	for (;;) {
		struct pollfd fds[MAX_WATCHES + 1];
		uint32_t now;
		int wait, n = 0, i, blink;

		while (q_head) {
			Msg *msg = q_head;
			int keep = !stale(msg) && translate(msg, ev);

			q_head = msg->next;
			if (!q_head)
				q_tail = 0;
			free(msg);
			if (keep)
				return 1;
		}
		if (server_gone) {
			/* Without it there is nothing left to do but stop;
			 * and to say so every time, lest someone wait. */
			memset(ev, 0, sizeof(*ev));
			ev->type = S8_EV_APP;
			ev->what = S8_AE_QUIT;
			return 1;
		}
		s8_update();

		if (timeout_ms == 0) {
			if (zero_polled)
				return 0;
			zero_polled = 1;
			fds[n++] = (struct pollfd){ sock, POLLIN, 0 };
			for (i = 0; i < nwatches; i++)
				fds[n++] = (struct pollfd){
					watches[i].fd, POLLIN, 0
				};
			if (poll(fds, n, 0) < 0 && errno != EINTR)
				server_gone = 1;
			for (i = nwatches; i > 0; i--)
				if (i < n &&
				    (fds[i].revents & (POLLIN | POLLHUP)) &&
				    i - 1 < nwatches &&
				    watches[i - 1].fd == fds[i].fd)
					watches[i - 1].fn(fds[i].fd);
			if (fds[0].revents & (POLLIN | POLLHUP | POLLERR)) {
				receive();
				continue;
			}
			return 0;
		}

		now = now_ms();
		wait = timeout_ms < 0 ? -1 :
		       until(start + (uint32_t)timeout_ms, now);
		if (timeout_ms > 0 && wait == 0)
			return 0;
		if (idle_fn)
			wait = sooner(wait, until(idle_next, now));
		blink = any_caret();
		if (blink)
			wait = sooner(wait, until(blink_next, now));
		fds[n++] = (struct pollfd){ sock, POLLIN, 0 };
		for (i = 0; i < nwatches; i++)
			fds[n++] = (struct pollfd){ watches[i].fd, POLLIN, 0 };
		if (poll(fds, n, wait) < 0 && errno != EINTR)
			server_gone = 1;

		for (i = nwatches; i > 0; i--)
			if (i < n && (fds[i].revents & (POLLIN | POLLHUP)) &&
			    i - 1 < nwatches && watches[i - 1].fd == fds[i].fd)
				watches[i - 1].fn(fds[i].fd);
		now = now_ms();
		if (idle_fn && (int32_t)(now - idle_next) >= 0) {
			idle_next = now + idle_ms;
			idle_fn();
		}
		if (blink && (int32_t)(now - blink_next) >= 0) {
			blink_next = now + BLINK_MS;
			s8_controls_blink();
		}
		if (fds[0].revents & (POLLIN | POLLHUP | POLLERR))
			receive();
	}
}

void s8_dispatch(S8Event *ev)
{
	S8Window *w = ev->window;

	if (w && s8_controls_event(w, ev))
		return;
	if (w && w->event && w->event(w, ev))
		return;
	if (app_handler && app_handler(ev))
		return;
	if (ev->type == S8_EV_APP && ev->what == S8_AE_QUIT)
		s8_quit();
}

void s8_run(void)
{
	S8Event ev;

	while (!quit)
		if (s8_next_event(&ev, -1))
			s8_dispatch(&ev);
	s8_update();
}

int s8_track(S8Window *w, int *x, int *y, int timeout_ms)
{
	S8Event ev;

	for (;;) {
		if (!s8_next_event(&ev, timeout_ms))
			return 1;	/* nothing new: still held */
		if (ev.type == S8_EV_MOUSE_MOVE && ev.window == w) {
			*x = ev.x;
			*y = ev.y;
			return 1;
		}
		if (ev.type == S8_EV_MOUSE_UP) {
			if (ev.window == w) {
				*x = ev.x;
				*y = ev.y;
			}
			return 0;
		}
		s8_dispatch(&ev);
		if (quit)
			return 0;
	}
}

/* ---- menus ---- */

static int put16(char **p, char *end, int value)
{
	uint16_t v = value;

	if (end - *p < 2)
		return -1;
	memcpy(*p, &v, 2);
	*p += 2;
	return 0;
}

static int put_text(char **p, char *end, const char *text)
{
	int len = strlen(text ? text : "") + 1;

	if (end - *p < len)
		return -1;
	memcpy(*p, text ? text : "", len);
	*p += len;
	return 0;
}

static int put_items(char **p, char *end, const S8Item *items, int count)
{
	int i;

	for (i = 0; i < count; i++) {
		int flags = items[i].flags;

		if (!items[i].id && !(items[i].text && *items[i].text))
			flags |= S8_MI_SEPARATOR;
		if (put16(p, end, items[i].id) || put16(p, end, flags) ||
		    put16(p, end, items[i].shortcut) ||
		    put_text(p, end, items[i].text))
			return -1;
	}
	return 0;
}

void s8_menus(const S8Menu *menus, int count)
{
	static union {
		char bytes[S8_MAX_MSG];
		S8Menus m;
	} buf;
	char *p = buf.bytes + sizeof(S8Menus);
	char *end = buf.bytes + sizeof(buf.bytes);
	int i;

	for (i = 0; i < count; i++) {
		if (put16(&p, end, menus[i].id) ||
		    put16(&p, end, menus[i].count) ||
		    put_text(&p, end, menus[i].title) ||
		    put_items(&p, end, menus[i].items, menus[i].count))
			return;		/* more menu than a message holds */
	}
	buf.m.hdr.type = S8_C_MENUS;
	buf.m.hdr.size = p - buf.bytes;
	buf.m.count = count;
	post(&buf, -1);
}

int s8_popup(S8Window *w, int gx, int gy, const S8Item *items, int count)
{
	static union {
		char bytes[S8_MAX_MSG];
		S8Popup m;
	} buf;
	char *p = buf.bytes + sizeof(S8Popup);
	S8MenuPick pick;
	Msg *msg;

	if (put_items(&p, buf.bytes + sizeof(buf.bytes), items, count))
		return 0;
	buf.m.hdr.type = S8_C_POPUP;
	buf.m.hdr.size = p - buf.bytes;
	buf.m.id = w->id;
	buf.m.x = gx;
	buf.m.y = gy;
	buf.m.count = count;
	s8_update();
	post(&buf, -1);
	/* The server answers every pop-up, chosen from or not. Until it
	 * does we are waiting for the user, which is as caught up as a
	 * program gets: say so if asked. */
	for (;;) {
		struct pollfd pfd = { sock, POLLIN, 0 };

		while ((msg = take(S8_S_PING))) {
			msg->m.hdr.type = S8_C_PONG;
			post(msg->m.bytes, -1);
			free(msg);
		}
		msg = take(S8_S_MENU);
		if (!msg) {
			if (sock < 0 || server_gone)
				return 0;
			poll(&pfd, 1, -1);
			receive();
			continue;
		}
		memcpy(&pick, msg->m.bytes, sizeof(pick));
		free(msg);
		if (pick.menu == S8_MENU_POPUP)
			return pick.item;
	}
}

/* ---- other requests ---- */

void s8_cursor(int cursor)
{
	S8CursorSet m = { { S8_C_CURSOR, sizeof(m) }, cursor };

	if (cursor == cursor_now)
		return;
	cursor_now = cursor;
	post(&m, -1);
}

void s8_beep(void)
{
	post_simple(S8_C_BEEP);
}

void s8_drag(S8Window *w, const S8Rect *rects, int count)
{
	S8Drag m = { { S8_C_DRAG, sizeof(m) }, w->id };
	int i;

	if (count > S8_DRAG_RECTS)
		count = S8_DRAG_RECTS;
	m.count = count;
	for (i = 0; i < count; i++) {
		m.rects[i].dx = rects[i].x;
		m.rects[i].dy = rects[i].y;
		m.rects[i].w = rects[i].w;
		m.rects[i].h = rects[i].h;
	}
	post(&m, -1);
}

void s8_zoom(S8Rect from, S8Rect to)
{
	S8Zoom m = { { S8_C_ZOOM, sizeof(m) }, from.x, from.y, from.w, from.h,
		     to.x, to.y, to.w, to.h };

	post(&m, -1);
}

void s8_launch(const char *path, const char *arg)
{
	S8Launch m = { { S8_C_LAUNCH, sizeof(m) } };

	snprintf(m.path, sizeof(m.path), "%s", path);
	snprintf(m.arg, sizeof(m.arg), "%s", arg ? arg : "");
	post(&m, -1);
}

void s8_send(const char *app, int what, const char *text)
{
	S8AppEvent m = { { S8_C_SEND, sizeof(m) }, what };

	snprintf(m.app, sizeof(m.app), "%s", app ? app : "");
	snprintf(m.text, sizeof(m.text), "%s", text ? text : "");
	post(&m, -1);
}

void s8_look(int look, int accent, int pattern)
{
	S8LookSet m = { { S8_C_LOOK, sizeof(m) }, look, accent, pattern, 0 };

	post(&m, -1);
}

void s8_classic_set(const S8ClassicCfg *cfg, int action)
{
	S8ClassicSet m = { { S8_C_CLASSIC_SET, sizeof(m) } };

	m.cfg = cfg ? *cfg : classic_cfg;
	m.action = action;
	post(&m, -1);
}

void s8_sound_set(const S8SoundCfg *cfg, int action)
{
	S8SoundSet m = { { S8_C_SOUND_SET, sizeof(m) } };

	m.cfg = cfg ? *cfg : sound_cfg;
	m.action = action;
	post(&m, -1);
}

int s8_sound_list(S8SoundList *list)
{
	Msg *msg;

	memset(list, 0, sizeof(*list));
	post_simple(S8_C_SOUND_LIST);
	msg = wait_for(S8_S_SOUND_LIST);
	if (!msg)
		return 0;
	memcpy(list, msg->m.bytes,
	       msg->size < (int)sizeof(*list) ? msg->size : (int)sizeof(*list));
	free(msg);
	return list->count;
}

void s8_sound_play(const char *name)
{
	S8SoundPlay m = { { S8_C_SOUND_PLAY, sizeof(m) } };

	snprintf(m.name, sizeof(m.name), "%s", name ? name : "");
	post(&m, -1);
}

/* The sound engine's PCM pipe (server/sound.c), if it has one: -2 before
 * it has been looked for, -1 if there is none. */
static int pcm_pipe = -2;

void s8_sound_pcm(const uint8_t *samples, int count)
{
	const size_t hdr_sz = offsetof(S8SoundPcm, samples);
	S8SoundPcm m;
	int off = 0;

	if (!samples || count <= 0)
		return;
	if (pcm_pipe == -2) {
		const char *path = getenv(S8_SOCKET_ENV);
		char name[128];

		snprintf(name, sizeof(name), "%s.pcm",
			 path ? path : S8_SOCKET_DEFAULT);
		pcm_pipe = open(name, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
		if (pcm_pipe >= 0)
			signal(SIGPIPE, SIG_IGN);
		else
			pcm_pipe = -1;
	}
	while (pcm_pipe >= 0 && off < count) {
		/* Up to PIPE_BUF goes in whole or not at all. A pipe that
		 * is full means nothing is playing it: let the sound go. */
		int chunk = count - off > 2048 ? 2048 : count - off;
		ssize_t n = write(pcm_pipe, samples + off, (size_t)chunk);

		if (n < 0 && errno == EINTR)
			continue;
		if (n < 0 && errno != EAGAIN) {
			close(pcm_pipe);
			pcm_pipe = -1;
			break;
		}
		off += chunk;
	}
	while (off < count) {
		int chunk = count - off;

		if (chunk > S8_SOUND_PCM_MAX)
			chunk = S8_SOUND_PCM_MAX;
		m.hdr.type = S8_C_SOUND_PCM;
		m.hdr.size = (uint16_t)(hdr_sz + (size_t)chunk);
		m.count = (uint16_t)chunk;
		m.pad = 0;
		memcpy(m.samples, samples + off, (size_t)chunk);
		post(&m, -1);
		off += chunk;
	}
}

void s8_shut_down(int how)
{
	S8ShutDown m = { { S8_C_SHUT_DOWN, sizeof(m) }, how };

	post(&m, -1);
}

int s8_apps(S8Apps *apps)
{
	Msg *msg;

	memset(apps, 0, sizeof(*apps));
	post_simple(S8_C_APPS);
	msg = wait_for(S8_S_APPS);
	if (!msg)
		return 0;
	memcpy(apps, msg->m.bytes,
	       msg->size < (int)sizeof(*apps) ? msg->size
					       : (int)sizeof(*apps));
	free(msg);
	return apps->count;
}

void s8_scrap_set(const char *text, int length)
{
	S8Scrap *m;

	if (length > S8_SCRAP_MAX)
		length = S8_SCRAP_MAX;
	m = calloc(1, sizeof(*m));
	if (!m)
		return;
	m->hdr.type = S8_C_SCRAP_SET;
	m->hdr.size = offsetof(S8Scrap, text) + length;
	m->length = length;
	memcpy(m->text, text, length);
	post(m, -1);
	free(m);
}

char *s8_scrap_get(int *length)
{
	S8Scrap head;
	Msg *msg;
	char *text;

	post_simple(S8_C_SCRAP_GET);
	msg = wait_for(S8_S_SCRAP);
	if (!msg)
		return 0;
	memcpy(&head, msg->m.bytes, offsetof(S8Scrap, text));
	if (!head.length ||
	    head.length > msg->size - (int)offsetof(S8Scrap, text)) {
		free(msg);
		return 0;
	}
	text = malloc(head.length + 1);
	if (text) {
		memcpy(text, msg->m.bytes + offsetof(S8Scrap, text),
		       head.length);
		text[head.length] = 0;
		if (length)
			*length = head.length;
	}
	free(msg);
	return text;
}
