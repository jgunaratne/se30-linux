/* SPDX-License-Identifier: GPL-2.0 */
/* Pictures of one bit a pixel, and what is painted on them: see bitmap.h. */
#include <stdlib.h>
#include <string.h>

#include "bitmap.h"

/*
 * The patterns, in the order the window shows them: white and black, the
 * grays between, lines every which way, and then whatever else eight by
 * eight has room for.
 */
const Pattern patterns[PATTERN_COUNT] = {
	{ { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 } },	/* white */
	{ { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF } },	/* black */
	{ { 0x7F, 0xFF, 0xF7, 0xFF, 0x7F, 0xFF, 0xF7, 0xFF } },	/* grays, */
	{ { 0x77, 0xFF, 0xDD, 0xFF, 0x77, 0xFF, 0xDD, 0xFF } },	/* dark to */
	{ { 0x77, 0xDD, 0x77, 0xDD, 0x77, 0xDD, 0x77, 0xDD } },	/* light */
	{ { 0xAA, 0x55, 0xAA, 0x55, 0xAA, 0x55, 0xAA, 0x55 } },
	{ { 0x88, 0x22, 0x88, 0x22, 0x88, 0x22, 0x88, 0x22 } },
	{ { 0x88, 0x00, 0x22, 0x00, 0x88, 0x00, 0x22, 0x00 } },
	{ { 0x80, 0x00, 0x08, 0x00, 0x80, 0x00, 0x08, 0x00 } },
	{ { 0x80, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00 } },
	{ { 0xFF, 0x00, 0xFF, 0x00, 0xFF, 0x00, 0xFF, 0x00 } }, /* stripes */
	{ { 0xFF, 0x00, 0x00, 0x00, 0xFF, 0x00, 0x00, 0x00 } },
	{ { 0x88, 0x55, 0x22, 0x00, 0x88, 0x55, 0x22, 0x00 } },	/* zigzags */
	{ { 0xAA, 0xAA, 0xAA, 0xAA, 0xAA, 0xAA, 0xAA, 0xAA } },	/* lines down */
	{ { 0x88, 0x88, 0x88, 0x88, 0x88, 0x88, 0x88, 0x88 } },
	{ { 0x22, 0x44, 0x88, 0x88, 0x44, 0x22, 0x11, 0x11 } },	/* waves */
	{ { 0x11, 0x22, 0x44, 0x88, 0x11, 0x22, 0x44, 0x88 } },	/* slanting */
	{ { 0x88, 0x44, 0x22, 0x11, 0x88, 0x44, 0x22, 0x11 } },
	{ { 0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80 } },
	{ { 0x80, 0x40, 0x20, 0x10, 0x08, 0x04, 0x02, 0x01 } },
	{ { 0x07, 0x0E, 0x1C, 0x38, 0x70, 0xE0, 0xC1, 0x83 } },
	{ { 0xE0, 0x70, 0x38, 0x1C, 0x0E, 0x07, 0x83, 0xC1 } },
	{ { 0xFF, 0x88, 0x88, 0x88, 0xFF, 0x88, 0x88, 0x88 } },	/* squares */
	{ { 0xFF, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80 } },
	{ { 0x81, 0x42, 0x24, 0x18, 0x18, 0x24, 0x42, 0x81 } },	/* netting */
	{ { 0x44, 0xAA, 0x11, 0xAA, 0x44, 0xAA, 0x11, 0xAA } },
	{ { 0xFF, 0x80, 0x80, 0x80, 0xFF, 0x08, 0x08, 0x08 } },	/* bricks */
	{ { 0xFA, 0x0A, 0xFA, 0x0A, 0xAF, 0xA0, 0xAF, 0xA0 } },	/* basket */
	{ { 0xF0, 0xF0, 0xF0, 0xF0, 0x0F, 0x0F, 0x0F, 0x0F } },	/* checks */
	{ { 0xCC, 0xCC, 0x33, 0x33, 0xCC, 0xCC, 0x33, 0x33 } },
	{ { 0xFF, 0xFF, 0x00, 0x00, 0xFF, 0xFF, 0x00, 0x00 } },	/* stripes */
	{ { 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC } },
	{ { 0xCC, 0xCC, 0x00, 0x00, 0xCC, 0xCC, 0x00, 0x00 } },	/* dots */
	{ { 0x60, 0x60, 0x00, 0x00, 0x06, 0x06, 0x00, 0x00 } },
	{ { 0x3C, 0x42, 0x81, 0x81, 0x81, 0x81, 0x42, 0x3C } },	/* rings */
	{ { 0x10, 0x28, 0x44, 0x82, 0x44, 0x28, 0x10, 0x00 } },	/* diamonds */
	{ { 0x00, 0x7E, 0x42, 0x42, 0x42, 0x42, 0x7E, 0x00 } },	/* tiles */
	{ { 0x82, 0x10, 0x44, 0x01, 0x28, 0x80, 0x04, 0x50 } },	/* specks */
};

#define BLACK	(&patterns[PAT_BLACK])

int bm_init(Bitmap *b, int w, int h)
{
	b->w = w;
	b->h = h;
	b->stride = (w + 7) / 8;
	/* A byte to spare: reading eight bits that begin in the middle of
	 * the last byte looks at the one after. */
	b->bits = calloc(1, (size_t)b->stride * h + 1);
	return b->bits ? 0 : -1;
}

void bm_free(Bitmap *b)
{
	free(b->bits);
	memset(b, 0, sizeof(*b));
}

void bm_copy(Bitmap *dst, const Bitmap *src)
{
	memcpy(dst->bits, src->bits, (size_t)src->stride * src->h);
}

/* Whole bytes: up to seven pixels either side of r come along, which is
 * as well when the two are the same there, and they are. */
void bm_copy_rect(Bitmap *dst, const Bitmap *src, S8Rect r)
{
	int from, bytes, y;

	r = s8_rect_intersect(r, s8_rect(0, 0, src->w, src->h));
	if (s8_rect_empty(r))
		return;
	from = r.x >> 3;
	bytes = ((r.x + r.w - 1) >> 3) - from + 1;
	for (y = r.y; y < r.y + r.h; y++)
		memcpy(dst->bits + y * dst->stride + from,
		       src->bits + y * src->stride + from, bytes);
}

int bm_same(const Bitmap *a, const Bitmap *b)
{
	return a->w == b->w && a->h == b->h &&
	       !memcmp(a->bits, b->bits, (size_t)a->stride * a->h);
}

/* ---- painting ---- */

void bm_span(Bitmap *b, int y, int x0, int x1, const Pattern *p)
{
	uint8_t tile, first, last, *row;
	int a, z;

	if (y < 0 || y >= b->h)
		return;
	if (x0 < 0)
		x0 = 0;
	if (x1 > b->w)
		x1 = b->w;
	if (x0 >= x1)
		return;
	tile = p->rows[y & 7];
	row = b->bits + y * b->stride;
	a = x0 >> 3;
	z = (x1 - 1) >> 3;
	first = 0xFF >> (x0 & 7);
	last = 0xFF << (7 - ((x1 - 1) & 7));
	if (a == z) {
		first &= last;
		row[a] = (row[a] & ~first) | (tile & first);
		return;
	}
	row[a] = (row[a] & ~first) | (tile & first);
	memset(row + a + 1, tile, z - a - 1);
	row[z] = (row[z] & ~last) | (tile & last);
}

void bm_fill_rect(Bitmap *b, S8Rect r, const Pattern *p)
{
	int y;

	for (y = r.y; y < r.y + r.h; y++)
		bm_span(b, y, r.x, r.x + r.w, p);
}

void bm_invert_rect(Bitmap *b, S8Rect r)
{
	Bitmap shape = { r.w, r.h, 0, 0 };

	if (!s8_rect_empty(r))
		bm_blit(b, r.x, r.y, 0, &shape, BM_INVERT);
}

void bm_line(Bitmap *b, int x0, int y0, int x1, int y1, int pen,
	     const Pattern *p)
{
	int dx = abs(x1 - x0), dy = abs(y1 - y0);
	int sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1;
	int err = dx - dy, i;

	for (;;) {
		int twice = 2 * err;

		for (i = 0; i < pen; i++)
			bm_span(b, y0 + i, x0, x0 + pen, p);
		if (x0 == x1 && y0 == y1)
			break;
		if (twice > -dy) {
			err -= dy;
			x0 += sx;
		}
		if (twice < dx) {
			err += dx;
			y0 += sy;
		}
	}
}

void bm_rect(Bitmap *b, S8Rect r, int pen, const Pattern *fill)
{
	if (s8_rect_empty(r))
		return;
	if (fill)
		bm_fill_rect(b, r, fill);
	if (!pen)
		return;
	if (2 * pen >= r.w || 2 * pen >= r.h) {
		bm_fill_rect(b, r, BLACK);
		return;
	}
	bm_fill_rect(b, s8_rect(r.x, r.y, r.w, pen), BLACK);
	bm_fill_rect(b, s8_rect(r.x, r.y + r.h - pen, r.w, pen), BLACK);
	bm_fill_rect(b, s8_rect(r.x, r.y, pen, r.h), BLACK);
	bm_fill_rect(b, s8_rect(r.x + r.w - pen, r.y, pen, r.h), BLACK);
}

/* The largest whole number whose square is no more than n. */
static long long root(long long n)
{
	long long r = 0, bit = 1LL << 40;

	if (n <= 0)
		return 0;
	while (bit > n)
		bit >>= 2;
	while (bit) {
		if (n >= r + bit) {
			n -= r + bit;
			r = (r >> 1) + bit;
		} else {
			r >>= 1;
		}
		bit >>= 2;
	}
	return r;
}

/*
 * The part of row j that is inside an oval w wide and h high: from *x0 up
 * to, not including, *x1; the two come out the same where there is no such
 * row. A pixel is inside if its middle is: but an oval touches all four
 * sides of its box however thin it is, so its top and bottom rows are not
 * left empty, and the rows beside its middle go right across.
 */
static void oval_row(int w, int h, int j, int *x0, int *x1)
{
	long long dy = 2 * j + 1 - h, limit, m;

	*x0 = *x1 = 0;
	if (w <= 0 || h <= 0 || j < 0 || j >= h)
		return;
	limit = (long long)w * w * ((long long)h * h - dy * dy) /
		((long long)h * h);
	m = dy >= -1 && dy <= 1 ? w : root(limit);
	if (m > w)
		m = w;
	*x0 = (w - m) / 2;
	*x1 = (w - 1 + m) / 2 + 1;
	if (*x1 > w)
		*x1 = w;
	/* The middle pixel, or the middle two. */
	if (*x1 - *x0 < 2 - (w & 1)) {
		*x0 = (w - 1) / 2;
		*x1 = w / 2 + 1;
	}
}

/* A shape given by where each of its rows begins and ends, and the same
 * for the shape that an outline leaves inside it. */
typedef void (*RowFn)(int w, int h, int j, int *x0, int *x1);

static void shape(Bitmap *b, S8Rect r, int pen, const Pattern *fill,
		  RowFn outer, RowFn inner)
{
	int j;

	for (j = 0; j < r.h; j++) {
		int a, z, c = 0, d = 0;

		outer(r.w, r.h, j, &a, &z);
		if (a >= z)
			continue;
		if (fill)
			bm_span(b, r.y + j, r.x + a, r.x + z, fill);
		if (!pen)
			continue;
		if (r.w > 2 * pen && r.h > 2 * pen)
			inner(r.w - 2 * pen, r.h - 2 * pen, j - pen, &c, &d);
		if (c >= d) {
			bm_span(b, r.y + j, r.x + a, r.x + z, BLACK);
		} else {
			bm_span(b, r.y + j, r.x + a, r.x + pen + c, BLACK);
			bm_span(b, r.y + j, r.x + pen + d, r.x + z, BLACK);
		}
	}
}

void bm_oval(Bitmap *b, S8Rect r, int pen, const Pattern *fill)
{
	shape(b, r, pen, fill, oval_row, oval_row);
}

#define CORNER	8	/* how far round a rounded corner goes */

/* A row of a rectangle whose corners are quarters of an oval. */
static void round_row(int w, int h, int j, int *x0, int *x1)
{
	int rad = CORNER, a = 0, z = 0;

	*x0 = *x1 = 0;
	if (w <= 0 || h <= 0 || j < 0 || j >= h)
		return;
	if (rad > w / 2)
		rad = w / 2;
	if (rad > h / 2)
		rad = h / 2;
	if (rad > 0 && j < rad)
		oval_row(2 * rad, 2 * rad, j, &a, &z);
	else if (rad > 0 && j >= h - rad)
		oval_row(2 * rad, 2 * rad, j - (h - 2 * rad), &a, &z);
	*x0 = a;
	*x1 = w - a;
}

void bm_round_rect(Bitmap *b, S8Rect r, int pen, const Pattern *fill)
{
	shape(b, r, pen, fill, round_row, round_row);
}

void bm_polygon(Bitmap *b, const Point *points, int count, const Pattern *p)
{
	int *xs, top, bottom, y, i, j, n;

	if (count < 3)
		return;
	xs = malloc(count * sizeof(*xs));
	if (!xs)
		return;
	top = bottom = points[0].y;
	for (i = 1; i < count; i++) {
		if (points[i].y < top)
			top = points[i].y;
		if (points[i].y > bottom)
			bottom = points[i].y;
	}
	if (top < 0)
		top = 0;
	if (bottom >= b->h)
		bottom = b->h - 1;
	for (y = top; y <= bottom; y++) {
		/* Where the sides cross this row, in 256ths of a pixel:
		 * a side counts for the rows from its upper end down to,
		 * but not including, its lower. */
		n = 0;
		for (i = 0; i < count; i++) {
			Point a = points[i], c = points[(i + 1) % count];

			if ((a.y <= y) == (c.y <= y))
				continue;
			xs[n++] = a.x * 256 + (y - a.y) * (c.x - a.x) * 256 /
						      (c.y - a.y);
		}
		for (i = 1; i < n; i++) {
			int x = xs[i];

			for (j = i; j > 0 && xs[j - 1] > x; j--)
				xs[j] = xs[j - 1];
			xs[j] = x;
		}
		/* Inside between the first crossing and the second, the
		 * third and the fourth, and so on. */
		for (i = 0; i + 1 < n; i += 2)
			bm_span(b, y, (xs[i] + 255) >> 8,
				(xs[i + 1] + 255) >> 8, p);
	}
	free(xs);
}

/* ---- pouring ---- */

typedef struct {
	const Bitmap *b;
	Bitmap seen;		/* what has been reached so far */
	int want;		/* the color being poured over */
	Point *stack;
	int top, room;
} Flood;

/* Which of the eight pixels of a byte can still be poured on. */
static unsigned open_bits(const Flood *f, int y, int byte)
{
	unsigned v = f->b->bits[y * f->b->stride + byte];
	unsigned open = ~(v ^ (f->want ? 0xFF : 0)) &
			~f->seen.bits[y * f->seen.stride + byte] & 0xFF;

	/* Past the right edge there is nothing. */
	if (byte == f->b->stride - 1 && (f->b->w & 7))
		open &= 0xFF << (8 - (f->b->w & 7));
	return open;
}

static int is_open(const Flood *f, int x, int y)
{
	return open_bits(f, y, x >> 3) & (0x80 >> (x & 7));
}

static void push(Flood *f, int x, int y)
{
	if (f->top == f->room) {
		int room = f->room * 2;
		Point *stack = realloc(f->stack, room * sizeof(*stack));

		if (!stack)
			return;		/* what is left stays unpainted */
		f->stack = stack;
		f->room = room;
	}
	f->stack[f->top].x = x;
	f->stack[f->top].y = y;
	f->top++;
}

/*
 * A row at a time: from each place that can be reached, as far left and
 * right as the color goes, and then every stretch of it in the rows above
 * and below is a place to go on from. Whole bytes of the color are taken
 * at a stride, which is most of a picture that is mostly empty.
 */
S8Rect bm_flood(Bitmap *b, int x, int y, const Pattern *p)
{
	Flood f = { b };
	int x0 = b->w, y0 = b->h, x1 = -1, y1 = -1, row, i;

	if (x < 0 || y < 0 || x >= b->w || y >= b->h)
		return s8_rect(0, 0, 0, 0);
	f.want = bm_get(b, x, y);
	f.room = 256;
	f.stack = malloc(f.room * sizeof(*f.stack));
	if (!f.stack || bm_init(&f.seen, b->w, b->h)) {
		free(f.stack);
		return s8_rect(0, 0, 0, 0);
	}
	push(&f, x, y);
	while (f.top) {
		Point at = f.stack[--f.top];
		int l = at.x, r = at.x, side;

		if (!is_open(&f, at.x, at.y))
			continue;
		while (l > 0) {
			if (!(l & 7) && l >= 8 &&
			    open_bits(&f, at.y, (l >> 3) - 1) == 0xFF)
				l -= 8;
			else if (is_open(&f, l - 1, at.y))
				l--;
			else
				break;
		}
		while (r + 1 < b->w) {
			if (!((r + 1) & 7) && r + 9 <= b->w &&
			    open_bits(&f, at.y, (r + 1) >> 3) == 0xFF)
				r += 8;
			else if (is_open(&f, r + 1, at.y))
				r++;
			else
				break;
		}
		bm_span(&f.seen, at.y, l, r + 1, BLACK);
		if (l < x0)
			x0 = l;
		if (r > x1)
			x1 = r;
		if (at.y < y0)
			y0 = at.y;
		if (at.y > y1)
			y1 = at.y;
		for (side = -1; side <= 1; side += 2) {
			int ny = at.y + side, inside = 0, n = l;

			if (ny < 0 || ny >= b->h)
				continue;
			while (n <= r) {
				unsigned bits = open_bits(&f, ny, n >> 3);
				int open;

				if (!(n & 7) && n + 7 <= r &&
				    (bits == 0xFF || !bits)) {
					if (bits && !inside)
						push(&f, n, ny);
					inside = bits != 0;
					n += 8;
					continue;
				}
				open = bits & (0x80 >> (n & 7));
				if (open && !inside)
					push(&f, n, ny);
				inside = open != 0;
				n++;
			}
		}
	}
	for (row = y0; row <= y1; row++) {
		uint8_t tile = p->rows[row & 7];
		uint8_t *d = b->bits + row * b->stride;
		const uint8_t *m = f.seen.bits + row * f.seen.stride;

		for (i = x0 >> 3; i <= x1 >> 3; i++)
			d[i] = (d[i] & ~m[i]) | (tile & m[i]);
	}
	free(f.stack);
	bm_free(&f.seen);
	if (x1 < x0)
		return s8_rect(0, 0, 0, 0);
	return s8_rect(x0, y0, x1 - x0 + 1, y1 - y0 + 1);
}

/* ---- moving parts of pictures about ---- */

/* The eight bits of a row that begin at bit x, wherever in a byte that
 * falls. Past the end of the row they are whatever is there. */
static inline unsigned bits_at(const uint8_t *row, int x)
{
	const uint8_t *p = row + (x >> 3);

	return ((p[0] << 8 | p[1]) >> (8 - (x & 7))) & 0xFF;
}

void bm_blit(Bitmap *dst, int x, int y, const Bitmap *src, const Bitmap *mask,
	     int mode)
{
	const Bitmap *size = src ? src : mask;
	int w = size->w, h = size->h, sx = 0, sy = 0, row;

	/* The part of it that lands on dst. */
	if (x < 0) {
		sx = -x;
		w += x;
		x = 0;
	}
	if (y < 0) {
		sy = -y;
		h += y;
		y = 0;
	}
	if (x + w > dst->w)
		w = dst->w - x;
	if (y + h > dst->h)
		h = dst->h - y;
	if (w <= 0 || h <= 0)
		return;
	for (row = 0; row < h; row++) {
		uint8_t *d = dst->bits + (y + row) * dst->stride;
		const uint8_t *s = src && src->bits ?
			src->bits + (sy + row) * src->stride : 0;
		const uint8_t *m = mask && mask->bits ?
			mask->bits + (sy + row) * mask->stride : 0;
		int at = x, from = sx, left = w;

		/* As many bits at a time as there are to the end of the
		 * byte of dst they go in: eight, but for the ends. */
		while (left > 0) {
			int shift = at & 7;
			int n = 8 - shift < left ? 8 - shift : left;
			unsigned keep = (0xFF << (8 - n)) & 0xFF;
			unsigned sbits = (s ? bits_at(s, from) & keep : 0) >>
					 shift;
			unsigned mbits = (m ? bits_at(m, from) & keep : keep) >>
					 shift;
			uint8_t *to = &d[at >> 3];

			switch (mode) {
			case BM_COPY:
				*to = (*to & ~mbits) | (sbits & mbits);
				break;
			case BM_ERASE:
				*to &= ~mbits;
				break;
			case BM_OR:
				*to |= sbits & mbits;
				break;
			case BM_INVERT:
				*to ^= mbits;
				break;
			}
			at += n;
			from += n;
			left -= n;
		}
	}
}

void bm_flip(Bitmap *b, int vertical)
{
	int x, y;

	if (vertical) {
		uint8_t *tmp = malloc(b->stride);

		for (y = 0; tmp && y < b->h / 2; y++) {
			uint8_t *top = b->bits + y * b->stride;
			uint8_t *low = b->bits + (b->h - 1 - y) * b->stride;

			memcpy(tmp, top, b->stride);
			memcpy(top, low, b->stride);
			memcpy(low, tmp, b->stride);
		}
		free(tmp);
		return;
	}
	for (y = 0; y < b->h; y++) {
		for (x = 0; x < b->w / 2; x++) {
			int left = bm_get(b, x, y);
			int right = bm_get(b, b->w - 1 - x, y);

			if (left != right) {
				bm_put(b, x, y, right);
				bm_put(b, b->w - 1 - x, y, left);
			}
		}
	}
}

int bm_rotate(Bitmap *b)
{
	Bitmap turned;
	int x, y;

	if (bm_init(&turned, b->h, b->w))
		return -1;
	for (y = 0; y < b->h; y++)
		for (x = 0; x < b->w; x++)
			if (bm_get(b, x, y))
				bm_put(&turned, b->h - 1 - y, x, 1);
	free(b->bits);
	*b = turned;
	return 0;
}

S8Rect bm_bounds(const Bitmap *b)
{
	int x0 = b->w, y0 = b->h, x1 = -1, y1 = -1, x, y;

	for (y = 0; y < b->h; y++) {
		for (x = 0; x < b->w; x++) {
			/* Eight white pixels at a time, where they are. */
			if (!(x & 7) && x + 8 <= b->w &&
			    !b->bits[y * b->stride + (x >> 3)]) {
				x += 7;
				continue;
			}
			if (!bm_get(b, x, y))
				continue;
			if (x < x0)
				x0 = x;
			if (x > x1)
				x1 = x;
			if (y < y0)
				y0 = y;
			y1 = y;
		}
	}
	if (x1 < 0)
		return s8_rect(0, 0, 0, 0);
	return s8_rect(x0, y0, x1 - x0 + 1, y1 - y0 + 1);
}

void bm_tighten(Bitmap *mask, const Bitmap *part)
{
	Bitmap out;	/* white, inside the loop, and joined to its edge */
	int changed = 1, x, y;

	if (bm_init(&out, mask->w, mask->h))
		return;
#define LOOSE(x, y)	(bm_get(mask, x, y) && !bm_get(part, x, y))
	for (y = 0; y < mask->h; y++)
		for (x = 0; x < mask->w; x++)
			if (LOOSE(x, y) &&
			    (!bm_get(mask, x - 1, y) ||
			     !bm_get(mask, x + 1, y) ||
			     !bm_get(mask, x, y - 1) ||
			     !bm_get(mask, x, y + 1)))
				bm_put(&out, x, y, 1);
	/* It spreads through the white a sweep at a time, down and to the
	 * right and then up and to the left, until a sweep adds nothing. */
	while (changed) {
		changed = 0;
		for (y = 0; y < mask->h; y++) {
			for (x = 0; x < mask->w; x++) {
				if (bm_get(&out, x, y) || !LOOSE(x, y) ||
				    !(bm_get(&out, x - 1, y) ||
				      bm_get(&out, x, y - 1)))
					continue;
				bm_put(&out, x, y, 1);
				changed = 1;
			}
		}
		for (y = mask->h - 1; y >= 0; y--) {
			for (x = mask->w - 1; x >= 0; x--) {
				if (bm_get(&out, x, y) || !LOOSE(x, y) ||
				    !(bm_get(&out, x + 1, y) ||
				      bm_get(&out, x, y + 1)))
					continue;
				bm_put(&out, x, y, 1);
				changed = 1;
			}
		}
	}
#undef LOOSE
	bm_blit(mask, 0, 0, 0, &out, BM_ERASE);
	bm_free(&out);
}
