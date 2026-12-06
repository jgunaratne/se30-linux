/* SPDX-License-Identifier: GPL-2.0 */
/* Boxes that ask the user something and wait for the answer. */
#include <stdio.h>
#include <string.h>

#include "s8/app.h"

#define MARGIN	14
#define GAP	12

/* Where a line of text that starts at p has to end to fit in width: the
 * byte after the last one on the line, and in *next where the following
 * line starts. */
static const char *line_end(const S8Font *font, const char *p, int width,
			    const char **next)
{
	const char *q = p, *space = 0;
	int used = 0;

	while (*q && *q != '\n') {
		int len = s8_utf8_len(q);
		int w = s8_text_width_n(font, q, len, 0);

		if (used + w > width && q > p) {
			/* Back to the last gap between words, if any. */
			if (space) {
				*next = space + 1;
				return space;
			}
			*next = q;
			return q;
		}
		if (*q == ' ')
			space = q;
		used += w;
		q += len;
	}
	*next = *q ? q + 1 : q;
	return q;
}

int s8_text_box(S8Surface *s, S8Rect r, const S8Font *font, const char *text,
		int color)
{
	int line = s8_font_height(font) + 2;
	int y = r.y;

	while (*text) {
		const char *next;
		const char *end = line_end(font, text, r.w, &next);

		if (s)
			s8_text_n(s, r.x, y + font->ascent - 1, font, text,
				  end - text, color, 0);
		y += line;
		text = next;
	}
	return y - r.y;
}

void s8_modal(S8Window *w, int *done)
{
	S8Event ev;

	while (!*done && !s8_quitting()) {
		if (!s8_next_event(&ev, -1))
			continue;
		/* A program asked to quit while it is asking something
		 * gives the answer that changes least. */
		if (ev.type == S8_EV_APP && ev.what == S8_AE_QUIT) {
			s8_quit();
			break;
		}
		s8_dispatch(&ev);
	}
}

typedef struct {
	const char *message;
	S8Rect text;
	int done;
	int answer;
} Box;

static void box_draw(S8Window *w, S8Surface *s, S8Rect dirty)
{
	const S8Theme *t = s8_theme();
	Box *box = w->user;

	s8_fill(s, dirty, t->face);
	s8_text_box(s, box->text, s8_font_system(), box->message, t->text);
}

static void box_button(S8Control *c, int part)
{
	Box *box = c->win->user;

	box->answer = c->id;
	box->done = 1;
}

static int button_width(const char *label)
{
	int w = s8_text_width(s8_font_system(), label, 0) + 28;

	return w < 64 ? 64 : w;
}

/* The box both of them are: an icon, a message, perhaps a field, buttons
 * along the bottom with the first at the right. */
static int run_box(const char *icon_name, const char *message, char *field,
		   int field_size, const char *b1, const char *b2,
		   const char *b3)
{
	const S8Font *font = s8_font_system();
	const S8Icon *icon = icon_name ? s8_icon_named(icon_name) : 0;
	Box box = { message };
	S8Control *edit = 0, *c;
	S8Window *w;
	int width = s8_screen_w() - 60 < 360 ? s8_screen_w() - 60 : 360;
	int text_x = MARGIN + (icon ? icon->w + GAP : 0);
	int text_w = width - text_x - MARGIN;
	int text_h = s8_text_box(0, s8_rect(0, 0, text_w, 0), font, message, 0);
	int y = MARGIN + text_h + (field ? GAP + 22 : 0);
	int height, x;

	if (icon && y < MARGIN + icon->h)
		y = MARGIN + icon->h;
	y += GAP + 4;
	height = y + S8_BUTTON_H + MARGIN;
	box.text = s8_rect(text_x, MARGIN, text_w, text_h);

	w = s8_window_new(S8_WIN_ALERT, S8_WF_CENTER | S8_WF_MODAL, 0, 0, width,
			  height, "");
	if (!w)
		return 1;
	w->user = &box;
	w->draw = box_draw;
	if (icon)
		s8_icon_control(w, MARGIN, MARGIN, icon);
	if (field) {
		int len = strlen(field);

		edit = s8_edit(w, s8_rect(text_x, MARGIN + text_h + GAP,
					  text_w, 22), field, field_size - 1);
		s8_focus(edit);
		/* What it starts as is selected, to be typed over: unless
		 * it is a folder, with what is in it still to be named,
		 * and then that is typed after it. */
		if (len && field[len - 1] == '/')
			s8_edit_select(edit, len, len);
		else
			s8_edit_select(edit, 0, -1);
	}
	x = width - MARGIN - 3;
	x -= button_width(b1);
	c = s8_button(w, s8_rect(x, y, button_width(b1), S8_BUTTON_H), b1,
		      box_button);
	c->id = 1;
	c->state |= S8_DEFAULT;
	if (!b2 && !b3)
		c->state |= S8_CANCEL;
	if (b2) {
		x -= button_width(b2) + GAP + 3;
		c = s8_button(w, s8_rect(x, y, button_width(b2), S8_BUTTON_H),
			      b2, box_button);
		c->id = 2;
		c->state |= S8_CANCEL;
	}
	if (b3) {
		c = s8_button(w, s8_rect(text_x, y, button_width(b3),
					 S8_BUTTON_H), b3, box_button);
		c->id = 3;
	}
	s8_window_show(w, 1);
	s8_modal(w, &box.done);
	if (edit && box.answer == 1)
		snprintf(field, field_size, "%s", edit->text);
	s8_window_free(w);
	return box.answer ? box.answer : 2;
}

int s8_alert(const char *icon, const char *message, const char *button1,
	     const char *button2, const char *button3)
{
	return run_box(icon, message, 0, 0, button1 ? button1 : "OK", button2,
		       button3);
}

int s8_ask(const char *message, char *text, int size, const char *button1,
	   const char *button2)
{
	return run_box(0, message, text, size, button1 ? button1 : "OK",
		       button2 ? button2 : "Cancel", 0);
}
