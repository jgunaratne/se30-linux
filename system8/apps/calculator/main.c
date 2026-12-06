/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Calculator: four functions, as the one under the Apple menu always was.
 *
 * It works the way a pocket calculator does: each operation is done as
 * soon as the next one is asked for. The keys on the keyboard that look
 * like its buttons press them.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "s8/app.h"

#define KEY_W	30
#define KEY_H	24
#define GAP	6
#define LEFT	10
#define TOP	46
#define WIDTH	(2 * LEFT + 4 * KEY_W + 3 * GAP)
#define HEIGHT	(TOP + 5 * KEY_H + 4 * GAP + 10)
#define DIGITS	12

enum { M_FILE = 1, M_EDIT };
enum { F_CLOSE = 1, F_QUIT, E_COPY, E_PASTE };

static S8Item file_items[] = {
	{ F_CLOSE, "Close Window", 'W' },
	{ 0, "" },
	{ F_QUIT, "Quit", 'Q' },
};

static S8Item edit_items[] = {
	{ 1000, "Undo", 'Z', S8_MI_DISABLED },
	{ 0, "" },
	{ 1001, "Cut", 'X', S8_MI_DISABLED },
	{ E_COPY, "Copy", 'C' },
	{ E_PASTE, "Paste", 'V' },
};

static S8Menu menus[] = {
	{ M_FILE, "File", file_items, 3 },
	{ M_EDIT, "Edit", edit_items, 5 },
};

/* The buttons, row by row. A key of 0 takes up no room: the button before
 * it is twice as wide. */
static const struct {
	const char *label;
	char key;
} keys[5][4] = {
	{ { "C", 'c' }, { "+/-", 'n' }, { "%", '%' }, { "/", '/' } },
	{ { "7", '7' }, { "8", '8' }, { "9", '9' }, { "\xC3\x97", '*' } },
	{ { "4", '4' }, { "5", '5' }, { "6", '6' }, { "-", '-' } },
	{ { "1", '1' }, { "2", '2' }, { "3", '3' }, { "+", '+' } },
	{ { "0", '0' }, { 0, 0 }, { ".", '.' }, { "=", '=' } },
};

static S8Window *win;
static S8Control *buttons[5][4];
static char entry[DIGITS + 4] = "0";	/* what is being typed */
static int typing;			/* a number is being typed */
static double total;
static char pending;			/* the operation waiting for it */
static int broken;			/* divided by zero */

static void show(void)
{
	s8_invalidate(win, s8_rect(LEFT, 10, WIDTH - 2 * LEFT, 28));
}

/* Puts a number in the display, as short as says it. */
static void display(double value)
{
	char text[40];

	snprintf(text, sizeof(text), "%.10g", value);
	if (strlen(text) > DIGITS + 1)
		snprintf(text, sizeof(text), "%.5e", value);
	snprintf(entry, sizeof(entry), "%s", text);
	show();
}

static double apply(double a, char op, double b)
{
	switch (op) {
	case '+':
		return a + b;
	case '-':
		return a - b;
	case '*':
		return a * b;
	case '/':
		if (b == 0) {
			broken = 1;
			return 0;
		}
		return a / b;
	}
	return b;
}

static void press(char key)
{
	int len = strlen(entry);
	double value = atof(entry);

	if (broken && key != 'c')
		return;
	if ((key >= '0' && key <= '9') || key == '.') {
		if (!typing) {
			strcpy(entry, "0");
			len = 1;
			typing = 1;
		}
		if (key == '.') {
			if (!strchr(entry, '.') && len < DIGITS)
				strcat(entry, ".");
		} else if (!strcmp(entry, "0")) {
			entry[0] = key;
		} else if (len < DIGITS) {
			entry[len] = key;
			entry[len + 1] = 0;
		}
		show();
		return;
	}
	switch (key) {
	case 'c':
		total = 0;
		pending = 0;
		typing = 0;
		broken = 0;
		strcpy(entry, "0");
		show();
		return;
	case 'n':
		display(-value);
		return;
	case '%':
		display(value / 100);
		return;
	case 8:
		/* Take back the last digit typed. */
		if (typing && len > 1)
			entry[len - 1] = 0;
		else if (typing)
			strcpy(entry, "0");
		show();
		return;
	}
	/* An operation, or equals: do the one that was waiting. */
	if (pending && typing)
		total = apply(total, pending, value);
	else if (typing || !pending)
		total = value;
	pending = key == '=' ? 0 : key;
	typing = 0;
	if (broken) {
		strcpy(entry, "Error");
		show();
	} else {
		display(total);
	}
}

static void clicked(S8Control *c, int part)
{
	press(c->id);
}

static void draw(S8Window *w, S8Surface *s, S8Rect dirty)
{
	const S8Theme *t = s8_theme();
	const S8Font *font = s8_font_system();
	S8Rect well = s8_rect(LEFT, 10, WIDTH - 2 * LEFT, 28);

	s8_fill(s, dirty, t->face);
	s8_fill(s, s8_rect_inset(well, 2, 2), t->window);
	s8_draw_well(s, t, well, 0);
	s8_text(s, well.x + well.w - 8 - s8_text_width(font, entry, 0),
		well.y + 18, font, entry, t->window_text, 0);
}

/* Presses the button a key stands for, so that it shows. */
static int key_pressed(char key)
{
	int row, col;

	for (row = 0; row < 5; row++) {
		for (col = 0; col < 4; col++) {
			S8Control *c = buttons[row][col];

			if (!c || c->id != key)
				continue;
			s8_control_state(c, S8_PRESSED, 1);
			s8_update();
			usleep(70000);
			s8_control_state(c, S8_PRESSED, 0);
			press(key);
			return 1;
		}
	}
	return 0;
}

static int window_event(S8Window *w, S8Event *ev)
{
	unsigned ch = ev->ch;

	switch (ev->type) {
	case S8_EV_KEY:
		if (ev->mods & S8_MOD_CMD)
			return 0;
		if (ev->key == S8_KEY_RETURN || ev->key == S8_KEY_ENTER)
			ch = '=';
		else if (ev->key == S8_KEY_ESCAPE)
			ch = 'c';
		else if (ev->key == S8_KEY_BACKSPACE) {
			press(8);
			return 1;
		}
		if (ch == 'C')
			ch = 'c';
		if (ch == 'x' || ch == 'X')
			ch = '*';
		if (ch && ch < 0x7F)
			key_pressed(ch);
		return 1;
	case S8_EV_CLOSE:
		s8_quit();
		return 1;
	}
	return 0;
}

static int app_event(S8Event *ev)
{
	char *text;

	if (ev->type != S8_EV_MENU)
		return 0;
	switch (ev->item) {
	case F_CLOSE:
	case F_QUIT:
		s8_quit();
		break;
	case E_COPY:
		s8_scrap_set(entry, strlen(entry));
		break;
	case E_PASTE:
		text = s8_scrap_get(0);
		if (text) {
			typing = 1;
			display(atof(text));
			free(text);
		}
		break;
	}
	return 1;
}

int main(void)
{
	int row, col;

	if (s8_init("Calculator", "calculator", 0)) {
		fprintf(stderr, "Calculator: the window server is not "
			"running\n");
		return 1;
	}
	s8_on_event(app_event);
	s8_menus(menus, 2);
	win = s8_window_new(S8_WIN_DOCUMENT, S8_WF_CLOSE | S8_WF_COLLAPSE,
			    S8_POS_AUTO, S8_POS_AUTO, WIDTH, HEIGHT,
			    "Calculator");
	if (!win)
		return 1;
	win->draw = draw;
	win->event = window_event;
	for (row = 0; row < 5; row++) {
		for (col = 0; col < 4; col++) {
			int wide = col < 3 && !keys[row][col + 1].label;
			S8Rect r = s8_rect(LEFT + col * (KEY_W + GAP),
					   TOP + row * (KEY_H + GAP),
					   wide ? 2 * KEY_W + GAP : KEY_W,
					   KEY_H);

			if (!keys[row][col].label)
				continue;
			buttons[row][col] = s8_button(win, r,
						      keys[row][col].label,
						      clicked);
			buttons[row][col]->id = keys[row][col].key;
		}
	}
	s8_window_show(win, 1);
	s8_run();
	return 0;
}
