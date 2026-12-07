/* SPDX-License-Identifier: GPL-2.0 */
/*
 * System 8 graphics: drawing into 8-bit surfaces.
 *
 * Everything on the screen is drawn into memory first, one byte per pixel,
 * each byte an index into one fixed palette of 256 colors (the classic
 * Macintosh one: s8_palette). Only the last step, in the window server,
 * knows what the real screen is like, and turns indices into whatever it
 * takes: one bit per pixel on an SE/30, eight on a Quadra.
 *
 * Coordinates are in pixels, x to the right and y down. A rectangle holds
 * its top-left corner and its size; one with no width or no height is empty.
 */
#ifndef S8_GFX_H
#define S8_GFX_H

#include <stdint.h>

#define S8_WHITE 0
#define S8_BLACK 255

typedef struct {
	int x, y, w, h;
} S8Rect;

/* A picture to draw on. The pixels belong to whoever made the surface. */
typedef struct {
	uint8_t *pixels;
	int w, h;
	int stride;		/* bytes from one row to the next */
	S8Rect clip;		/* nothing is drawn outside this; within bounds */
} S8Surface;

/* Fonts, icons, cursors and patterns: tables made by tools/mkassets.py. */
typedef struct {
	uint16_t code;		/* Unicode code point */
	uint8_t width;		/* columns of bitmap */
	uint8_t advance;	/* how far the pen moves */
	uint16_t offset;	/* first of its rows in S8Font.rows */
} S8Glyph;

typedef struct {
	const char *name;
	uint8_t ascent;		/* rows down to and including the baseline */
	uint8_t descent;	/* rows below it */
	uint8_t space;		/* advance of a space */
	uint8_t spacing;
	uint16_t nglyphs;
	const S8Glyph *glyphs;	/* sorted by code */
	const uint16_t *rows;	/* per glyph, ascent + descent rows; the top
				 * bit is the leftmost column */
	uint16_t ascii[96];	/* glyph number for 0x20..0x7F, or 0xFFFF */
} S8Font;

typedef struct {
	uint16_t w, h;
	const uint8_t *pixels;	/* w * h palette indices */
	const uint8_t *mask;	/* h rows of (w + 7) / 8 bytes; 1 is opaque */
	const uint8_t *mono;	/* h rows of (w + 7) / 8 bytes; 1 is black */
} S8Icon;

typedef struct {
	int16_t hot_x, hot_y;
	uint16_t data[16];	/* 1 is black, 0 is white */
	uint16_t mask[16];	/* 1 is drawn, 0 lets the screen through */
} S8Cursor;

typedef struct {
	uint8_t w, h;
	const uint8_t *pixels;
} S8Pattern;

typedef struct {
	const char *name;
	const S8Icon *icon;
} S8NamedIcon;

/* Ways to draw text, or'ed together. */
#define S8_BOLD		1	/* each glyph smeared one pixel right */
#define S8_ITALIC	2	/* sheared; used for aliases */
#define S8_UNDERLINE	4
#define S8_OUTLINE	8	/* only the edge of each glyph; these two are */
#define S8_SHADOW	16	/* drawn by s8_text_scaled alone: outlined, and
				 * heavier below and to the right */

/* ---- rectangles (rect.c) ---- */

static inline S8Rect s8_rect(int x, int y, int w, int h)
{
	S8Rect r = { x, y, w, h };
	return r;
}

static inline int s8_rect_empty(S8Rect r)
{
	return r.w <= 0 || r.h <= 0;
}

static inline int s8_rect_has(S8Rect r, int x, int y)
{
	return x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h;
}

static inline S8Rect s8_rect_inset(S8Rect r, int dx, int dy)
{
	return s8_rect(r.x + dx, r.y + dy, r.w - 2 * dx, r.h - 2 * dy);
}

static inline S8Rect s8_rect_offset(S8Rect r, int dx, int dy)
{
	return s8_rect(r.x + dx, r.y + dy, r.w, r.h);
}

/* Empty if they miss. Inline: the window server asks it of every
 * rectangle it paints, many times over. */
static inline S8Rect s8_rect_intersect(S8Rect a, S8Rect b)
{
	int x0 = a.x > b.x ? a.x : b.x;
	int y0 = a.y > b.y ? a.y : b.y;
	int x1 = a.x + a.w < b.x + b.w ? a.x + a.w : b.x + b.w;
	int y1 = a.y + a.h < b.y + b.h ? a.y + a.h : b.y + b.h;

	if (x1 <= x0 || y1 <= y0)
		return s8_rect(0, 0, 0, 0);
	return s8_rect(x0, y0, x1 - x0, y1 - y0);
}

S8Rect s8_rect_union(S8Rect a, S8Rect b);	/* the box around both */
int s8_rect_equal(S8Rect a, S8Rect b);
int s8_rect_contains(S8Rect outer, S8Rect inner);

/*
 * A region: any shape made of rectangles that do not overlap. The window
 * server keeps one per window for the part of it that can be seen.
 */
typedef struct {
	S8Rect *rects;
	int count;
	int room;
} S8Region;

void s8_region_init(S8Region *rgn);
void s8_region_free(S8Region *rgn);
void s8_region_clear(S8Region *rgn);
void s8_region_set(S8Region *rgn, S8Rect r);
void s8_region_copy(S8Region *dst, const S8Region *src);
void s8_region_add(S8Region *rgn, S8Rect r);
void s8_region_subtract(S8Region *rgn, S8Rect r);
void s8_region_clip(S8Region *rgn, S8Rect r);	/* keep what is inside r */
void s8_region_add_region(S8Region *rgn, const S8Region *other);
void s8_region_subtract_region(S8Region *rgn, const S8Region *other);
void s8_region_offset(S8Region *rgn, int dx, int dy);
S8Rect s8_region_bounds(const S8Region *rgn);
int s8_region_has(const S8Region *rgn, int x, int y);

/* ---- colors (palette.c) ---- */

extern const uint8_t s8_palette[256][3];	/* red, green, blue */

int s8_rgb(int r, int g, int b);	/* the nearest palette index */
int s8_gray(int level);			/* the nearest gray, 0..255 */
int s8_luminance(int index);		/* 0 (black) .. 255 (white) */

/* Fills table with, for each color, the index of one this much darker
 * (percent of its brightness kept). Icons are selected through one. */
void s8_darken_table(uint8_t table[256], int percent);

/* ---- surfaces (surface.c) ---- */

void s8_surface_init(S8Surface *s, uint8_t *pixels, int w, int h, int stride);
S8Rect s8_surface_bounds(const S8Surface *s);
/* Sets the clip to r cut down to the surface; returns what it was. */
S8Rect s8_clip(S8Surface *s, S8Rect r);
void s8_unclip(S8Surface *s);

void s8_fill(S8Surface *s, S8Rect r, int color);
void s8_frame(S8Surface *s, S8Rect r, int color);	/* 1 pixel, inside r */
void s8_hline(S8Surface *s, int x, int y, int w, int color);
void s8_vline(S8Surface *s, int x, int y, int h, int color);
void s8_pixel(S8Surface *s, int x, int y, int color);
void s8_line(S8Surface *s, int x0, int y0, int x1, int y1, int color);
/* A tile repeated over r, lined up with the surface's top-left corner. */
void s8_fill_pattern(S8Surface *s, S8Rect r, const S8Pattern *p);
/* Every other pixel of r in color: how a 1-bit screen grays things out. */
void s8_fill_dither(S8Surface *s, S8Rect r, int color);
/* Light along the top and left edges of r, dark along the other two. */
void s8_bevel(S8Surface *s, S8Rect r, int light, int dark);
/* The frame of r with its corner pixels left out, and the same filled. */
void s8_round_frame(S8Surface *s, S8Rect r, int color);
void s8_round_fill(S8Surface *s, S8Rect r, int color);
/* Replaces each pixel of r by table[pixel]. */
void s8_remap(S8Surface *s, S8Rect r, const uint8_t table[256]);
/* Swaps two colors in r: how a selection is shown. */
void s8_swap_colors(S8Surface *s, S8Rect r, int a, int b);

/* Copies from of src to (x, y) of dst. The two may be the same surface. */
void s8_blit(S8Surface *dst, int x, int y, const S8Surface *src, S8Rect from);
void s8_icon(S8Surface *s, int x, int y, const S8Icon *icon);
/* The icon with each of its colors passed through table. */
void s8_icon_remap(S8Surface *s, int x, int y, const S8Icon *icon,
		   const uint8_t table[256]);
/* Only the icon's shape, in one color. */
void s8_icon_shape(S8Surface *s, int x, int y, const S8Icon *icon, int color);
/* Crisp 1-bit black-and-white bitmap (invert: swap black and white). */
void s8_icon_mono(S8Surface *s, int x, int y, const S8Icon *icon, int invert);
const S8Icon *s8_icon_named(const char *name);	/* 0 if there is none */

/* ---- text (text.c) ---- */

/* Text is UTF-8. y is the row of the baseline; returns the x after it. */
int s8_text(S8Surface *s, int x, int y, const S8Font *font, const char *text,
	    int color, int style);
int s8_text_n(S8Surface *s, int x, int y, const S8Font *font,
	      const char *text, int bytes, int color, int style);
int s8_text_width(const S8Font *font, const char *text, int style);
int s8_text_width_n(const S8Font *font, const char *text, int bytes,
		    int style);
/* Draws text in at most width pixels, ending it "..." if it has to. */
void s8_text_fit(S8Surface *s, int x, int y, int width, const S8Font *font,
		 const char *text, int color, int style);
/* The same, centered in the width. */
void s8_text_center(S8Surface *s, int x, int y, int width, const S8Font *font,
		    const char *text, int color, int style);
/*
 * Type for documents: text at scale times the size its font was drawn at,
 * each of the font's pixels a square that many across, and in any of the
 * styles. Slower than s8_text, which it hands plain work at scale 1 to.
 * Returns the x after it.
 */
int s8_text_scaled(S8Surface *s, int x, int y, const S8Font *font,
		   const char *text, int bytes, int color, int style,
		   int scale);
int s8_text_scaled_width(const S8Font *font, const char *text, int bytes,
			 int style, int scale);
/* How far one character moves the pen when drawn that way. */
int s8_char_advance(const S8Font *font, unsigned code, int style, int scale);
static inline int s8_font_height(const S8Font *font)
{
	return font->ascent + font->descent;
}
/* One character of UTF-8 at *text, which it moves past; 0 at the end. */
unsigned s8_utf8_next(const char **text);
/* Bytes in the character that starts at text (1 at least). */
int s8_utf8_len(const char *text);

#endif
