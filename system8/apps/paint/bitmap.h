/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Pictures with one bit for each pixel, which is what Paint paints on:
 * a pixel is black or it is white.
 *
 * A row is bytes, the top bit of each its leftmost pixel, and 1 is black:
 * the way a Macintosh's own screen was laid out, and the way the pictures
 * are kept in files. A pattern is eight rows of eight the same way round,
 * and wherever it is painted it is lined up with the picture's top-left
 * corner, so that two strokes of one pattern run together.
 */
#ifndef PAINT_BITMAP_H
#define PAINT_BITMAP_H

#include "s8/gfx.h"

typedef struct {
	int w, h;
	int stride;		/* bytes in a row */
	uint8_t *bits;
} Bitmap;

typedef struct {
	uint8_t rows[8];
} Pattern;

typedef struct {
	int x, y;
} Point;

#define PATTERN_COUNT	38
#define PAT_WHITE	0
#define PAT_BLACK	1

extern const Pattern patterns[PATTERN_COUNT];

/* A picture of that size, all white. Returns 0, or -1 with no memory. */
int bm_init(Bitmap *b, int w, int h);
void bm_free(Bitmap *b);
void bm_copy(Bitmap *dst, const Bitmap *src);	/* two of one size */
/* The same part of one into the other. */
void bm_copy_rect(Bitmap *dst, const Bitmap *src, S8Rect r);
int bm_same(const Bitmap *a, const Bitmap *b);

static inline int bm_get(const Bitmap *b, int x, int y)
{
	if (x < 0 || y < 0 || x >= b->w || y >= b->h)
		return 0;
	return b->bits[y * b->stride + (x >> 3)] >> (7 - (x & 7)) & 1;
}

static inline void bm_put(Bitmap *b, int x, int y, int black)
{
	uint8_t *p, bit;

	if (x < 0 || y < 0 || x >= b->w || y >= b->h)
		return;
	p = &b->bits[y * b->stride + (x >> 3)];
	bit = 0x80 >> (x & 7);
	*p = black ? *p | bit : *p & ~bit;
}

static inline int pat_bit(const Pattern *p, int x, int y)
{
	return p->rows[y & 7] >> (7 - (x & 7)) & 1;
}

/* ---- painting, in a pattern ---- */

/* Row y from x0 up to, not including, x1. */
void bm_span(Bitmap *b, int y, int x0, int x1, const Pattern *p);
void bm_fill_rect(Bitmap *b, S8Rect r, const Pattern *p);
void bm_invert_rect(Bitmap *b, S8Rect r);
/* A line drawn with a square pen that many pixels across, whose top-left
 * corner follows the line. */
void bm_line(Bitmap *b, int x0, int y0, int x1, int y1, int pen,
	     const Pattern *p);
/* Shapes that fit in r: filled with a pattern if one is given, then
 * outlined in black with the pen, inside r, if pen is not 0. */
void bm_rect(Bitmap *b, S8Rect r, int pen, const Pattern *fill);
void bm_oval(Bitmap *b, S8Rect r, int pen, const Pattern *fill);
void bm_round_rect(Bitmap *b, S8Rect r, int pen, const Pattern *fill);
/* The inside of a shape with these corners, the last joined to the first. */
void bm_polygon(Bitmap *b, const Point *points, int count, const Pattern *p);
/* The pixels of one color that can be reached from (x, y), in a pattern.
 * Returns what part of the picture that changed; empty if it could not. */
S8Rect bm_flood(Bitmap *b, int x, int y, const Pattern *p);

/* ---- moving parts of pictures about ---- */

enum {
	BM_COPY,		/* dst takes src's pixels */
	BM_ERASE,		/* dst goes white; src is not looked at */
	BM_OR,			/* dst takes src's black, and keeps its own */
	BM_INVERT,		/* dst's pixels are turned over */
};

/*
 * Does one of those to dst where src lies when its top-left corner is put
 * at (x, y): everywhere there, or with a mask (of src's size) only where
 * the mask is 1. src may be 0 for the two that do not look at it, and then
 * mask says how big.
 */
void bm_blit(Bitmap *dst, int x, int y, const Bitmap *src, const Bitmap *mask,
	     int mode);
void bm_flip(Bitmap *b, int vertical);
/* A quarter turn clockwise, which swaps width and height. 0, or -1. */
int bm_rotate(Bitmap *b);
/* The smallest rectangle with all the black in it; empty if there is none. */
S8Rect bm_bounds(const Bitmap *b);
/*
 * What a lasso does after it is let go: mask (the same size as part, and
 * part is the picture inside the loop) loses every white pixel that white
 * alone joins to its edge. What is left hugs whatever was circled.
 */
void bm_tighten(Bitmap *mask, const Bitmap *part);

/* ---- files (file.c) ---- */

#define PAGE_W		576	/* the size of a picture in a file: a page */
#define PAGE_H		720	/* at 72 pixels to the inch, eight by ten */

/* Each returns 0, or -1 with the reason in err (200 bytes of room). */
int paint_read(const char *path, Bitmap *page, char *err);
int paint_write(const char *path, const Bitmap *page, char *err);

#endif
