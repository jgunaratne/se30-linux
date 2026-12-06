/* SPDX-License-Identifier: GPL-2.0 */
/*
 * The mouse and the keyboard.
 *
 * Linux hands over what the ADB mouse and keyboard do as "events" on
 * /dev/input/event*: the mouse as distances moved, keys by number. This
 * file turns those into a pointer position and characters, and passes them
 * to the window manager. The tests feed the same functions by hand.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <linux/input-event-codes.h>

#include "server.h"

#define MAX_DEVICES 8

/* One event as the kernel writes it. The two times are a long each: four
 * bytes on a 68k Mac, which is what makes the whole thing 16 there. */
struct event {
	unsigned long sec, usec;
	uint16_t type, code;
	int32_t value;
};

int mouse_x, mouse_y, mouse_down;
int key_mods;

static int devices[MAX_DEVICES];
static int ndevices;
static int moved_x, moved_y;		/* since the last report */
static int held;			/* modifier keys down, S8_MOD_* */
static int caps;
static int right_button;		/* the click counts as Control-click */

static const char plain[128] = {
	[KEY_1] = '1', [KEY_2] = '2', [KEY_3] = '3', [KEY_4] = '4',
	[KEY_5] = '5', [KEY_6] = '6', [KEY_7] = '7', [KEY_8] = '8',
	[KEY_9] = '9', [KEY_0] = '0', [KEY_MINUS] = '-', [KEY_EQUAL] = '=',
	[KEY_Q] = 'q', [KEY_W] = 'w', [KEY_E] = 'e', [KEY_R] = 'r',
	[KEY_T] = 't', [KEY_Y] = 'y', [KEY_U] = 'u', [KEY_I] = 'i',
	[KEY_O] = 'o', [KEY_P] = 'p', [KEY_LEFTBRACE] = '[',
	[KEY_RIGHTBRACE] = ']', [KEY_A] = 'a', [KEY_S] = 's', [KEY_D] = 'd',
	[KEY_F] = 'f', [KEY_G] = 'g', [KEY_H] = 'h', [KEY_J] = 'j',
	[KEY_K] = 'k', [KEY_L] = 'l', [KEY_SEMICOLON] = ';',
	[KEY_APOSTROPHE] = '\'', [KEY_GRAVE] = '`', [KEY_BACKSLASH] = '\\',
	[KEY_Z] = 'z', [KEY_X] = 'x', [KEY_C] = 'c', [KEY_V] = 'v',
	[KEY_B] = 'b', [KEY_N] = 'n', [KEY_M] = 'm', [KEY_COMMA] = ',',
	[KEY_DOT] = '.', [KEY_SLASH] = '/', [KEY_SPACE] = ' ',
	[KEY_KP0] = '0', [KEY_KP1] = '1', [KEY_KP2] = '2', [KEY_KP3] = '3',
	[KEY_KP4] = '4', [KEY_KP5] = '5', [KEY_KP6] = '6', [KEY_KP7] = '7',
	[KEY_KP8] = '8', [KEY_KP9] = '9', [KEY_KPDOT] = '.',
	[KEY_KPPLUS] = '+', [KEY_KPMINUS] = '-', [KEY_KPASTERISK] = '*',
	[KEY_KPSLASH] = '/', [KEY_KPEQUAL] = '=',
};

static const char shifted[128] = {
	[KEY_1] = '!', [KEY_2] = '@', [KEY_3] = '#', [KEY_4] = '$',
	[KEY_5] = '%', [KEY_6] = '^', [KEY_7] = '&', [KEY_8] = '*',
	[KEY_9] = '(', [KEY_0] = ')', [KEY_MINUS] = '_', [KEY_EQUAL] = '+',
	[KEY_LEFTBRACE] = '{', [KEY_RIGHTBRACE] = '}', [KEY_SEMICOLON] = ':',
	[KEY_APOSTROPHE] = '"', [KEY_GRAVE] = '~', [KEY_BACKSLASH] = '|',
	[KEY_COMMA] = '<', [KEY_DOT] = '>', [KEY_SLASH] = '?',
};

static const struct {
	uint16_t code;
	uint16_t key;
	uint8_t ch;
} specials[] = {
	{ KEY_ENTER, S8_KEY_RETURN, '\r' },
	{ KEY_KPENTER, S8_KEY_ENTER, '\r' },
	{ KEY_TAB, S8_KEY_TAB, '\t' },
	{ KEY_ESC, S8_KEY_ESCAPE, 27 },
	{ KEY_BACKSPACE, S8_KEY_BACKSPACE, 8 },
	{ KEY_DELETE, S8_KEY_DELETE, 127 },
	{ KEY_LEFT, S8_KEY_LEFT, 0 },
	{ KEY_RIGHT, S8_KEY_RIGHT, 0 },
	{ KEY_UP, S8_KEY_UP, 0 },
	{ KEY_DOWN, S8_KEY_DOWN, 0 },
	{ KEY_HOME, S8_KEY_HOME, 0 },
	{ KEY_END, S8_KEY_END, 0 },
	{ KEY_PAGEUP, S8_KEY_PAGE_UP, 0 },
	{ KEY_PAGEDOWN, S8_KEY_PAGE_DOWN, 0 },
	{ KEY_F1, S8_KEY_F1, 0 }, { KEY_F2, S8_KEY_F1 + 1, 0 },
	{ KEY_F3, S8_KEY_F1 + 2, 0 }, { KEY_F4, S8_KEY_F1 + 3, 0 },
	{ KEY_F5, S8_KEY_F1 + 4, 0 }, { KEY_F6, S8_KEY_F1 + 5, 0 },
	{ KEY_F7, S8_KEY_F1 + 6, 0 }, { KEY_F8, S8_KEY_F1 + 7, 0 },
	{ KEY_F9, S8_KEY_F1 + 8, 0 }, { KEY_F10, S8_KEY_F1 + 9, 0 },
	{ KEY_F11, S8_KEY_F1 + 10, 0 }, { KEY_F12, S8_KEY_F1 + 11, 0 },
};

void input_open(void)
{
	char path[32];
	int i;

	for (i = 0; i < 16 && ndevices < MAX_DEVICES; i++) {
		int fd;

		snprintf(path, sizeof(path), "/dev/input/event%d", i);
		fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
		if (fd >= 0)
			devices[ndevices++] = fd;
	}
	if (!ndevices)
		LOG("input: no /dev/input/event*: is CONFIG_INPUT_EVDEV on?");
	else
		LOG("input: %d device%s", ndevices, ndevices == 1 ? "" : "s");
}

void input_close(void)
{
	while (ndevices)
		close(devices[--ndevices]);
}

int input_fds(int *fds, int max)
{
	int i;

	for (i = 0; i < ndevices && i < max; i++)
		fds[i] = devices[i];
	return i;
}

static void clamp_pointer(void)
{
	if (mouse_x < 0)
		mouse_x = 0;
	if (mouse_y < 0)
		mouse_y = 0;
	if (mouse_x > screen.w - 1)
		mouse_x = screen.w - 1;
	if (mouse_y > screen.h - 1)
		mouse_y = screen.h - 1;
}

void input_warp(int x, int y)
{
	mouse_x = x;
	mouse_y = y;
	clamp_pointer();
	screen_cursor_at(mouse_x, mouse_y);
	wm_mouse_moved();
}

/* A hand that moves fast means to go far: quick movements count for more. */
static int speed_up(int d)
{
	int size = d < 0 ? -d : d;

	return size > 12 ? d * 3 : size > 5 ? d * 2 : d;
}

void input_motion(int dx, int dy)
{
	if (dx || dy)
		input_warp(mouse_x + speed_up(dx), mouse_y + speed_up(dy));
}

void input_button(int down)
{
	down = down != 0;
	if (down == mouse_down)
		return;
	mouse_down = down;
	key_mods = held | (caps ? S8_MOD_CAPS : 0) |
		   (right_button ? S8_MOD_CTRL : 0);
	if (down)
		wm_mouse_down();
	else
		wm_mouse_up();
}

void input_key(int key, unsigned ch, int mods, int repeat)
{
	key_mods = mods | held;
	wm_key(key, ch, key_mods, repeat);
	key_mods = held | (caps ? S8_MOD_CAPS : 0);
}

void input_hold(int mods)
{
	held = mods;
	key_mods = held | (caps ? S8_MOD_CAPS : 0);
}

static int modifier_of(int code)
{
	switch (code) {
	case KEY_LEFTSHIFT:
	case KEY_RIGHTSHIFT:
		return S8_MOD_SHIFT;
	case KEY_LEFTCTRL:
	case KEY_RIGHTCTRL:
		return S8_MOD_CTRL;
	case KEY_LEFTALT:
	case KEY_RIGHTALT:
		return S8_MOD_OPTION;
	case KEY_LEFTMETA:
	case KEY_RIGHTMETA:
		return S8_MOD_CMD;
	}
	return 0;
}

/* value: 1 pressed, 0 released, 2 repeating while held. */
static void key_event(int code, int value)
{
	int mod = modifier_of(code);
	int mods, key = 0;
	unsigned ch = 0;
	unsigned i;

	if (mod) {
		if (value == 1)
			held |= mod;
		else if (value == 0)
			held &= ~mod;
		key_mods = held | (caps ? S8_MOD_CAPS : 0);
		return;
	}
	if (code == KEY_CAPSLOCK) {
		if (value == 1)
			caps = !caps;
		key_mods = held | (caps ? S8_MOD_CAPS : 0);
		return;
	}
	if (value == 0)
		return;
	mods = held | (caps ? S8_MOD_CAPS : 0);
	for (i = 0; i < sizeof(specials) / sizeof(specials[0]); i++) {
		if (specials[i].code == code) {
			key = specials[i].key;
			ch = specials[i].ch;
		}
	}
	if (!key && code < 128) {
		ch = (unsigned char)plain[code];
		if (ch >= 'a' && ch <= 'z') {
			if (!(mods & S8_MOD_SHIFT) != !(mods & S8_MOD_CAPS))
				ch -= 'a' - 'A';
		} else if ((mods & S8_MOD_SHIFT) && shifted[code]) {
			ch = (unsigned char)shifted[code];
		}
	}
	if (key || ch)
		input_key(key, ch, mods, value == 2);
}

void input_read(int fd)
{
	struct event events[32];
	int n, i;

	n = read(fd, events, sizeof(events));
	if (n <= 0)
		return;
	n /= sizeof(events[0]);
	for (i = 0; i < n; i++) {
		const struct event *e = &events[i];

		switch (e->type) {
		case EV_REL:
			if (e->code == REL_X)
				moved_x += e->value;
			else if (e->code == REL_Y)
				moved_y += e->value;
			break;
		case EV_KEY:
			if (e->code == BTN_LEFT || e->code == BTN_RIGHT ||
			    e->code == BTN_MIDDLE) {
				/* The movement so far happened first. */
				input_motion(moved_x, moved_y);
				moved_x = moved_y = 0;
				if (e->value)
					right_button = e->code != BTN_LEFT;
				input_button(e->value);
				if (!e->value)
					right_button = 0;
			} else {
				key_event(e->code, e->value);
			}
			break;
		case EV_SYN:
			input_motion(moved_x, moved_y);
			moved_x = moved_y = 0;
			break;
		}
	}
}
