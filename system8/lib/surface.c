/* SPDX-License-Identifier: GPL-2.0 */
/* Drawing into surfaces: rectangles, lines, patterns, pictures. */
#include <string.h>

#include "s8/gfx.h"

void s8_surface_init(S8Surface *s, uint8_t *pixels, int w, int h, int stride)
{
	s->pixels = pixels;
	s->w = w;
	s->h = h;
	s->stride = stride;
	s->clip = s8_rect(0, 0, w, h);
}

S8Rect s8_surface_bounds(const S8Surface *s)
{
	return s8_rect(0, 0, s->w, s->h);
}

S8Rect s8_clip(S8Surface *s, S8Rect r)
{
	S8Rect old = s->clip;

	s->clip = s8_rect_intersect(r, s8_surface_bounds(s));
	return old;
}

void s8_unclip(S8Surface *s)
{
	s->clip = s8_surface_bounds(s);
}

/*
 * Rows are filled and copied a long word at a time, wherever they start.
 * A 68030 does not mind where that is, and the care the C library takes
 * over it costs a slow machine several times as much: most of what the
 * window server does is copy rows.
 *
 * (The attribute keeps the compiler from recognising what these loops do
 * and calling the C library after all.)
 */
#define PLAIN_LOOPS __attribute__((optimize("no-tree-loop-distribute-patterns")))

PLAIN_LOOPS static void fill_row(uint8_t *d, int color, int n)
{
	uint32_t four = (uint8_t)color * 0x01010101u;

	for (; n >= 16; n -= 16, d += 16) {
		memcpy(d, &four, 4);
		memcpy(d + 4, &four, 4);
		memcpy(d + 8, &four, 4);
		memcpy(d + 12, &four, 4);
	}
	for (; n >= 4; n -= 4, d += 4)
		memcpy(d, &four, 4);
	for (; n > 0; n--)
		*d++ = color;
}

/* From one surface to another: the two may not be the same memory. */
PLAIN_LOOPS static void copy_row(uint8_t *d, const uint8_t *s, int n)
{
	uint32_t a, b, c, e;

	for (; n >= 16; n -= 16, d += 16, s += 16) {
		memcpy(&a, s, 4);
		memcpy(&b, s + 4, 4);
		memcpy(&c, s + 8, 4);
		memcpy(&e, s + 12, 4);
		memcpy(d, &a, 4);
		memcpy(d + 4, &b, 4);
		memcpy(d + 8, &c, 4);
		memcpy(d + 12, &e, 4);
	}
	for (; n >= 4; n -= 4, d += 4, s += 4) {
		memcpy(&a, s, 4);
		memcpy(d, &a, 4);
	}
	for (; n > 0; n--)
		*d++ = *s++;
}

void s8_fill(S8Surface *s, S8Rect r, int color)
{
	uint8_t *p;
	int y;

	r = s8_rect_intersect(r, s->clip);
	if (s8_rect_empty(r))
		return;
	p = s->pixels + r.y * s->stride + r.x;
	for (y = 0; y < r.h; y++, p += s->stride)
		fill_row(p, color, r.w);
}

void s8_hline(S8Surface *s, int x, int y, int w, int color)
{
	s8_fill(s, s8_rect(x, y, w, 1), color);
}

void s8_vline(S8Surface *s, int x, int y, int h, int color)
{
	s8_fill(s, s8_rect(x, y, 1, h), color);
}

void s8_pixel(S8Surface *s, int x, int y, int color)
{
	if (s8_rect_has(s->clip, x, y))
		s->pixels[y * s->stride + x] = color;
}

void s8_frame(S8Surface *s, S8Rect r, int color)
{
	if (s8_rect_empty(r))
		return;
	s8_hline(s, r.x, r.y, r.w, color);
	s8_hline(s, r.x, r.y + r.h - 1, r.w, color);
	s8_vline(s, r.x, r.y + 1, r.h - 2, color);
	s8_vline(s, r.x + r.w - 1, r.y + 1, r.h - 2, color);
}

void s8_line(S8Surface *s, int x0, int y0, int x1, int y1, int color)
{
	int dx = x1 > x0 ? x1 - x0 : x0 - x1;
	int dy = y1 > y0 ? y1 - y0 : y0 - y1;
	int sx = x0 < x1 ? 1 : -1;
	int sy = y0 < y1 ? 1 : -1;
	int err = dx - dy;

	for (;;) {
		s8_pixel(s, x0, y0, color);
		if (x0 == x1 && y0 == y1)
			break;
		if (2 * err > -dy) {
			err -= dy;
			x0 += sx;
		} else {
			err += dx;
			y0 += sy;
		}
	}
}

void s8_fill_pattern(S8Surface *s, S8Rect r, const S8Pattern *p)
{
	int x, y;

	r = s8_rect_intersect(r, s->clip);
	if (s8_rect_empty(r))
		return;
	for (y = r.y; y < r.y + r.h; y++) {
		const uint8_t *src = p->pixels + (y % p->h) * p->w;
		uint8_t *dst = s->pixels + y * s->stride + r.x;
		int at = r.x % p->w;

		for (x = 0; x < r.w; x++) {
			dst[x] = src[at];
			if (++at == p->w)
				at = 0;
		}
	}
}

void s8_fill_dither(S8Surface *s, S8Rect r, int color)
{
	int x, y;

	r = s8_rect_intersect(r, s->clip);
	for (y = r.y; y < r.y + r.h; y++) {
		uint8_t *dst = s->pixels + y * s->stride;

		for (x = r.x + ((r.x + y) & 1); x < r.x + r.w; x += 2)
			dst[x] = color;
	}
}

void s8_bevel(S8Surface *s, S8Rect r, int light, int dark)
{
	if (r.w < 2 || r.h < 2)
		return;
	/* The top-right and bottom-left corners belong to neither edge. */
	s8_hline(s, r.x, r.y, r.w - 1, light);
	s8_vline(s, r.x, r.y + 1, r.h - 2, light);
	s8_hline(s, r.x + 1, r.y + r.h - 1, r.w - 1, dark);
	s8_vline(s, r.x + r.w - 1, r.y + 1, r.h - 2, dark);
}

void s8_round_frame(S8Surface *s, S8Rect r, int color)
{
	if (r.w < 3 || r.h < 3) {
		s8_frame(s, r, color);
		return;
	}
	s8_hline(s, r.x + 1, r.y, r.w - 2, color);
	s8_hline(s, r.x + 1, r.y + r.h - 1, r.w - 2, color);
	s8_vline(s, r.x, r.y + 1, r.h - 2, color);
	s8_vline(s, r.x + r.w - 1, r.y + 1, r.h - 2, color);
}

void s8_round_fill(S8Surface *s, S8Rect r, int color)
{
	if (r.w < 3 || r.h < 3) {
		s8_fill(s, r, color);
		return;
	}
	s8_hline(s, r.x + 1, r.y, r.w - 2, color);
	s8_fill(s, s8_rect(r.x, r.y + 1, r.w, r.h - 2), color);
	s8_hline(s, r.x + 1, r.y + r.h - 1, r.w - 2, color);
}

void s8_remap(S8Surface *s, S8Rect r, const uint8_t table[256])
{
	int x, y;

	r = s8_rect_intersect(r, s->clip);
	for (y = r.y; y < r.y + r.h; y++) {
		uint8_t *dst = s->pixels + y * s->stride + r.x;

		for (x = 0; x < r.w; x++)
			dst[x] = table[dst[x]];
	}
}

void s8_swap_colors(S8Surface *s, S8Rect r, int a, int b)
{
	int x, y;

	r = s8_rect_intersect(r, s->clip);
	for (y = r.y; y < r.y + r.h; y++) {
		uint8_t *dst = s->pixels + y * s->stride + r.x;

		for (x = 0; x < r.w; x++) {
			if (dst[x] == a)
				dst[x] = b;
			else if (dst[x] == b)
				dst[x] = a;
		}
	}
}

void s8_blit(S8Surface *dst, int x, int y, const S8Surface *src, S8Rect from)
{
	S8Rect to, in;
	int row;

	/* Cut the source down to what it has, then the target to its clip,
	 * carrying each cut over to the other side. */
	in = s8_rect_intersect(from, s8_rect(0, 0, src->w, src->h));
	if (s8_rect_empty(in))
		return;
	x += in.x - from.x;
	y += in.y - from.y;
	to = s8_rect_intersect(s8_rect(x, y, in.w, in.h), dst->clip);
	if (s8_rect_empty(to))
		return;
	in.x += to.x - x;
	in.y += to.y - y;

	if (src->pixels == dst->pixels) {
		/* Within one surface the two may overlap: moving down, the
		 * last row goes first. */
		int down = in.y < to.y;

		for (row = down ? to.h - 1 : 0; row >= 0 && row < to.h;
		     row += down ? -1 : 1)
			memmove(dst->pixels + (to.y + row) * dst->stride + to.x,
				src->pixels + (in.y + row) * src->stride + in.x,
				to.w);
		return;
	}
	for (row = 0; row < to.h; row++)
		copy_row(dst->pixels + (to.y + row) * dst->stride + to.x,
			 src->pixels + (in.y + row) * src->stride + in.x, to.w);
}

/* color: the one color to draw in, or -1 for the icon's own. */
PLAIN_LOOPS static void draw_icon(S8Surface *s, int x, int y,
				  const S8Icon *icon, const uint8_t *table,
				  int color)
{
	S8Rect r = s8_rect_intersect(s8_rect(x, y, icon->w, icon->h), s->clip);
	int mask_stride = (icon->w + 7) / 8;
	int plain = color < 0 && !table;
	int ix, iy, end;

	for (iy = r.y - y; iy < r.y - y + r.h; iy++) {
		const uint8_t *mask = icon->mask + iy * mask_stride;
		const uint8_t *src = icon->pixels + iy * icon->w;
		uint8_t *dst = s->pixels + (y + iy) * s->stride + x;

		ix = r.x - x;
		end = ix + r.w;
		while (ix < end) {
			unsigned bits = mask[ix >> 3];

			/* Most of an icon is all there or not there at
			 * all: those parts go eight pixels at a time. */
			if (!(ix & 7) && ix + 8 <= end &&
			    (!bits || (bits == 0xFF && plain))) {
				if (bits) {
					uint32_t a, b;

					memcpy(&a, src + ix, 4);
					memcpy(&b, src + ix + 4, 4);
					memcpy(dst + ix, &a, 4);
					memcpy(dst + ix + 4, &b, 4);
				}
				ix += 8;
				continue;
			}
			if (bits & (0x80 >> (ix & 7)))
				dst[ix] = color >= 0 ? color :
					  table ? table[src[ix]] : src[ix];
			ix++;
		}
	}
}

void s8_icon(S8Surface *s, int x, int y, const S8Icon *icon)
{
	draw_icon(s, x, y, icon, 0, -1);
}

void s8_icon_remap(S8Surface *s, int x, int y, const S8Icon *icon,
		   const uint8_t table[256])
{
	draw_icon(s, x, y, icon, table, -1);
}

void s8_icon_shape(S8Surface *s, int x, int y, const S8Icon *icon, int color)
{
	draw_icon(s, x, y, icon, 0, color);
}

PLAIN_LOOPS void s8_icon_mono(S8Surface *s, int x, int y, const S8Icon *icon,
			      int invert)
{
	S8Rect r = s8_rect_intersect(s8_rect(x, y, icon->w, icon->h), s->clip);
	int stride = (icon->w + 7) / 8;
	uint8_t fg = invert ? S8_WHITE : S8_BLACK;
	uint8_t bg = invert ? S8_BLACK : S8_WHITE;
	int ix, iy, end;

	if (!icon->mono) {
		draw_icon(s, x, y, icon, 0, -1);
		return;
	}
	for (iy = r.y - y; iy < r.y - y + r.h; iy++) {
		const uint8_t *mask = icon->mask + iy * stride;
		const uint8_t *mono = icon->mono + iy * stride;
		uint8_t *dst = s->pixels + (y + iy) * s->stride + x;

		ix = r.x - x;
		end = ix + r.w;
		while (ix < end) {
			unsigned bits = mask[ix >> 3];

			if (!(ix & 7) && ix + 8 <= end && !bits) {
				ix += 8;
				continue;
			}
			if (bits & (0x80 >> (ix & 7))) {
				unsigned bit = mono[ix >> 3] &
					       (0x80 >> (ix & 7));

				dst[ix] = bit ? fg : bg;
			}
			ix++;
		}
	}
}
