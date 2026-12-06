/* SPDX-License-Identifier: GPL-2.0 */
/* Rectangles, and regions made of them. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "s8/gfx.h"

S8Rect s8_rect_intersect(S8Rect a, S8Rect b)
{
	int x0 = a.x > b.x ? a.x : b.x;
	int y0 = a.y > b.y ? a.y : b.y;
	int x1 = a.x + a.w < b.x + b.w ? a.x + a.w : b.x + b.w;
	int y1 = a.y + a.h < b.y + b.h ? a.y + a.h : b.y + b.h;

	if (x1 <= x0 || y1 <= y0)
		return s8_rect(0, 0, 0, 0);
	return s8_rect(x0, y0, x1 - x0, y1 - y0);
}

S8Rect s8_rect_union(S8Rect a, S8Rect b)
{
	int x0, y0, x1, y1;

	if (s8_rect_empty(a))
		return b;
	if (s8_rect_empty(b))
		return a;
	x0 = a.x < b.x ? a.x : b.x;
	y0 = a.y < b.y ? a.y : b.y;
	x1 = a.x + a.w > b.x + b.w ? a.x + a.w : b.x + b.w;
	y1 = a.y + a.h > b.y + b.h ? a.y + a.h : b.y + b.h;
	return s8_rect(x0, y0, x1 - x0, y1 - y0);
}

int s8_rect_equal(S8Rect a, S8Rect b)
{
	return a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h;
}

int s8_rect_contains(S8Rect outer, S8Rect inner)
{
	return inner.x >= outer.x && inner.y >= outer.y &&
	       inner.x + inner.w <= outer.x + outer.w &&
	       inner.y + inner.h <= outer.y + outer.h;
}

void s8_region_init(S8Region *rgn)
{
	rgn->rects = 0;
	rgn->count = 0;
	rgn->room = 0;
}

void s8_region_free(S8Region *rgn)
{
	free(rgn->rects);
	s8_region_init(rgn);
}

void s8_region_clear(S8Region *rgn)
{
	rgn->count = 0;
}

static void append(S8Region *rgn, S8Rect r)
{
	if (s8_rect_empty(r))
		return;
	if (rgn->count == rgn->room) {
		int room = rgn->room ? rgn->room * 2 : 8;
		S8Rect *rects = realloc(rgn->rects, room * sizeof(*rects));

		if (!rects) {
			/* Nothing sensible can be drawn without it. */
			fputs("system8: out of memory\n", stderr);
			exit(1);
		}
		rgn->rects = rects;
		rgn->room = room;
	}
	rgn->rects[rgn->count++] = r;
}

void s8_region_set(S8Region *rgn, S8Rect r)
{
	rgn->count = 0;
	append(rgn, r);
}

void s8_region_copy(S8Region *dst, const S8Region *src)
{
	int i;

	if (dst == src)
		return;
	dst->count = 0;
	for (i = 0; i < src->count; i++)
		append(dst, src->rects[i]);
}

void s8_region_subtract(S8Region *rgn, S8Rect r)
{
	int i, n = rgn->count;

	if (s8_rect_empty(r))
		return;
	/*
	 * What is left of each rectangle goes on the end of the list, and
	 * the rectangle's own slot is then filled from the end: the pieces
	 * do not touch r, so they need no second look.
	 */
	for (i = 0; i < n; ) {
		S8Rect q = rgn->rects[i];
		S8Rect cut = s8_rect_intersect(q, r);

		if (s8_rect_empty(cut)) {
			i++;
			continue;
		}
		/* Above and below the cut, the full width of q. */
		append(rgn, s8_rect(q.x, q.y, q.w, cut.y - q.y));
		append(rgn, s8_rect(q.x, cut.y + cut.h, q.w,
				    q.y + q.h - cut.y - cut.h));
		/* Left and right of it, as tall as the cut. */
		append(rgn, s8_rect(q.x, cut.y, cut.x - q.x, cut.h));
		append(rgn, s8_rect(cut.x + cut.w, cut.y,
				    q.x + q.w - cut.x - cut.w, cut.h));
		rgn->rects[i] = rgn->rects[--rgn->count];
		if (rgn->count < n)
			n = rgn->count;		/* the end was an old one */
		else
			i++;			/* the end was a new piece */
	}
}

void s8_region_add(S8Region *rgn, S8Rect r)
{
	int i;

	if (s8_rect_empty(r))
		return;
	for (i = 0; i < rgn->count; i++)
		if (s8_rect_contains(rgn->rects[i], r))
			return;
	s8_region_subtract(rgn, r);
	append(rgn, r);
}

void s8_region_clip(S8Region *rgn, S8Rect r)
{
	int i, n = 0;

	for (i = 0; i < rgn->count; i++) {
		S8Rect q = s8_rect_intersect(rgn->rects[i], r);

		if (!s8_rect_empty(q))
			rgn->rects[n++] = q;
	}
	rgn->count = n;
}

void s8_region_add_region(S8Region *rgn, const S8Region *other)
{
	int i;

	for (i = 0; i < other->count; i++)
		s8_region_add(rgn, other->rects[i]);
}

void s8_region_subtract_region(S8Region *rgn, const S8Region *other)
{
	int i;

	for (i = 0; i < other->count; i++)
		s8_region_subtract(rgn, other->rects[i]);
}

void s8_region_offset(S8Region *rgn, int dx, int dy)
{
	int i;

	for (i = 0; i < rgn->count; i++) {
		rgn->rects[i].x += dx;
		rgn->rects[i].y += dy;
	}
}

S8Rect s8_region_bounds(const S8Region *rgn)
{
	S8Rect box = s8_rect(0, 0, 0, 0);
	int i;

	for (i = 0; i < rgn->count; i++)
		box = s8_rect_union(box, rgn->rects[i]);
	return box;
}

int s8_region_has(const S8Region *rgn, int x, int y)
{
	int i;

	for (i = 0; i < rgn->count; i++)
		if (s8_rect_has(rgn->rects[i], x, y))
			return 1;
	return 0;
}
