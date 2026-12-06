/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Appearance: the control panel that chooses how everything looks.
 *
 * Copland was to come with "themes": the same windows and menus drawn in
 * altogether different styles. This picks among the ones System 8 has
 * (the gray Platinum, the dark Hi-Tech, the loud Gizmo, and plain black
 * and white as on an SE/30), the accent color
 * for scroll boxes and progress bars, and the pattern of the desktop. The
 * window server keeps the choice and tells every program, at once.
 */
#include <stdio.h>
#include <string.h>

#include "s8/app.h"

#define WIDTH		316
#define HEIGHT		234
#define LEFT		16
#define ACCENT_Y	128
#define ACCENT_W	24
#define ACCENT_H	18
#define PATTERN_Y	180
#define PATTERN_W	40
#define PATTERN_H	30
#define GAP		8

enum { M_FILE = 1, M_EDIT };
enum { F_CLOSE = 1, F_QUIT };

static S8Window *win;
static S8Control *looks[S8_LOOK_COUNT];

static S8Item file_items[] = {
	{ F_CLOSE, "Close Window", 'W' },
	{ 0, "" },
	{ F_QUIT, "Quit", 'Q' },
};

static S8Item edit_items[] = {
	{ 1, "Undo", 'Z', S8_MI_DISABLED },
	{ 0, "" },
	{ 2, "Cut", 'X', S8_MI_DISABLED },
	{ 3, "Copy", 'C', S8_MI_DISABLED },
	{ 4, "Paste", 'V', S8_MI_DISABLED },
	{ 5, "Clear", 0, S8_MI_DISABLED },
};

static S8Menu menus[] = {
	{ M_FILE, "File", file_items, 3 },
	{ M_EDIT, "Edit", edit_items, 6 },
};

static S8Rect accent_rect(int n)
{
	return s8_rect(LEFT + n * (ACCENT_W + GAP), ACCENT_Y, ACCENT_W,
		       ACCENT_H);
}

static S8Rect pattern_rect(int n)
{
	return s8_rect(LEFT + n * (PATTERN_W + GAP), PATTERN_Y, PATTERN_W,
		       PATTERN_H);
}

/* A swatch, with a heavier outline around the one in use. */
static void outline(S8Surface *s, S8Rect r, int chosen)
{
	const S8Theme *t = s8_theme();

	s8_frame(s, r, t->frame);
	if (chosen) {
		s8_frame(s, s8_rect_inset(r, -2, -2), t->frame);
		s8_frame(s, s8_rect_inset(r, -3, -3), t->frame);
	}
}

static void draw(S8Window *w, S8Surface *s, S8Rect dirty)
{
	const S8Theme *t = s8_theme();
	const S8Font *font = s8_font_system();
	S8Theme sample;
	/* The swatches show color even while the screen does not. */
	int look = t->look == S8_LOOK_BW ? S8_LOOK_PLATINUM : t->look;
	int i;

	s8_fill(s, dirty, t->face);
	s8_text(s, LEFT, 22, font, "Appearance", t->text, 0);
	s8_text(s, LEFT, ACCENT_Y - 8, font, "Accent color", t->text, 0);
	s8_text(s, LEFT, PATTERN_Y - 8, font, "Desktop pattern", t->text, 0);
	s8_draw_separator(s, t, 8, ACCENT_Y - 28, w->w - 16);
	for (i = 0; i < S8_ACCENT_COUNT; i++) {
		S8Rect r = accent_rect(i);

		/* As it would be on a color screen, whatever this one is. */
		s8_theme_make(&sample, look, i, t->pattern_no, 0);
		s8_fill(s, r, sample.accent);
		s8_bevel(s, s8_rect_inset(r, 1, 1), sample.accent_light,
			 sample.accent_dark);
		outline(s, r, i == t->accent_no);
	}
	for (i = 0; i < S8_PATTERN_COUNT; i++) {
		S8Rect r = pattern_rect(i);
		S8Rect old = s->clip;

		s8_theme_make(&sample, look, t->accent_no, i, 0);
		s8_clip(s, s8_rect_intersect(old, r));
		s8_draw_desk(s, &sample, r);
		s8_clip(s, old);
		outline(s, r, i == t->pattern_no);
	}
	if (t->mono && s8_screen_depth() == 1)
		s8_text(s, LEFT, HEIGHT - 8, s8_font_small(),
			"This screen is black and white: the choice shows "
			"on one with color.", t->text, 0);
}

static void choose(int look, int accent, int pattern)
{
	const S8Theme *t = s8_theme();

	if (look == t->look && accent == t->accent_no &&
	    pattern == t->pattern_no)
		return;
	/* The server answers with the new appearance, for us as for all. */
	s8_look(look, accent, pattern);
}

static void look_clicked(S8Control *c, int part)
{
	const S8Theme *t = s8_theme();

	choose(c->value, t->accent_no, t->pattern_no);
}

static void show_look(void)
{
	int i;

	for (i = 0; i < S8_LOOK_COUNT; i++)
		s8_control_state(looks[i], S8_CHECKED,
				 i == s8_theme()->look);
}

static int window_event(S8Window *w, S8Event *ev)
{
	const S8Theme *t = s8_theme();
	int i;

	switch (ev->type) {
	case S8_EV_MOUSE_DOWN:
		for (i = 0; i < S8_ACCENT_COUNT; i++)
			if (s8_rect_has(accent_rect(i), ev->x, ev->y))
				choose(t->look, i, t->pattern_no);
		for (i = 0; i < S8_PATTERN_COUNT; i++)
			if (s8_rect_has(pattern_rect(i), ev->x, ev->y))
				choose(t->look, t->accent_no, i);
		return 1;
	case S8_EV_CLOSE:
		s8_quit();
		return 1;
	}
	return 0;
}

static int app_event(S8Event *ev)
{
	switch (ev->type) {
	case S8_EV_MENU:
		if (ev->menu == M_FILE)
			s8_quit();
		return 1;
	case S8_EV_LOOK:
		show_look();
		return 1;
	case S8_EV_APP:
		if (ev->what == S8_AE_FRONT || ev->what == S8_AE_OPEN)
			s8_window_front(win);
		break;
	}
	return 0;
}

int main(void)
{
	int i;

	if (s8_init("Appearance", "appearance", 0)) {
		fprintf(stderr, "Appearance: the window server is not "
			"running\n");
		return 1;
	}
	s8_on_event(app_event);
	s8_menus(menus, 2);
	win = s8_window_new(S8_WIN_DOCUMENT, S8_WF_CLOSE | S8_WF_COLLAPSE,
			    S8_POS_AUTO, S8_POS_AUTO, WIDTH, HEIGHT,
			    "Appearance");
	if (!win)
		return 1;
	win->draw = draw;
	win->event = window_event;
	for (i = 0; i < S8_LOOK_COUNT; i++) {
		/* Two to a row. */
		looks[i] = s8_radio(win, s8_rect(LEFT + (i % 2) * 140,
						 32 + (i / 2) * 22, 136, 18),
				    s8_look_name(i), look_clicked);
		looks[i]->id = 1;
		looks[i]->value = i;
	}
	show_look();
	s8_window_show(win, 1);
	s8_run();
	return 0;
}
