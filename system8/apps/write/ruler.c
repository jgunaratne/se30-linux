/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Write: the ruler across the top of the window.
 *
 * It shows how the paragraph with the caret in it is set, and sets the
 * paragraphs that are selected. On its scale, in inches, are three markers
 * to drag: the one that hangs from the top is where a paragraph's first
 * line begins; of the two that stand on the line, the left is where its
 * other lines begin and the right is where they all end. Under the scale
 * are buttons: three for how far apart the lines are, and four for how
 * they are set between the margins.
 */
#include <stdio.h>
#include <stdlib.h>

#include "write.h"

#define SCALE_BASE	13	/* the row of the scale's line */
#define BTN_Y		15
#define BTN_W		22
#define BTN_H		13
#define GROUP_GAP	10	/* between the two sets of buttons */
#define SPACINGS	3
#define BUTTONS		7
#define REACH		5	/* how near a marker a press takes hold of it */

enum { MARK_NONE, MARK_FIRST, MARK_LEFT, MARK_RIGHT };

/* The marker being dragged, and the format as it would be with the marker
 * let go where it is: the ruler shows that, though no paragraph is set so
 * until it is. */
static int dragging;
static Para dragged;

static S8Rect scale_rect(void)
{
	return s8_rect(0, 0, win->w, SCALE_BASE + 1);
}

/* The spacings first, then the alignments: in the order of their numbers. */
static S8Rect button_rect(int n)
{
	return s8_rect(MARGIN + n * (BTN_W - 1) +
		       (n >= SPACINGS ? GROUP_GAP : 0), BTN_Y, BTN_W, BTN_H);
}

static void draw_button(S8Surface *s, const S8Theme *t, int n, int chosen)
{
	/* A paragraph of four lines, its last a short one. */
	static const uint8_t length[4] = { 14, 10, 13, 7 };
	S8Rect r = button_rect(n);
	int ink = chosen ? t->pressed_text : t->text;
	int align = n - SPACINGS, i, y;

	s8_fill(s, r, chosen ? t->pressed : t->face);
	s8_frame(s, r, t->frame);
	if (n < SPACINGS) {
		/* Lines as near each other as it would set them. */
		for (y = r.y + (n == SPACE_HALF ? 3 : 2); y < r.y + r.h - 2;
		     y += 2 + n)
			s8_hline(s, r.x + 4, y, 14, ink);
		return;
	}
	for (i = 0; i < 4; i++) {
		int w = align == ALIGN_FULL && i < 3 ? 14 : length[i];
		int x = r.x + 4;

		if (align == ALIGN_CENTER)
			x += (14 - w) / 2;
		else if (align == ALIGN_RIGHT)
			x += 14 - w;
		s8_hline(s, x, r.y + 3 + 2 * i, w, ink);
	}
}

/* A marker with its point at x: standing on the scale's line, or hanging
 * from the top of the ruler. */
static void draw_marker(S8Surface *s, int x, int standing, int color)
{
	int i;

	for (i = 0; i < 5; i++)
		s8_hline(s, x - 4 + i, standing ? SCALE_BASE - 1 - i : 1 + i,
			 9 - 2 * i, color);
}

void draw_ruler(S8Surface *s, S8Rect dirty)
{
	const S8Theme *t = s8_theme();
	S8Rect all = s8_rect(0, 0, win->w, RULER_H);
	S8Rect part = s8_rect_intersect(dirty, all), was;
	int first, last, x, i;
	char number[8];
	Para p;

	if (s8_rect_empty(part))
		return;
	selected_paras(&first, &last);
	p = dragging ? dragged : doc.paras[first];
	was = s8_clip(s, part);
	s8_draw_placard(s, t, all);
	/* A notch every eighth of an inch, taller at the quarters and the
	 * halves, and tallest at the inches, which are numbered. */
	s8_hline(s, MARGIN, SCALE_BASE, COL_W + 1, t->text);
	for (x = 0; x <= COL_W; x += NOTCH) {
		int tall = x % 72 == 0 ? 8 : x % 36 == 0 ? 5 :
			   x % 18 == 0 ? 3 : 2;

		s8_vline(s, MARGIN + x, SCALE_BASE - tall, tall, t->text);
		if (x % 72 == 0 && x && x < COL_W) {
			snprintf(number, sizeof(number), "%d", x / 72);
			s8_text(s, MARGIN + x + 3, 8, s8_font_small(), number,
				t->text, 0);
		}
	}
	draw_marker(s, MARGIN + p.left + p.first, 0, t->text);
	draw_marker(s, MARGIN + p.left, 1, t->text);
	draw_marker(s, MARGIN + COL_W - p.right, 1, t->text);
	for (i = 0; i < BUTTONS; i++)
		draw_button(s, t, i, i < SPACINGS ? p.spacing == i :
				     p.align == i - SPACINGS);
	s8_clip(s, was);
}

static void set_spacing(Para *p, int spacing)
{
	p->spacing = spacing;
}

static void set_align(Para *p, int align)
{
	p->align = align;
}

static void set_left(Para *p, int left)
{
	p->left = left;
	para_fit(p);
}

static void set_first(Para *p, int first)
{
	p->first = first;
	para_fit(p);
}

static void set_right(Para *p, int right)
{
	p->right = right;
	para_fit(p);
}

/* Which marker a press at (x, y) of the window takes hold of. The upper
 * half of the scale is the hanging marker's and the lower half the other
 * two's, for when one is right over another; where there is only one to
 * be meant, either half will do. */
static int marker_at(const Para *p, int x, int y)
{
	int col = x - MARGIN;
	int first = abs(col - (p->left + p->first)) <= REACH;
	int left = abs(col - p->left) <= REACH;
	int right = abs(col - (COL_W - p->right)) <= REACH;

	if (y > SCALE_BASE)
		return MARK_NONE;
	if (y <= SCALE_BASE / 2 && first)
		return MARK_FIRST;
	if (left)
		return MARK_LEFT;
	if (right)
		return MARK_RIGHT;
	return first ? MARK_FIRST : MARK_NONE;
}

void ruler_down(S8Event *ev)
{
	void (*set)(Para *p, int arg);
	int x = ev->x, y = ev->y;
	int first, last, i, mark, held, value;
	Para p;

	for (i = 0; i < BUTTONS; i++) {
		if (!s8_rect_has(button_rect(i), x, y))
			continue;
		if (i < SPACINGS)
			change_paras(set_spacing, i);
		else
			change_paras(set_align, i - SPACINGS);
		return;
	}
	selected_paras(&first, &last);
	p = doc.paras[first];
	mark = marker_at(&p, x, y);
	if (mark == MARK_NONE)
		return;
	set = mark == MARK_FIRST ? set_first :
	      mark == MARK_LEFT ? set_left : set_right;
	dragged = p;
	dragging = mark;
	do {
		Para now = p;
		int col;

		held = s8_track(win, &x, &y, -1);
		/* To the nearest notch of the scale. */
		col = x - MARGIN;
		col = col < 0 ? 0 : col > COL_W ? COL_W : col;
		col = (col + NOTCH / 2) / NOTCH * NOTCH;
		value = mark == MARK_FIRST ? col - p.left :
			mark == MARK_LEFT ? col : COL_W - col;
		set(&now, value);
		if (!para_same(&now, &dragged)) {
			dragged = now;
			s8_invalidate(win, scale_rect());
		}
	} while (held);
	dragging = MARK_NONE;
	s8_invalidate(win, scale_rect());
	value = mark == MARK_FIRST ? dragged.first :
		mark == MARK_LEFT ? dragged.left : dragged.right;
	if (!para_same(&dragged, &p))
		change_paras(set, value);
}
