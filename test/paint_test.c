// SPDX-License-Identifier: GPL-2.0
/*
 * Unit test for the pictures Paint paints on (system8/apps/paint/bitmap.c)
 * and for its files (file.c). Runs on the build machine, with no window
 * server:
 *
 *     test/unit.sh
 *
 * bitmap.c works on eight pixels at a time wherever it can. Here the same
 * things are done to a second picture one pixel at a time, the slow and
 * obvious way, at places and sizes picked at random, and the two have to
 * come out alike. Shapes that are worked out rather than looked up (ovals,
 * lines, polygons) are checked for what must be so of them: that they stay
 * inside their box and reach its edges, are the same on both sides, have
 * no holes. Then pictures are written out and read back, and the reader is
 * fed files with mistakes in them, which it has to survive.
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../system8/apps/paint/bitmap.h"

#define W	70		/* odd sizes: no edge falls on a whole byte */
#define H	45

static int failures;
static const char *doing = "";

static void fail(const char *format, ...)
{
	va_list args;

	if (++failures > 20)
		return;
	printf("FAIL paint, %s: ", doing);
	va_start(args, format);
	vprintf(format, args);
	va_end(args);
	printf("\n");
}

static unsigned seed = 4321;

static int pick(int below)
{
	seed = seed * 1103515245u + 12345u;
	return (int)(seed >> 8) % below;
}

/* ---- the obvious picture: a byte for each pixel ---- */

typedef struct {
	int w, h;
	uint8_t px[128][128];	/* [y][x] */
} Slow;

static int slow_get(const Slow *s, int x, int y)
{
	return x >= 0 && y >= 0 && x < s->w && y < s->h ? s->px[y][x] : 0;
}

static void slow_put(Slow *s, int x, int y, int black)
{
	if (x >= 0 && y >= 0 && x < s->w && y < s->h)
		s->px[y][x] = black;
}

static void compare(const Bitmap *b, const Slow *s, const char *what)
{
	int x, y;

	if (b->w != s->w || b->h != s->h) {
		fail("%s: it is %d by %d, not %d by %d", what, b->w, b->h,
		     s->w, s->h);
		return;
	}
	for (y = 0; y < s->h; y++) {
		for (x = 0; x < s->w; x++) {
			if (bm_get(b, x, y) == s->px[y][x])
				continue;
			fail("%s: the pixel at %d,%d is %s", what, x, y,
			     s->px[y][x] ? "white" : "black");
			return;
		}
	}
	/* And nothing has been written past the end of a row. */
	for (y = 0; y < b->h; y++) {
		uint8_t last = b->bits[y * b->stride + b->stride - 1];

		if ((b->w & 7) && (last & (0xFF >> (b->w & 7))))
			fail("%s: row %d has ink beyond its last pixel", what,
			     y);
	}
}

/* Both pictures filled with the same noise. */
static void noise(Bitmap *b, Slow *s, int w, int h)
{
	int x, y;

	bm_free(b);
	bm_init(b, w, h);
	memset(s, 0, sizeof(*s));
	s->w = w;
	s->h = h;
	for (y = 0; y < h; y++) {
		for (x = 0; x < w; x++) {
			int black = pick(3) == 0;

			bm_put(b, x, y, black);
			s->px[y][x] = black;
		}
	}
}

/* A rectangle that may hang over any edge, or miss altogether. */
static S8Rect any_rect(void)
{
	return s8_rect(pick(W + 30) - 15, pick(H + 30) - 15, pick(50),
		       pick(40));
}

/* ---- the tests ---- */

static void rectangles(void)
{
	Bitmap b = { 0 };
	static Slow s;
	int round, x, y;

	doing = "rectangles";
	for (round = 0; round < 3000 && failures < 10; round++) {
		const Pattern *p = &patterns[pick(PATTERN_COUNT)];
		S8Rect r = any_rect();
		int pen = pick(4), what = pick(4);

		if (round % 50 == 0)
			noise(&b, &s, W, H);
		if (what == 0) {
			bm_fill_rect(&b, r, p);
			for (y = r.y; y < r.y + r.h; y++)
				for (x = r.x; x < r.x + r.w; x++)
					slow_put(&s, x, y, pat_bit(p, x, y));
			compare(&b, &s, "filled with a pattern");
		} else if (what == 1) {
			bm_invert_rect(&b, r);
			for (y = r.y; y < r.y + r.h; y++)
				for (x = r.x; x < r.x + r.w; x++)
					slow_put(&s, x, y, !slow_get(&s, x, y));
			compare(&b, &s, "turned over");
		} else if (what == 2) {
			/* Outlined inside its edge, over a filling. */
			int fill = pick(2);

			bm_rect(&b, r, pen, fill ? p : 0);
			for (y = r.y; y < r.y + r.h; y++) {
				for (x = r.x; x < r.x + r.w; x++) {
					int edge = x - r.x < pen ||
						   y - r.y < pen ||
						   r.x + r.w - 1 - x < pen ||
						   r.y + r.h - 1 - y < pen;

					if (pen && edge)
						slow_put(&s, x, y, 1);
					else if (fill)
						slow_put(&s, x, y,
							 pat_bit(p, x, y));
				}
			}
			compare(&b, &s, "framed");
		} else {
			/* A line straight across or straight down, with a
			 * square pen hung from it by its corner. */
			int across = pick(2), n = pick(40);
			int x1 = r.x + (across ? n : 0);
			int y1 = r.y + (across ? 0 : n);

			pen++;
			if (pick(2))
				bm_line(&b, r.x, r.y, x1, y1, pen, p);
			else
				bm_line(&b, x1, y1, r.x, r.y, pen, p);
			for (y = r.y; y < y1 + pen; y++)
				for (x = r.x; x < x1 + pen; x++)
					slow_put(&s, x, y, pat_bit(p, x, y));
			compare(&b, &s, "a straight line");
		}
	}
	bm_free(&b);
}

static void moving(void)
{
	Bitmap b = { 0 }, src = { 0 }, mask = { 0 };
	static Slow s, ssrc, smask;
	static const char *const names[] = {
		"copied onto", "erased under", "painted onto",
		"turned over under",
	};
	int round, x, y;

	doing = "moving pieces about";
	for (round = 0; round < 3000 && failures < 10; round++) {
		int w = 1 + pick(40), h = 1 + pick(30);
		int at_x = pick(W + 40) - 30, at_y = pick(H + 30) - 20;
		int mode = pick(4), masked = pick(2);

		if (round % 20 == 0)
			noise(&b, &s, W, H);
		noise(&src, &ssrc, w, h);
		noise(&mask, &smask, w, h);
		bm_blit(&b, at_x, at_y, mode == BM_COPY || mode == BM_OR ||
			!masked ? &src : 0, masked ? &mask : 0, mode);
		for (y = 0; y < h; y++) {
			for (x = 0; x < w; x++) {
				int was = slow_get(&s, at_x + x, at_y + y);
				int from = ssrc.px[y][x];

				if (masked && !smask.px[y][x])
					continue;
				slow_put(&s, at_x + x, at_y + y,
					 mode == BM_COPY ? from :
					 mode == BM_ERASE ? 0 :
					 mode == BM_OR ? was | from : !was);
			}
		}
		compare(&b, &s, names[mode]);
	}

	doing = "copying a part";
	for (round = 0; round < 500 && failures < 10; round++) {
		S8Rect r = any_rect();

		noise(&b, &s, W, H);
		noise(&src, &ssrc, W, H);
		bm_copy_rect(&b, &src, r);
		/* In whole bytes: up to seven pixels either side come
		 * along, which those who use it count on being the same
		 * in both. */
		r = s8_rect_intersect(r, s8_rect(0, 0, W, H));
		for (y = r.y; y < r.y + r.h; y++)
			for (x = r.x & ~7;
			     r.w && x <= ((r.x + r.w - 1) | 7); x++)
				slow_put(&s, x, y, slow_get(&ssrc, x, y));
		compare(&b, &s, "the part");
	}

	doing = "turning";
	for (round = 0; round < 300 && failures < 10; round++) {
		int w = 1 + pick(60), h = 1 + pick(40);
		S8Rect box, want = { 0, 0, 0, 0 };
		int x0 = w, y0 = h, x1 = -1, y1 = -1;

		noise(&b, &s, w, h);
		/* Mostly white, so that the black has edges to find. */
		bm_fill_rect(&b, s8_rect(0, 0, pick(w), h),
			     &patterns[PAT_WHITE]);
		bm_fill_rect(&b, s8_rect(0, 0, w, pick(h)),
			     &patterns[PAT_WHITE]);
		for (y = 0; y < h; y++) {
			for (x = 0; x < w; x++) {
				s.px[y][x] = bm_get(&b, x, y);
				if (!s.px[y][x])
					continue;
				x0 = x < x0 ? x : x0;
				y0 = y < y0 ? y : y0;
				x1 = x > x1 ? x : x1;
				y1 = y > y1 ? y : y1;
			}
		}
		if (x1 >= 0)
			want = s8_rect(x0, y0, x1 - x0 + 1, y1 - y0 + 1);
		box = bm_bounds(&b);
		if (box.x != want.x || box.y != want.y || box.w != want.w ||
		    box.h != want.h)
			fail("the black is said to be in %d,%d %dx%d, and is "
			     "in %d,%d %dx%d", box.x, box.y, box.w, box.h,
			     want.x, want.y, want.w, want.h);
		ssrc = s;
		if (round % 3 == 0) {
			bm_flip(&b, 0);
			for (y = 0; y < h; y++)
				for (x = 0; x < w; x++)
					s.px[y][x] = ssrc.px[y][w - 1 - x];
			compare(&b, &s, "flipped side to side");
		} else if (round % 3 == 1) {
			bm_flip(&b, 1);
			for (y = 0; y < h; y++)
				for (x = 0; x < w; x++)
					s.px[y][x] = ssrc.px[h - 1 - y][x];
			compare(&b, &s, "flipped top to bottom");
		} else {
			/* A quarter turn clockwise: the top row becomes
			 * the right-hand column. */
			if (bm_rotate(&b))
				fail("could not turn");
			memset(&s, 0, sizeof(s));
			s.w = h;
			s.h = w;
			for (y = 0; y < h; y++)
				for (x = 0; x < w; x++)
					s.px[x][h - 1 - y] = ssrc.px[y][x];
			compare(&b, &s, "turned a quarter");
		}
	}
	bm_free(&b);
	bm_free(&src);
	bm_free(&mask);
}

/* Everything of one color that can be reached from a place, found the
 * slow way: marks it in seen. */
static void reach(const Slow *s, int x, int y, uint8_t seen[128][128])
{
	static int stack[128 * 128][2];
	int color = slow_get(s, x, y), n = 0;

	stack[n][0] = x;
	stack[n++][1] = y;
	seen[y][x] = 1;
	while (n) {
		static const int step[4][2] = {
			{ 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 },
		};
		int i;

		n--;
		x = stack[n][0];
		y = stack[n][1];
		for (i = 0; i < 4; i++) {
			int nx = x + step[i][0], ny = y + step[i][1];

			if (nx < 0 || ny < 0 || nx >= s->w || ny >= s->h ||
			    seen[ny][nx] || s->px[ny][nx] != color)
				continue;
			seen[ny][nx] = 1;
			stack[n][0] = nx;
			stack[n++][1] = ny;
		}
	}
}

static void pouring(void)
{
	Bitmap b = { 0 }, part = { 0 };
	static Slow s, was, spart, open;
	static uint8_t seen[128][128];
	int round, x, y;

	doing = "pouring";
	for (round = 0; round < 600 && failures < 10; round++) {
		const Pattern *p = &patterns[pick(PATTERN_COUNT)];
		int at_x = pick(W), at_y = pick(H);
		S8Rect changed;

		noise(&b, &s, W, H);
		/* Some open country among the noise. */
		for (x = pick(4); x > 0; x--) {
			S8Rect r = any_rect();
			int black = pick(2);

			bm_fill_rect(&b, r, &patterns[black]);
			for (y = r.y; y < r.y + r.h; y++) {
				int i;

				for (i = r.x; i < r.x + r.w; i++)
					slow_put(&s, i, y, black);
			}
		}
		was = s;
		memset(seen, 0, sizeof(seen));
		reach(&s, at_x, at_y, seen);
		for (y = 0; y < H; y++)
			for (x = 0; x < W; x++)
				if (seen[y][x])
					s.px[y][x] = pat_bit(p, x, y);
		changed = bm_flood(&b, at_x, at_y, p);
		compare(&b, &s, "poured into");
		for (y = 0; y < H; y++)
			for (x = 0; x < W; x++)
				if (s.px[y][x] != was.px[y][x] &&
				    !s8_rect_has(changed, x, y))
					fail("%d,%d changed, outside what was "
					     "said to have", x, y);
	}

	/* A lasso's loop, drawn tight: of what it took in, the white that
	 * white alone joins to its edge is let go. */
	doing = "a lasso tightened";
	for (round = 0; round < 300 && failures < 10; round++) {
		int w = 2 + pick(40), h = 2 + pick(30);

		noise(&b, &s, w, h);		/* the loop: mostly in */
		noise(&part, &spart, w, h);	/* the picture inside it */
		for (y = 0; y < h; y++)
			for (x = 0; x < w; x++) {
				s.px[y][x] = !s.px[y][x] || pick(4);
				bm_put(&b, x, y, s.px[y][x]);
			}
		was = s;
		/* White in the loop: from wherever that is beside what is
		 * not in the loop, through more of the same. */
		memset(&open, 0, sizeof(open));
		open.w = w;
		open.h = h;
		for (y = 0; y < h; y++)
			for (x = 0; x < w; x++)
				open.px[y][x] = was.px[y][x] && !spart.px[y][x];
		memset(seen, 0, sizeof(seen));
		for (y = 0; y < h; y++) {
			for (x = 0; x < w; x++) {
				int edge = !slow_get(&was, x - 1, y) ||
					   !slow_get(&was, x + 1, y) ||
					   !slow_get(&was, x, y - 1) ||
					   !slow_get(&was, x, y + 1);

				if (open.px[y][x] && edge && !seen[y][x])
					reach(&open, x, y, seen);
			}
		}
		for (y = 0; y < h; y++)
			for (x = 0; x < w; x++)
				if (seen[y][x])
					s.px[y][x] = 0;
		bm_tighten(&b, &part);
		compare(&b, &s, "the loop");
	}
	bm_free(&b);
	bm_free(&part);
}

/* How many black pixels a row has, and whether they are all together. */
static int row_ink(const Bitmap *b, int y, int *first, int *last)
{
	int x, n = 0;

	*first = *last = -1;
	for (x = 0; x < b->w; x++) {
		if (!bm_get(b, x, y))
			continue;
		if (*first < 0)
			*first = x;
		*last = x;
		n++;
	}
	return n;
}

static void shapes(void)
{
	Bitmap b = { 0 };
	int round, x, y;

	bm_init(&b, 120, 100);
	for (round = 0; round < 1500 && failures < 10; round++) {
		S8Rect r = s8_rect(5 + pick(30), 5 + pick(30), 1 + pick(70),
				   1 + pick(60));
		int pen = pick(4), rounded = pick(2), first, last;
		S8Rect box;

		/* Filled in black, it stays in its box, touches all four
		 * sides of it, has every row in one piece, and is the same
		 * left as right and top as bottom. */
		doing = rounded ? "a rounded rectangle" : "an oval";
		bm_fill_rect(&b, s8_rect(0, 0, b.w, b.h), &patterns[PAT_WHITE]);
		if (rounded)
			bm_round_rect(&b, r, 0, &patterns[PAT_BLACK]);
		else
			bm_oval(&b, r, 0, &patterns[PAT_BLACK]);
		box = bm_bounds(&b);
		if (box.x != r.x || box.y != r.y || box.w != r.w ||
		    box.h != r.h) {
			fail("one of %dx%d fills %dx%d at %d,%d of its box",
			     r.w, r.h, box.w, box.h, box.x - r.x, box.y - r.y);
			continue;
		}
		for (y = 0; y < r.h; y++) {
			int n = row_ink(&b, r.y + y, &first, &last);
			int m, f2, l2;

			if (n != last - first + 1)
				fail("row %d of one %dx%d has a gap", y, r.w,
				     r.h);
			if (first - r.x != r.x + r.w - 1 - last)
				fail("row %d of one %dx%d is not the same "
				     "left as right", y, r.w, r.h);
			m = row_ink(&b, r.y + r.h - 1 - y, &f2, &l2);
			if (m != n)
				fail("row %d of one %dx%d is not as its "
				     "opposite from the bottom", y, r.w, r.h);
		}
		/* Outlined with a pen, the outline is inside the filled
		 * shape, and nothing else is: and it has a hole in it
		 * when the shape is big enough to have one. */
		if (!pen)
			continue;
		{
			Bitmap line = { 0 };
			int hole = 0, outside = 0;

			bm_init(&line, b.w, b.h);
			if (rounded)
				bm_round_rect(&line, r, pen, 0);
			else
				bm_oval(&line, r, pen, 0);
			for (y = 0; y < b.h; y++) {
				for (x = 0; x < b.w; x++) {
					if (bm_get(&line, x, y) &&
					    !bm_get(&b, x, y))
						outside++;
					if (!bm_get(&line, x, y) &&
					    bm_get(&b, x, y))
						hole++;
				}
			}
			if (outside)
				fail("its outline goes outside it (%dx%d, pen "
				     "%d)", r.w, r.h, pen);
			if (!hole && r.w > 2 * pen + 2 && r.h > 2 * pen + 2)
				fail("its outline has no inside (%dx%d, pen "
				     "%d)", r.w, r.h, pen);
			box = bm_bounds(&line);
			if (box.x != r.x || box.y != r.y || box.w != r.w ||
			    box.h != r.h)
				fail("its outline does not reach its box "
				     "(%dx%d, pen %d)", r.w, r.h, pen);
			bm_free(&line);
		}
	}

	doing = "a slanting line";
	for (round = 0; round < 1500 && failures < 10; round++) {
		int x0 = 10 + pick(90), y0 = 10 + pick(70);
		int x1 = 10 + pick(90), y1 = 10 + pick(70);
		int dx = abs(x1 - x0), dy = abs(y1 - y0);
		int count = 0, lone = 0;
		S8Rect box;

		/* With a pen of one pixel: as many pixels as the longer
		 * way across it, each next to another, from end to end. */
		bm_fill_rect(&b, s8_rect(0, 0, b.w, b.h), &patterns[PAT_WHITE]);
		bm_line(&b, x0, y0, x1, y1, 1, &patterns[PAT_BLACK]);
		for (y = 0; y < b.h; y++) {
			for (x = 0; x < b.w; x++) {
				int near = 0, i, j;

				if (!bm_get(&b, x, y))
					continue;
				count++;
				for (j = -1; j <= 1; j++)
					for (i = -1; i <= 1; i++)
						near += bm_get(&b, x + i,
							       y + j);
				if (near < 2 && (dx || dy))
					lone++;
			}
		}
		box = bm_bounds(&b);
		if (count != (dx > dy ? dx : dy) + 1 || lone ||
		    !bm_get(&b, x0, y0) || !bm_get(&b, x1, y1) ||
		    box.w != dx + 1 || box.h != dy + 1)
			fail("from %d,%d to %d,%d: %d pixels, %d alone, "
			     "in %dx%d", x0, y0, x1, y1, count, lone, box.w,
			     box.h);
	}

	doing = "a polygon";
	for (round = 0; round < 1000 && failures < 10; round++) {
		S8Rect r = s8_rect(5 + pick(30), 5 + pick(30), 2 + pick(70),
				   2 + pick(60));
		Point square[4] = {
			{ r.x, r.y }, { r.x + r.w, r.y },
			{ r.x + r.w, r.y + r.h }, { r.x, r.y + r.h },
		};
		Point three[3] = {
			{ r.x, r.y }, { r.x + r.w, r.y }, { r.x, r.y + r.h },
		};
		int count = 0, first, last;

		/* Four square corners make the rectangle between them. */
		bm_fill_rect(&b, s8_rect(0, 0, b.w, b.h), &patterns[PAT_WHITE]);
		bm_polygon(&b, square, 4, &patterns[PAT_BLACK]);
		for (y = 0; y < b.h; y++)
			for (x = 0; x < b.w; x++)
				if (bm_get(&b, x, y) != s8_rect_has(r, x, y))
					count++;
		if (count)
			fail("four corners %dx%d apart: %d pixels are not as "
			     "in the rectangle", r.w, r.h, count);
		/* Half of it, cut corner to corner: rows that begin at
		 * the left and get no longer on the way down. */
		bm_fill_rect(&b, s8_rect(0, 0, b.w, b.h), &patterns[PAT_WHITE]);
		bm_polygon(&b, three, 3, &patterns[PAT_BLACK]);
		last = r.w;
		for (y = r.y; y < r.y + r.h; y++) {
			int end, n = row_ink(&b, y, &first, &end);

			if (n && (first != r.x || n != end - first + 1 ||
				  n > last))
				fail("row %d of a triangle %dx%d is wrong",
				     y - r.y, r.w, r.h);
			last = n;
			count += n;
		}
		if (abs(2 * count - r.w * r.h) > r.w + 2 * r.h + 2)
			fail("a triangle %dx%d has %d pixels", r.w, r.h,
			     count);
		/* And the other half beside it: the two share a side, and
		 * between them every pixel of the rectangle is painted, and
		 * none of them twice. */
		three[0] = square[2];
		bm_fill_rect(&b, s8_rect(0, 0, b.w, b.h), &patterns[PAT_WHITE]);
		bm_polygon(&b, three, 3, &patterns[PAT_BLACK]);
		for (y = 0; y < b.h; y++)
			for (x = 0; x < b.w; x++)
				count += bm_get(&b, x, y);
		three[0] = square[0];
		bm_polygon(&b, three, 3, &patterns[PAT_BLACK]);
		for (y = 0; y < b.h; y++)
			for (x = 0; x < b.w; x++)
				if (bm_get(&b, x, y) != s8_rect_has(r, x, y))
					count = -1;
		if (count != r.w * r.h)
			fail("two triangles that make a rectangle %dx%d leave "
			     "a gap, or overlap", r.w, r.h);
	}
	bm_free(&b);
}

/* ---- files ---- */

static char file[256];
static uint8_t data[2 * 128 + 512 + PAGE_H * (PAGE_W / 8 + 2)];

static int slurp(void)
{
	FILE *f = fopen(file, "rb");
	int n;

	if (!f)
		return -1;
	n = fread(data, 1, sizeof(data), f);
	fclose(f);
	return n;
}

static int spit(int n)
{
	FILE *f = fopen(file, "wb");
	int ok;

	if (!f)
		return -1;
	ok = (int)fwrite(data, 1, n, f) == n;
	return fclose(f) || !ok ? -1 : 0;
}

/* Undoes the squeezing of a file's rows, by the rule and nothing else:
 * returns how many rows there were of exactly 72 bytes. */
static int unpack(const uint8_t *in, int n, uint8_t rows[PAGE_H][PAGE_W / 8])
{
	int at = 0, y;

	for (y = 0; y < PAGE_H; y++) {
		int got = 0;

		while (got < PAGE_W / 8) {
			int count;

			if (at >= n)
				return y;
			count = (int8_t)in[at++];
			if (count >= 0) {
				count++;
				if (at + count > n || got + count > PAGE_W / 8)
					return y;
				memcpy(rows[y] + got, in + at, count);
				at += count;
			} else if (count != -128) {
				count = 1 - count;
				if (at >= n || got + count > PAGE_W / 8)
					return y;
				memset(rows[y] + got, in[at++], count);
			} else {
				continue;
			}
			got += count;
		}
	}
	return at == n ? PAGE_H : -1;
}

static void files(void)
{
	static uint8_t rows[PAGE_H][PAGE_W / 8];
	Bitmap page = { 0 }, back = { 0 };
	char err[200];
	int round, y, n = 0, i;

	bm_init(&page, PAGE_W, PAGE_H);
	bm_init(&back, PAGE_W, PAGE_H);
	doing = "written out and read back";
	for (round = 0; round < 40 && failures < 10; round++) {
		/* Blank, noise, and the two together in stretches: what
		 * squeezes well, what does not, and where one meets the
		 * other. */
		memset(page.bits, 0, page.stride * page.h);
		for (y = 0; round && y < PAGE_H; y++) {
			uint8_t *row = page.bits + y * page.stride;

			for (i = 0; i < PAGE_W / 8; ) {
				int run = 1 + pick(round < 3 ? 2 : 90);
				int kind = pick(3), value = pick(256);

				for (; run > 0 && i < PAGE_W / 8; run--, i++)
					row[i] = kind == 0 ? 0 :
						 kind == 1 ? value : pick(256);
			}
		}
		if (paint_write(file, &page, err)) {
			fail("could not write %s: %s", file, err);
			break;
		}
		n = slurp();
		/* What is in the file, read by the rule: the header says
		 * 2 and gives the patterns; then the rows, as painted. */
		if (n < 512 || data[0] || data[1] || data[2] || data[3] != 2 ||
		    memcmp(data + 4, patterns[0].rows, 8) ||
		    memcmp(data + 4 + 8 * 37, patterns[37].rows, 8))
			fail("the file's header is not as it should be");
		else if (unpack(data + 512, n - 512, rows) != PAGE_H)
			fail("the file's rows do not unpack to a page");
		else
			for (y = 0; y < PAGE_H; y++)
				if (memcmp(rows[y], page.bits + y * page.stride,
					   PAGE_W / 8)) {
					fail("row %d in the file is not as "
					     "painted", y);
					break;
				}
		if (n > 512 + PAGE_H * (PAGE_W / 8 + 1))
			fail("squeezed, it is %d bytes: more than it was", n);
		if (round == 0 && n != 512 + PAGE_H * 2)
			fail("a blank page takes %d bytes", n);
		memset(back.bits, 0xFF, back.stride * back.h);
		if (paint_read(file, &back, err))
			fail("could not read it back: %s", err);
		else if (!bm_same(&page, &back))
			fail("read back, it is another picture");
	}

	/* The same file as it comes from a Macintosh by modem: 128 bytes
	 * in front that say what it was called and what kind it is. */
	doing = "a file in MacBinary";
	if (n > 0 && n + 128 <= (int)sizeof(data)) {
		memmove(data + 128, data, n);
		memset(data, 0, 128);
		data[1] = 7;
		memcpy(data + 2, "Picture", 7);
		memcpy(data + 65, "PNTGMPNT", 8);
		memset(back.bits, 0xFF, back.stride * back.h);
		if (spit(n + 128) || paint_read(file, &back, err))
			fail("could not read it");
		else if (!bm_same(&page, &back))
			fail("it reads as another picture");
		memmove(data, data + 128, n);
	}

	doing = "not a picture";
	memset(data, 'x', 2000);
	if (spit(2000) || !paint_read(file, &back, err))
		fail("2000 letters were read as one");
	if (spit(0) || !paint_read(file, &back, err))
		fail("an empty file was read as one");

	/* Files with something wrong in them: read without harm. */
	doing = "a damaged file";
	paint_write(file, &page, err);
	n = slurp();
	for (round = 0; round < 400 && n > 0 && failures < 10; round++) {
		static uint8_t good[sizeof(data)];
		int len = n;

		if (!round)
			memcpy(good, data, n);
		memcpy(data, good, n);
		for (i = pick(8); i >= 0; i--) {
			int at = pick(len);

			if (pick(3))
				data[at] = pick(256);
			else
				len = at + 1;
		}
		if (spit(len))
			break;
		paint_read(file, &back, err);
	}
	bm_free(&page);
	bm_free(&back);
}

int main(void)
{
	const char *tmp = getenv("TMPDIR");
	int fd;

	snprintf(file, sizeof(file), "%s/paint-test-XXXXXX",
		 tmp ? tmp : "/tmp");
	fd = mkstemp(file);
	if (fd < 0) {
		printf("FAIL paint: no temporary file\n");
		return 1;
	}
	close(fd);
	rectangles();
	moving();
	pouring();
	shapes();
	files();
	unlink(file);
	if (failures) {
		printf("%d check(s) failed\n", failures);
		return 1;
	}
	printf("unit: all checks passed (paint: bitmap, file)\n");
	return 0;
}
