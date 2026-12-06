/* SPDX-License-Identifier: GPL-2.0 */
/* Controls: buttons, check boxes, scroll bars, text fields and the like. */
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "s8/app.h"

#define REPEAT_FIRST_MS	300	/* a held scroll arrow waits this long... */
#define REPEAT_MS	50	/* ...then goes on this often */

static int caret_on = 1;

/* ---- making and changing them ---- */

static S8Control *add(S8Window *w, int kind, S8Rect r, const char *text)
{
	S8Control *c = calloc(1, sizeof(*c));
	S8Control **link = &w->controls;

	if (!c)
		return 0;
	c->win = w;
	c->kind = kind;
	c->r = r;
	c->shown_active = -1;
	c->text = strdup(text ? text : "");
	c->font = s8_font_system();
	/* At the end: they are drawn in the order they were made. */
	while (*link)
		link = &(*link)->next;
	*link = c;
	s8_invalidate(w, s8_rect_inset(r, -4, -4));
	return c;
}

S8Control *s8_button(S8Window *w, S8Rect r, const char *label,
		     void (*action)(S8Control *c, int part))
{
	S8Control *c = add(w, S8_CTL_BUTTON, r, label);

	if (c)
		c->action = action;
	return c;
}

S8Control *s8_checkbox(S8Window *w, S8Rect r, const char *label,
		       void (*action)(S8Control *c, int part))
{
	S8Control *c = add(w, S8_CTL_CHECKBOX, r, label);

	if (c)
		c->action = action;
	return c;
}

S8Control *s8_radio(S8Window *w, S8Rect r, const char *label,
		    void (*action)(S8Control *c, int part))
{
	S8Control *c = add(w, S8_CTL_RADIO, r, label);

	if (c)
		c->action = action;
	return c;
}

S8Control *s8_label(S8Window *w, S8Rect r, const char *text,
		    const S8Font *font)
{
	S8Control *c = add(w, S8_CTL_LABEL, r, text);

	if (c && font)
		c->font = font;
	return c;
}

S8Control *s8_scrollbar(S8Window *w, S8Rect r, int vertical,
			void (*action)(S8Control *c, int part))
{
	S8Control *c = add(w, S8_CTL_SCROLLBAR, r, "");

	if (c) {
		c->vertical = vertical;
		c->action = action;
		c->page = 1;
	}
	return c;
}

S8Control *s8_edit(S8Window *w, S8Rect r, const char *text, int limit)
{
	S8Control *c = add(w, S8_CTL_EDIT, r, "");

	if (!c)
		return 0;
	c->limit = limit > 0 ? limit : 255;
	free(c->text);
	c->text = calloc(1, c->limit + 1);
	if (text)
		strncpy(c->text, text, c->limit);
	c->caret = c->anchor = strlen(c->text);
	return c;
}

S8Control *s8_progress(S8Window *w, S8Rect r)
{
	S8Control *c = add(w, S8_CTL_PROGRESS, r, "");

	if (c)
		c->max = 100;
	return c;
}

S8Control *s8_icon_control(S8Window *w, int x, int y, const S8Icon *icon)
{
	S8Control *c = add(w, S8_CTL_ICON, s8_rect(x, y, icon->w, icon->h), "");

	if (c)
		c->icon = icon;
	return c;
}

static void redraw(S8Control *c)
{
	/* A default button's ring lies outside its rectangle. */
	s8_invalidate(c->win, s8_rect_inset(c->r, -4, -4));
}

void s8_control_free(S8Control *c)
{
	S8Control **link;

	for (link = &c->win->controls; *link; link = &(*link)->next) {
		if (*link == c) {
			*link = c->next;
			break;
		}
	}
	if (c->win->focus == c)
		c->win->focus = 0;
	redraw(c);
	free(c->text);
	free(c);
}

void s8_control_text(S8Control *c, const char *text)
{
	if (!text)
		text = "";
	if (!strcmp(c->text, text))
		return;
	if (c->kind == S8_CTL_EDIT) {
		memset(c->text, 0, c->limit + 1);
		strncpy(c->text, text, c->limit);
		c->caret = c->anchor = strlen(c->text);
		c->scroll = 0;
	} else {
		free(c->text);
		c->text = strdup(text);
	}
	redraw(c);
}

void s8_control_value(S8Control *c, long value)
{
	if (value > c->max)
		value = c->max;
	if (value < 0)
		value = 0;
	if (value == c->value)
		return;
	c->value = value;
	redraw(c);
}

void s8_control_range(S8Control *c, long max, long page)
{
	if (max < 0)
		max = 0;
	if (max == c->max && page == c->page)
		return;
	c->max = max;
	c->page = page;
	if (c->value > max)
		c->value = max;
	redraw(c);
}

void s8_control_state(S8Control *c, int bits, int on)
{
	int state = on ? c->state | bits : c->state & ~bits;

	if (state == c->state)
		return;
	c->state = state;
	redraw(c);
}

void s8_control_place(S8Control *c, S8Rect r)
{
	if (s8_rect_equal(r, c->r))
		return;
	redraw(c);
	c->r = r;
	redraw(c);
}

void s8_focus(S8Control *c)
{
	S8Window *w = c->win;

	if (w->focus == c)
		return;
	if (w->focus)
		redraw(w->focus);
	w->focus = c;
	caret_on = 1;
	redraw(c);
}

void s8_edit_select(S8Control *c, int from, int to)
{
	int len = strlen(c->text);

	c->anchor = from < 0 ? 0 : from > len ? len : from;
	c->caret = to < 0 || to > len ? len : to;
	caret_on = 1;
	redraw(c);
}

/* ---- text fields ---- */

static S8Rect edit_inside(const S8Control *c)
{
	return (c->state & S8_PLAIN_BOX) ? s8_rect_inset(c->r, 2, 1)
					 : s8_rect_inset(c->r, 4, 3);
}

static int edit_x(const S8Control *c, int bytes)
{
	return s8_text_width_n(c->font, c->text, bytes, c->style);
}

/* The position in the text nearest to x, measured from where it starts. */
static int edit_at(const S8Control *c, int x)
{
	const char *p = c->text;
	int at = 0;

	while (*p) {
		int len = s8_utf8_len(p);
		int w = s8_text_width_n(c->font, p, len, c->style);

		if (x < at + w / 2)
			break;
		at += w;
		p += len;
	}
	return p - c->text;
}

/* Scrolls the text so that the caret is inside the field. */
static void edit_reveal(S8Control *c)
{
	int room = edit_inside(c).w - 1;
	int x = edit_x(c, c->caret);

	if (x - c->scroll > room)
		c->scroll = x - room;
	if (x - c->scroll < 0)
		c->scroll = x;
	if (edit_x(c, strlen(c->text)) <= room)
		c->scroll = 0;
}

static void edit_changed(S8Control *c)
{
	caret_on = 1;
	edit_reveal(c);
	redraw(c);
}

/* Replaces the selection by text. */
static void edit_insert(S8Control *c, const char *text, int bytes)
{
	int from = c->caret < c->anchor ? c->caret : c->anchor;
	int to = c->caret < c->anchor ? c->anchor : c->caret;
	int len = strlen(c->text);

	if (len - (to - from) + bytes > c->limit) {
		s8_beep();
		return;
	}
	memmove(c->text + from + bytes, c->text + to, len - to + 1);
	memcpy(c->text + from, text, bytes);
	c->caret = c->anchor = from + bytes;
	edit_changed(c);
	if (c->action)
		c->action(c, 0);
}

static int edit_prev(const S8Control *c, int at)
{
	if (at > 0)
		at--;
	while (at > 0 && ((unsigned char)c->text[at] & 0xC0) == 0x80)
		at--;
	return at;
}

static int edit_next(const S8Control *c, int at)
{
	return c->text[at] ? at + s8_utf8_len(c->text + at) : at;
}

static int edit_copy(S8Control *c)
{
	int from = c->caret < c->anchor ? c->caret : c->anchor;
	int to = c->caret < c->anchor ? c->anchor : c->caret;

	if (to == from)
		return 0;
	s8_scrap_set(c->text + from, to - from);
	return 1;
}

int s8_edit_command(S8Window *w, int command)
{
	S8Control *c = w ? w->focus : 0;
	char *text;
	int len = 0, i;

	if (!c || c->kind != S8_CTL_EDIT)
		return 0;
	switch (command) {
	case S8_EDIT_CUT:
		if (edit_copy(c))
			edit_insert(c, "", 0);
		break;
	case S8_EDIT_COPY:
		edit_copy(c);
		break;
	case S8_EDIT_PASTE:
		text = s8_scrap_get(&len);
		if (!text)
			break;
		/* A field holds one line: what is pasted ends at the first
		 * line end. */
		for (i = 0; i < len; i++)
			if (text[i] == '\n' || text[i] == '\r')
				len = i;
		edit_insert(c, text, len);
		free(text);
		break;
	case S8_EDIT_CLEAR:
		edit_insert(c, "", 0);
		break;
	case S8_EDIT_SELECT_ALL:
		s8_edit_select(c, 0, -1);
		break;
	}
	return 1;
}

static int edit_key(S8Control *c, const S8Event *ev)
{
	int shift = ev->mods & S8_MOD_SHIFT;
	int from = c->caret < c->anchor ? c->caret : c->anchor;
	int to = c->caret < c->anchor ? c->anchor : c->caret;
	char utf8[4];
	int n = 0;

	if (ev->mods & S8_MOD_CMD) {
		switch (ev->ch | 0x20) {
		case 'a':
			return s8_edit_command(c->win, S8_EDIT_SELECT_ALL);
		case 'x':
			return s8_edit_command(c->win, S8_EDIT_CUT);
		case 'c':
			return s8_edit_command(c->win, S8_EDIT_COPY);
		case 'v':
			return s8_edit_command(c->win, S8_EDIT_PASTE);
		}
		return 0;
	}
	switch (ev->key) {
	case S8_KEY_LEFT:
		c->caret = !shift && from != to ? from : edit_prev(c, c->caret);
		break;
	case S8_KEY_RIGHT:
		c->caret = !shift && from != to ? to : edit_next(c, c->caret);
		break;
	case S8_KEY_HOME:
	case S8_KEY_UP:
		c->caret = 0;
		break;
	case S8_KEY_END:
	case S8_KEY_DOWN:
		c->caret = strlen(c->text);
		break;
	case S8_KEY_BACKSPACE:
		if (from == to)
			c->anchor = edit_prev(c, c->caret);
		edit_insert(c, "", 0);
		return 1;
	case S8_KEY_DELETE:
		if (from == to)
			c->anchor = edit_next(c, c->caret);
		edit_insert(c, "", 0);
		return 1;
	case S8_KEY_NONE:
		if (ev->ch < 0x20 || ev->ch == 0x7F)
			return 0;
		if (ev->ch < 0x80) {
			utf8[n++] = ev->ch;
		} else if (ev->ch < 0x800) {
			utf8[n++] = 0xC0 | ev->ch >> 6;
			utf8[n++] = 0x80 | (ev->ch & 0x3F);
		} else {
			utf8[n++] = 0xE0 | ev->ch >> 12;
			utf8[n++] = 0x80 | (ev->ch >> 6 & 0x3F);
			utf8[n++] = 0x80 | (ev->ch & 0x3F);
		}
		edit_insert(c, utf8, n);
		return 1;
	default:
		return 0;
	}
	if (!shift)
		c->anchor = c->caret;
	edit_changed(c);
	return 1;
}

static void edit_mouse(S8Control *c, const S8Event *ev)
{
	S8Rect in = edit_inside(c);
	int x = ev->x, y = ev->y;

	s8_focus(c);
	if (ev->clicks >= 2) {
		s8_edit_select(c, 0, -1);
		while (s8_track(c->win, &x, &y, -1))
			;
		return;
	}
	c->caret = edit_at(c, x - in.x + c->scroll);
	if (!(ev->mods & S8_MOD_SHIFT))
		c->anchor = c->caret;
	edit_changed(c);
	while (s8_track(c->win, &x, &y, -1)) {
		int at = edit_at(c, x - in.x + c->scroll);

		if (at != c->caret) {
			c->caret = at;
			edit_changed(c);
		}
	}
}

static void edit_draw(S8Control *c, S8Surface *s, const S8Theme *t)
{
	S8Rect in = edit_inside(c);
	S8Rect old = s->clip;
	int from = c->caret < c->anchor ? c->caret : c->anchor;
	int to = c->caret < c->anchor ? c->anchor : c->caret;
	int focus = c->win->focus == c && c->win->active;
	int cap = c->font->ascent - 1;
	int baseline = in.y + (in.h - cap) / 2 + cap - 1;
	int x = in.x - c->scroll;

	if (c->state & S8_PLAIN_BOX) {
		s8_fill(s, c->r, t->window);
		s8_frame(s, c->r, t->frame);
	} else {
		s8_fill(s, s8_rect_inset(c->r, 2, 2), t->window);
		s8_draw_well(s, t, c->r, 0);
	}
	s8_clip(s, s8_rect_intersect(old, in));
	s8_text(s, x, baseline, c->font, c->text,
		(c->state & S8_DISABLED) ? t->text_dim : t->window_text,
		c->style);
	if (focus && from != to) {
		int x0 = x + edit_x(c, from), x1 = x + edit_x(c, to);

		s8_fill(s, s8_rect(x0, in.y, x1 - x0, in.h), t->hilite);
		s8_text_n(s, x0, baseline, c->font, c->text + from, to - from,
			  t->hilite_text, c->style);
	} else if (focus && caret_on) {
		s8_vline(s, x + edit_x(c, c->caret), in.y, in.h,
			 t->window_text);
	}
	s8_clip(s, old);
}

void s8_controls_blink(void)
{
	S8Window *w;

	caret_on = !caret_on;
	for (w = s8_windows(); w; w = w->next)
		if (w->active && w->focus)
			redraw(w->focus);
}

/* ---- drawing ---- */

static void draw(S8Control *c, S8Surface *s)
{
	const S8Theme *t = s8_theme();
	S8ScrollBar sb;
	int cap, baseline, x, w;

	switch (c->kind) {
	case S8_CTL_BUTTON:
		s8_draw_button(s, t, c->r, c->text, c->state);
		break;
	case S8_CTL_CHECKBOX:
		s8_draw_checkbox(s, t, c->r, c->text, c->state);
		break;
	case S8_CTL_RADIO:
		s8_draw_radio(s, t, c->r, c->text, c->state);
		break;
	case S8_CTL_LABEL:
		if (!c->align) {
			s8_text_box(s, c->r, c->font, c->text,
				    (c->state & S8_DISABLED) ? t->text_dim
							     : t->text);
			break;
		}
		cap = c->font->ascent - 1;
		baseline = c->r.y + (c->r.h - cap) / 2 + cap - 1;
		w = s8_text_width(c->font, c->text, c->style);
		x = c->align == 1 ? c->r.x + (c->r.w - w) / 2
				  : c->r.x + c->r.w - w;
		s8_text(s, x, baseline, c->font, c->text,
			(c->state & S8_DISABLED) ? t->text_dim : t->text,
			c->style);
		break;
	case S8_CTL_SCROLLBAR:
		sb.r = c->r;
		sb.vertical = c->vertical;
		sb.value = c->value;
		sb.max = c->max;
		sb.page = c->page;
		sb.pressed = c->part;
		s8_draw_scrollbar(s, t, &sb,
				  (c->win->active ? 0 : S8_INACTIVE) |
				  (c->state & S8_DISABLED));
		break;
	case S8_CTL_EDIT:
		edit_draw(c, s, t);
		break;
	case S8_CTL_PROGRESS:
		s8_draw_progress(s, t, c->r, c->value, c->max);
		break;
	case S8_CTL_ICON:
		if (t->mono)
			s8_icon_mono(s, c->r.x, c->r.y, c->icon, 0);
		else
			s8_icon(s, c->r.x, c->r.y, c->icon);
		break;
	}
}

void s8_controls_draw(S8Window *w, S8Surface *s, S8Rect dirty)
{
	S8Control *c;

	for (c = w->controls; c; c = c->next) {
		if (c->state & S8_HIDDEN)
			continue;
		if (!s8_rect_empty(s8_rect_intersect(s8_rect_inset(c->r, -4,
								   -4),
						     dirty))) {
			draw(c, s);
			/* All of it that shows, as the window now is: see
			 * S8_EV_ACTIVE. */
			if (s8_rect_contains(dirty, s8_rect_intersect(
					c->r, s8_rect(0, 0, w->w, w->h))))
				c->shown_active = w->active;
		}
	}
}

/* ---- the mouse and the keyboard ---- */

static void sb_of(const S8Control *c, S8ScrollBar *sb)
{
	sb->r = c->r;
	sb->vertical = c->vertical;
	sb->value = c->value;
	sb->max = c->max;
	sb->page = c->page;
	sb->pressed = c->part;
}

static void scroll_mouse(S8Control *c, const S8Event *ev)
{
	S8ScrollBar sb;
	int x = ev->x, y = ev->y;
	int part, grip, wait = REPEAT_FIRST_MS;

	sb_of(c, &sb);
	part = s8_scrollbar_part(&sb, x, y);
	if (part == S8_SB_NONE)
		return;
	c->part = part;
	redraw(c);
	if (part == S8_SB_THUMB) {
		/* The box follows the mouse, and what it scrolls follows
		 * the box as it goes. */
		S8Rect thumb = s8_scrollbar_thumb(&sb);

		grip = c->vertical ? y - thumb.y : x - thumb.x;
		while (s8_track(c->win, &x, &y, -1)) {
			long value;

			sb_of(c, &sb);
			value = s8_scrollbar_value_at(
				&sb, (c->vertical ? y : x) - grip);
			if (value == c->value)
				continue;
			c->value = value;
			redraw(c);
			if (c->action)
				c->action(c, S8_SB_THUMB);
		}
	} else {
		/* An arrow or the track: once, then again and again while
		 * it is held and the pointer stays on that part. */
		for (;;) {
			sb_of(c, &sb);
			if (s8_scrollbar_part(&sb, x, y) == part &&
			    c->action)
				c->action(c, part);
			if (!s8_track(c->win, &x, &y, wait))
				break;
			wait = REPEAT_MS;
		}
	}
	c->part = 0;
	redraw(c);
}

/* Holds a button down under the mouse; returns whether it was let go
 * while still on it. */
static int press(S8Control *c, const S8Event *ev)
{
	int x = ev->x, y = ev->y, in = 1;

	s8_control_state(c, S8_PRESSED, 1);
	while (s8_track(c->win, &x, &y, -1)) {
		in = s8_rect_has(c->r, x, y);
		s8_control_state(c, S8_PRESSED, in);
	}
	in = s8_rect_has(c->r, x, y);
	s8_control_state(c, S8_PRESSED, 0);
	return in;
}

static void choose(S8Control *c)
{
	S8Control *other;

	if (c->kind == S8_CTL_CHECKBOX) {
		s8_control_state(c, S8_CHECKED, !(c->state & S8_CHECKED));
	} else if (c->kind == S8_CTL_RADIO) {
		/* One of those with the same id is on at a time. */
		for (other = c->win->controls; other; other = other->next)
			if (other->kind == S8_CTL_RADIO && other->id == c->id)
				s8_control_state(other, S8_CHECKED, other == c);
	}
	if (c->action)
		c->action(c, 0);
}

/* Presses a button from the keyboard: it shows, briefly. Nothing else is
 * looked at meanwhile, so what was typed after the key waits its turn. */
static void flash(S8Control *c)
{
	s8_control_state(c, S8_PRESSED, 1);
	s8_update();
	usleep(90000);
	s8_control_state(c, S8_PRESSED, 0);
	s8_update();
	if (c->action)
		c->action(c, 0);
}

static S8Control *button_with(S8Window *w, int bit)
{
	S8Control *c;

	for (c = w->controls; c; c = c->next)
		if (c->kind == S8_CTL_BUTTON && (c->state & bit) &&
		    !(c->state & (S8_DISABLED | S8_HIDDEN)))
			return c;
	return 0;
}

int s8_controls_event(S8Window *w, S8Event *ev)
{
	S8Control *c, *hit = 0;

	switch (ev->type) {
	case S8_EV_MOUSE_DOWN:
		for (c = w->controls; c; c = c->next) {
			if ((c->state & (S8_HIDDEN | S8_DISABLED)) ||
			    !s8_rect_has(c->r, ev->x, ev->y))
				continue;
			if (c->kind == S8_CTL_LABEL ||
			    c->kind == S8_CTL_ICON ||
			    c->kind == S8_CTL_PROGRESS)
				continue;
			hit = c;
		}
		if (!hit)
			return 0;
		if (hit->kind == S8_CTL_SCROLLBAR)
			scroll_mouse(hit, ev);
		else if (hit->kind == S8_CTL_EDIT)
			edit_mouse(hit, ev);
		else if (press(hit, ev))
			choose(hit);
		return 1;
	case S8_EV_KEY:
		if (ev->key == S8_KEY_RETURN || ev->key == S8_KEY_ENTER) {
			c = button_with(w, S8_DEFAULT);
			if (c) {
				flash(c);
				return 1;
			}
		}
		if (ev->key == S8_KEY_ESCAPE ||
		    ((ev->mods & S8_MOD_CMD) && ev->ch == '.')) {
			c = button_with(w, S8_CANCEL);
			if (c) {
				flash(c);
				return 1;
			}
		}
		if (ev->key == S8_KEY_TAB && w->focus) {
			/* On to the next field, around from the last. */
			for (c = w->focus->next; c != w->focus;
			     c = c ? c->next : w->controls) {
				if (c && c->kind == S8_CTL_EDIT &&
				    !(c->state & (S8_HIDDEN | S8_DISABLED)))
					break;
			}
			if (c && c != w->focus) {
				s8_focus(c);
				s8_edit_select(c, 0, -1);
			}
			return 1;
		}
		if (w->focus && w->focus->kind == S8_CTL_EDIT)
			return edit_key(w->focus, ev);
		return 0;
	case S8_EV_ACTIVE:
	case S8_EV_IDLE:
		/* Scroll bars and carets show which window is in front:
		 * those that show the wrong thing are drawn again. */
		for (c = w->controls; c; c = c->next)
			if ((c->kind == S8_CTL_SCROLLBAR ||
			     c->kind == S8_CTL_EDIT) &&
			    c->shown_active != w->active)
				redraw(c);
		return 0;
	}
	return 0;
}
