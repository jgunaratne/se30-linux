/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Paint: pictures in black and white, made with the mouse.
 *
 *   Paint [FILE]
 *
 * There is one picture at a time, a page of 576 by 720 pixels, and the
 * window shows part of it. Down the left are the tools, and under them how
 * thick lines are drawn; along the bottom, the patterns that shapes are
 * filled with, brushes paint in and the bucket pours.
 *
 * Whatever a tool does, it does to the picture itself, at once. While the
 * mouse is still held, the part it has touched is put back from the copy
 * that Undo keeps and the shape is drawn again where the mouse is now: so
 * what is seen being stretched is the very thing that will be left.
 *
 * A selection, once it is moved, is a piece lifted out of the picture and
 * floating over it until it is let go of.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

#include "s8/app.h"
#include "assets.h"
#include "bitmap.h"

#define DOTS		"\xE2\x80\xA6"
#define LQ		"\xE2\x80\x9C"
#define RQ		"\xE2\x80\x9D"

/* The window: where things are in it. */
#define CELL		20	/* a tool's square */
#define TOOL_ROWS	10
#define TOOLS_H		(TOOL_ROWS * CELL)
#define PAL_W		(2 * CELL + 1)	/* the tools, and a line beside them */
#define WIDTH_ROW	11	/* a choice of line */
#define STRIP_H		33	/* the patterns: a line, and two rows */
#define PAT_SIZE	16
#define PAT_COLS	19
#define BAR		15	/* a scroll bar, less the line it shares */
#define MIN_W		(PAL_W + PAT_COLS * PAT_SIZE + BAR)
#define MIN_H		(TOOLS_H + 4 * WIDTH_ROW + 2 + STRIP_H)

#define FAT		8	/* how big a pixel is in FatBits */
#define GRID		8
#define ERASER		16
#define MAX_POINTS	2048	/* of a shape drawn freehand, or a lasso */
#define ANTS_MS		200
#define SPRAY_MS	40

/* The tools, in the order they have in the window: two to a row. */
enum {
	T_LASSO, T_MARQUEE, T_HAND, T_TEXT, T_BUCKET, T_SPRAY, T_BRUSH,
	T_PENCIL, T_LINE, T_ERASER, T_RECT, T_RECT_FILL, T_RRECT,
	T_RRECT_FILL, T_OVAL, T_OVAL_FILL, T_FREE, T_FREE_FILL, T_POLY,
	T_POLY_FILL, TOOL_COUNT,
};

static const S8Icon *const tool_icons[TOOL_COUNT] = {
	&s8_icon_tool_lasso, &s8_icon_tool_marquee, &s8_icon_tool_hand,
	&s8_icon_tool_text, &s8_icon_tool_bucket, &s8_icon_tool_spray,
	&s8_icon_tool_brush, &s8_icon_tool_pencil, &s8_icon_tool_line,
	&s8_icon_tool_eraser, &s8_icon_tool_rect, &s8_icon_tool_rect_fill,
	&s8_icon_tool_rrect, &s8_icon_tool_rrect_fill, &s8_icon_tool_oval,
	&s8_icon_tool_oval_fill, &s8_icon_tool_free, &s8_icon_tool_free_fill,
	&s8_icon_tool_poly, &s8_icon_tool_poly_fill,
};

static const int pens[4] = { 1, 2, 4, 8 };

#define BRUSH_COUNT	5
static struct {
	const char *name;
	int size;
	uint16_t rows[16];	/* the top bit is the leftmost pixel */
} brushes[BRUSH_COUNT] = {
	{ "Fine Brush", 2 }, { "Round Brush", 6 }, { "Wide Brush", 12 },
	{ "Square Brush", 8 }, { "Slanted Brush", 8 },
};

enum { M_FILE = 1, M_EDIT, M_GOODIES, M_FONT, M_STYLE };
enum {
	F_NEW = 1, F_OPEN, F_CLOSE, F_SAVE, F_SAVE_AS, F_REVERT, F_QUIT,
	E_UNDO, E_CUT, E_COPY, E_PASTE, E_CLEAR, E_SELECT_ALL, E_INVERT,
	E_FILL, E_FLIP_H, E_FLIP_V, E_ROTATE,
	G_GRID, G_FATBITS, G_BRUSH,	/* and the brushes after it */
	N_FONT = G_BRUSH + BRUSH_COUNT,	/* and the fonts after it */
	S_PLAIN = N_FONT + 3, S_BOLD, S_ITALIC, S_UNDERLINE, S_OUTLINE,
	S_SHADOW, S_SMALL, S_LARGE,
};

static S8Item file_items[] = {
	{ F_NEW, "New", 'N' },
	{ F_OPEN, "Open" DOTS, 'O' },
	{ 0, "" },
	{ F_CLOSE, "Close", 'W' },
	{ F_SAVE, "Save", 'S' },
	{ F_SAVE_AS, "Save As" DOTS },
	{ F_REVERT, "Revert" },
	{ 0, "" },
	{ F_QUIT, "Quit", 'Q' },
};

static S8Item edit_items[] = {
	{ E_UNDO, "Undo", 'Z' },
	{ 0, "" },
	{ E_CUT, "Cut", 'X' },
	{ E_COPY, "Copy", 'C' },
	{ E_PASTE, "Paste", 'V' },
	{ E_CLEAR, "Clear" },
	{ E_SELECT_ALL, "Select All", 'A' },
	{ 0, "" },
	{ E_INVERT, "Invert" },
	{ E_FILL, "Fill" },
	{ E_FLIP_H, "Flip Horizontal" },
	{ E_FLIP_V, "Flip Vertical" },
	{ E_ROTATE, "Rotate" },
};

static S8Item goodies_items[] = {
	{ G_GRID, "Grid" },
	{ G_FATBITS, "FatBits" },
	{ 0, "" },
	{ G_BRUSH, "" },
	{ G_BRUSH + 1, "" },
	{ G_BRUSH + 2, "" },
	{ G_BRUSH + 3, "" },
	{ G_BRUSH + 4, "" },
};

static S8Item font_items[] = {
	{ N_FONT, "Small" },
	{ N_FONT + 1, "System" },
	{ N_FONT + 2, "Fixed Width" },
};

static S8Item style_items[] = {
	{ S_PLAIN, "Plain" },
	{ S_BOLD, "Bold", 'B' },
	{ S_ITALIC, "Italic", 'I' },
	{ S_UNDERLINE, "Underline", 'U' },
	{ S_OUTLINE, "Outline" },
	{ S_SHADOW, "Shadow" },
	{ 0, "" },
	{ S_SMALL, "Regular Size" },
	{ S_LARGE, "Double Size" },
};

#define COUNT(a) ((int)(sizeof(a) / sizeof((a)[0])))

static S8Menu menus[] = {
	{ M_FILE, "File", file_items, COUNT(file_items) },
	{ M_EDIT, "Edit", edit_items, COUNT(edit_items) },
	{ M_GOODIES, "Goodies", goodies_items, COUNT(goodies_items) },
	{ M_FONT, "Font", font_items, COUNT(font_items) },
	{ M_STYLE, "Style", style_items, COUNT(style_items) },
};

/* ---- what there is ---- */

static S8Window *win;
static S8Control *vbar, *hbar;
static Bitmap doc;		/* the picture */
static Bitmap undo;		/* as it was before the last thing done */
static Bitmap spare;		/* room to work in */
static int have_undo;
static char path[512];		/* empty until it has been saved */
static char title[S8_TITLE_MAX] = "untitled";
static int changed;		/* since it was last saved */

static int tool = T_PENCIL;
static int pen = 1;		/* how thick lines are */
static int pattern = PAT_BLACK;
static int brush = 1;
static int grid;		/* shapes keep to every eighth pixel */
static int zoom = 1;		/* FAT in FatBits */
static int view_x, view_y;	/* the pixel at the canvas's top-left */

static struct {
	int on;
	S8Rect r;		/* where it is on the page */
	int floating;		/* lifted: its pixels are in pix */
	int shaped;		/* a lasso's: mask says which of r */
	Bitmap pix, mask;
} sel;

static struct {
	int on;
	int shaped;
	Bitmap pix, mask;
} scrap;			/* what was cut or copied */

static struct {
	int on;
	int x, y;		/* where its first line's baseline starts */
	char text[256];
	int len;
	S8Rect drawn;		/* the part of the picture it is drawn on */
	int caret_x, caret_y, caret_h;
} typing;
static const S8Font *fonts[3];
static int text_font, text_style, text_scale = 1;

static struct {
	int on;
	int filled;
	int n;			/* corners so far */
	S8Rect drawn;
} poly;
static Point points[MAX_POINTS];	/* its corners; or a freehand line */
static int lasso_n;		/* a lasso being drawn has this many points */

static uint8_t spread[256][8];	/* a byte of picture as eight of window */
static int ants;		/* where the marching dashes have got to */
static int blink = 1;

static void update_menus(void);
static void tick(void);

/* ---- where things are ---- */

static S8Rect canvas(void)
{
	return s8_rect(PAL_W, 0, win->w - PAL_W - BAR,
		       win->h - STRIP_H - BAR);
}

/* The pixel of the page under a point in the window. */
static void to_page(int wx, int wy, int *px, int *py)
{
	S8Rect cv = canvas();
	int dx = wx - cv.x, dy = wy - cv.y;

	*px = view_x + (dx >= 0 ? dx / zoom : -((zoom - 1 - dx) / zoom));
	*py = view_y + (dy >= 0 ? dy / zoom : -((zoom - 1 - dy) / zoom));
}

/* Where a part of the page is in the window: all of it, seen or not. */
static S8Rect in_window(S8Rect r)
{
	S8Rect cv = canvas();

	return s8_rect(cv.x + (r.x - view_x) * zoom,
		       cv.y + (r.y - view_y) * zoom, r.w * zoom, r.h * zoom);
}

/* Has a part of the page drawn again. */
static void damage(S8Rect r)
{
	S8Rect shown = s8_rect_intersect(in_window(r), canvas());

	if (!s8_rect_empty(shown))
		s8_invalidate(win, shown);
}

static S8Rect page_rect(void)
{
	return s8_rect(0, 0, doc.w, doc.h);
}

/* The rectangle with two pixels at opposite corners. */
static S8Rect between(int x0, int y0, int x1, int y1)
{
	int x = x0 < x1 ? x0 : x1, y = y0 < y1 ? y0 : y1;

	return s8_rect(x, y, abs(x1 - x0) + 1, abs(y1 - y0) + 1);
}

static void place_bars(void)
{
	S8Rect cv = canvas();
	int max_x = doc.w - cv.w / zoom, max_y = doc.h - cv.h / zoom;

	if (max_x < 0)
		max_x = 0;
	if (max_y < 0)
		max_y = 0;
	if (view_x > max_x)
		view_x = max_x;
	if (view_y > max_y)
		view_y = max_y;
	if (view_x < 0)
		view_x = 0;
	if (view_y < 0)
		view_y = 0;
	s8_control_place(vbar, s8_rect(win->w - BAR, -1, BAR + 1, cv.h + 2));
	s8_control_range(vbar, max_y, cv.h / zoom);
	s8_control_value(vbar, view_y);
	s8_control_place(hbar, s8_rect(PAL_W - 1, cv.h, cv.w + 2, BAR + 1));
	s8_control_range(hbar, max_x, cv.w / zoom);
	s8_control_value(hbar, view_x);
}

/* ---- Undo, and the selection ---- */

/* The mask of the selection, for those who want one whether or not it has
 * a shape: the whole of its rectangle if it has not. */
static const Bitmap *sel_mask(void)
{
	static Bitmap all;

	if (sel.shaped)
		return &sel.mask;
	all.w = sel.r.w;
	all.h = sel.r.h;
	return &all;
}

/* The picture as it looks, with what floats over it put down. */
static void flatten(Bitmap *out)
{
	bm_copy(out, &doc);
	if (sel.on && sel.floating)
		bm_blit(out, sel.r.x, sel.r.y, &sel.pix, sel_mask(), BM_COPY);
}

/* Called before anything changes the picture: this is what Undo goes back
 * to. */
static void mark(void)
{
	flatten(&undo);
	have_undo = 1;
	changed = 1;
	update_menus();
}

/* Puts part of the picture back as it was at the last mark. */
static void restore(S8Rect r)
{
	bm_copy_rect(&doc, &undo, r);
}

static void sel_timer(void)
{
	s8_on_idle(sel.on || typing.on ? tick : 0, ANTS_MS);
}

/* Lets go of the selection without putting anything down. */
static void sel_forget(void)
{
	if (!sel.on)
		return;
	damage(s8_rect_inset(sel.r, -1, -1));
	bm_free(&sel.pix);
	bm_free(&sel.mask);
	memset(&sel, 0, sizeof(sel));
	sel_timer();
	update_menus();
}

/* Lets go of it where it is: what floats becomes part of the picture. */
static void sel_drop(void)
{
	if (sel.on && sel.floating)
		bm_blit(&doc, sel.r.x, sel.r.y, &sel.pix, sel_mask(), BM_COPY);
	sel_forget();
}

/* Lifts the selection out of the picture, leaving white where it was, or
 * with leave a copy. Returns 0, or -1 if there was no memory for it. */
static int sel_lift(int leave)
{
	if (sel.floating) {
		if (leave)
			bm_blit(&doc, sel.r.x, sel.r.y, &sel.pix, sel_mask(),
				BM_COPY);
		return 0;
	}
	if (bm_init(&sel.pix, sel.r.w, sel.r.h))
		return -1;
	bm_blit(&sel.pix, -sel.r.x, -sel.r.y, &doc, 0, BM_COPY);
	if (!leave)
		bm_blit(&doc, sel.r.x, sel.r.y, 0, sel_mask(), BM_ERASE);
	sel.floating = 1;
	return 0;
}

static void sel_set(S8Rect r)
{
	sel_drop();
	r = s8_rect_intersect(r, page_rect());
	if (s8_rect_empty(r))
		return;
	sel.on = 1;
	sel.r = r;
	damage(s8_rect_inset(r, -1, -1));
	sel_timer();
	update_menus();
}

/* ---- text typed onto the picture ---- */

static int line_height(void)
{
	return (s8_font_height(fonts[text_font]) + 2) * text_scale;
}

/*
 * Draws what has been typed, in place of what was drawn of it before. Each
 * line is drawn the way text is drawn anywhere, on a strip of its own, and
 * its ink is then put on the picture.
 */
static void type_draw(void)
{
	const S8Font *font = fonts[text_font];
	int pad = 4 * text_scale;
	int high = s8_font_height(font) * text_scale + 2 * pad;
	int lean = high / 3;
	S8Rect was = typing.drawn;
	const char *line = typing.text, *end = typing.text + typing.len;
	int y = typing.y, width = 0;

	restore(was);
	typing.drawn = s8_rect(0, 0, 0, 0);
	for (;;) {
		const char *stop = memchr(line, '\n', end - line);
		int n = (stop ? stop : end) - line;
		int w, i, j;
		uint8_t *pixels;
		S8Surface s;

		width = s8_text_scaled_width(font, line, n, text_style,
					     text_scale);
		w = width + lean + 2 * pad;
		pixels = n ? calloc(w, high) : 0;
		if (pixels) {
			S8Rect r = s8_rect(typing.x - pad,
					   y - font->ascent * text_scale - pad,
					   w, high);

			s8_surface_init(&s, pixels, w, high, w);
			s8_text_scaled(&s, pad, font->ascent * text_scale +
				       pad - 1, font, line, n, S8_BLACK,
				       text_style, text_scale);
			for (j = 0; j < high; j++)
				for (i = 0; i < w; i++)
					if (pixels[j * w + i])
						bm_put(&doc, r.x + i, r.y + j,
						       1);
			free(pixels);
			typing.drawn = s8_rect_empty(typing.drawn) ? r :
				       s8_rect_union(typing.drawn, r);
		}
		if (!stop)
			break;
		line = stop + 1;
		y += line_height();
	}
	typing.caret_x = typing.x + width;
	typing.caret_y = y - font->ascent * text_scale + 1;
	typing.caret_h = s8_font_height(font) * text_scale;
	blink = 1;
	damage(was);
	damage(typing.drawn);
	damage(s8_rect(typing.caret_x - 1, typing.caret_y, 3,
		       typing.caret_h));
}

static void type_end(void)
{
	if (!typing.on)
		return;
	typing.on = 0;
	damage(s8_rect(typing.caret_x - 1, typing.caret_y, 3,
		       typing.caret_h));
	sel_timer();
}

/* ---- drawing the window ---- */

static void draw_tools(S8Surface *s, S8Rect dirty)
{
	int i, k;

	for (i = 0; i < TOOL_COUNT; i++) {
		S8Rect cell = s8_rect((i % 2) * CELL, (i / 2) * CELL, CELL,
				      CELL);
		int on = i == tool;

		if (s8_rect_empty(s8_rect_intersect(cell, dirty)))
			continue;
		s8_fill(s, cell, on ? S8_BLACK : S8_WHITE);
		s8_icon_shape(s, cell.x + 2, cell.y + 2, tool_icons[i],
			      on ? S8_WHITE : S8_BLACK);
		s8_vline(s, cell.x + CELL - 1, cell.y, CELL, S8_BLACK);
		s8_hline(s, cell.x, cell.y + CELL - 1, CELL, S8_BLACK);
	}
	/* How thick lines are, with a mark beside the one in use. */
	s8_fill(s, s8_rect(0, TOOLS_H, PAL_W - 1, win->h - STRIP_H - TOOLS_H),
		S8_WHITE);
	for (k = 0; k < 4; k++) {
		int mid = TOOLS_H + 1 + k * WIDTH_ROW + WIDTH_ROW / 2;

		s8_fill(s, s8_rect(14, mid - pens[k] / 2, 22, pens[k]),
			S8_BLACK);
		if (pens[k] != pen)
			continue;
		for (i = 0; i < 4; i++)
			s8_vline(s, 4 + i, mid - 3 + i, 7 - 2 * i, S8_BLACK);
	}
	s8_vline(s, PAL_W - 1, 0, win->h - STRIP_H, S8_BLACK);
}

/* A pattern, on a part of the window: lined up with that part's corner. */
static void draw_pattern(S8Surface *s, S8Rect r, const Pattern *p)
{
	int x, y;

	/* All of it where all of it may be drawn, which is the usual
	 * thing; and a pixel at a time where not. */
	if (s8_rect_contains(s->clip, r)) {
		for (y = 0; y < r.h; y++) {
			uint8_t *out = s->pixels + (r.y + y) * s->stride + r.x;
			const uint8_t *tile = spread[p->rows[y & 7]];

			for (x = 0; x + 8 <= r.w; x += 8)
				memcpy(out + x, tile, 8);
			memcpy(out + x, tile, r.w - x);
		}
		return;
	}
	for (y = 0; y < r.h; y++)
		for (x = 0; x < r.w; x++)
			s8_pixel(s, r.x + x, r.y + y,
				 pat_bit(p, x, y) ? S8_BLACK : S8_WHITE);
}

static void draw_strip(S8Surface *s, S8Rect dirty)
{
	const S8Theme *t = s8_theme();
	int top = win->h - STRIP_H, i;
	S8Rect swatch = s8_rect(4, top + 5, 32, 24);

	s8_fill(s, s8_rect(0, top + 1, win->w, STRIP_H - 1), t->face);
	s8_hline(s, 0, top, win->w, S8_BLACK);
	s8_frame(s, swatch, S8_BLACK);
	draw_pattern(s, s8_rect_inset(swatch, 1, 1), &patterns[pattern]);
	s8_vline(s, PAL_W - 1, top, STRIP_H, S8_BLACK);
	for (i = 0; i < PATTERN_COUNT; i++) {
		S8Rect cell = s8_rect(PAL_W + (i % PAT_COLS) * PAT_SIZE,
				      top + 1 + (i / PAT_COLS) * PAT_SIZE,
				      PAT_SIZE, PAT_SIZE);

		if (s8_rect_empty(s8_rect_intersect(cell, dirty)))
			continue;
		draw_pattern(s, s8_rect(cell.x, cell.y, PAT_SIZE - 1,
					PAT_SIZE - 1), &patterns[i]);
		s8_vline(s, cell.x + PAT_SIZE - 1, cell.y, PAT_SIZE, S8_BLACK);
		s8_hline(s, cell.x, cell.y + PAT_SIZE - 1, PAT_SIZE, S8_BLACK);
	}
}

/* Whether a pixel of the page shows black, floating selection and all. */
static int shows_black(int x, int y)
{
	if (sel.on && sel.floating && s8_rect_has(sel.r, x, y) &&
	    (!sel.shaped || bm_get(&sel.mask, x - sel.r.x, y - sel.r.y)))
		return bm_get(&sel.pix, x - sel.r.x, y - sel.r.y);
	return bm_get(&doc, x, y);
}

/* One dash of the line around a selection: black and white by turns, and
 * which turn it is moves on with time. */
static void ant(S8Surface *s, int x, int y)
{
	s8_pixel(s, x, y, ((x + y + ants) & 7) < 4 ? S8_BLACK : S8_WHITE);
}

static void draw_outline(S8Surface *s, S8Rect part)
{
	S8Rect r = in_window(sel.r);
	S8Rect in = s8_rect_intersect(r, part);
	int x, y;

	if (!sel.shaped || zoom != 1) {
		/* The four sides, as far as they are in what is being
		 * drawn: which is all this costs every time they march. */
		for (x = in.x; x < in.x + in.w; x++) {
			ant(s, x, r.y);
			ant(s, x, r.y + r.h - 1);
		}
		for (y = in.y; y < in.y + in.h; y++) {
			ant(s, r.x, y);
			ant(s, r.x + r.w - 1, y);
		}
		return;
	}
	/* Round a shape: wherever it has a neighbor that is not of it. */
	for (y = in.y; y < in.y + in.h; y++) {
		for (x = in.x; x < in.x + in.w; x++) {
			int mx, my;

			to_page(x, y, &mx, &my);
			mx -= sel.r.x;
			my -= sel.r.y;
			if (bm_get(&sel.mask, mx, my) &&
			    !(bm_get(&sel.mask, mx - 1, my) &&
			      bm_get(&sel.mask, mx + 1, my) &&
			      bm_get(&sel.mask, mx, my - 1) &&
			      bm_get(&sel.mask, mx, my + 1)))
				ant(s, x, y);
		}
	}
}

/* The part of the picture that shows, as it is: a pixel for a pixel. */
static void draw_page(S8Surface *s, S8Rect part, int beyond)
{
	S8Rect cv = canvas();
	uint8_t line[PAGE_W / 8 + 2];
	Bitmap row = { doc.w, 1, doc.stride, line };
	int y;

	for (y = part.y; y < part.y + part.h; y++) {
		uint8_t *out = s->pixels + y * s->stride + part.x;
		int py = view_y + y - cv.y;
		int px = view_x + part.x - cv.x;
		int n = part.w, i = 0;

		if (py >= doc.h) {
			memset(out, beyond, n);
			continue;
		}
		memcpy(line, doc.bits + py * doc.stride, doc.stride);
		if (sel.on && sel.floating && py >= sel.r.y &&
		    py < sel.r.y + sel.r.h)
			bm_blit(&row, sel.r.x, sel.r.y - py, &sel.pix,
				sel_mask(), BM_COPY);
		/* Pixel by pixel to where a byte begins, then a byte of
		 * picture at a time, then what is left. */
		for (; i < n && px < doc.w && (px & 7); i++, px++)
			out[i] = line[px >> 3] >> (7 - (px & 7)) & 1 ?
				 S8_BLACK : S8_WHITE;
		for (; i + 8 <= n && px + 8 <= doc.w; i += 8, px += 8)
			memcpy(out + i, spread[line[px >> 3]], 8);
		for (; i < n && px < doc.w; i++, px++)
			out[i] = line[px >> 3] >> (7 - (px & 7)) & 1 ?
				 S8_BLACK : S8_WHITE;
		if (i < n)
			memset(out + i, beyond, n - i);
	}
}

/* The same in FatBits: every pixel a square with a gap round it. */
static void draw_fat(S8Surface *s, S8Rect part, int beyond)
{
	S8Rect cv = canvas();
	int x0, y0, x1, y1, x, y;

	to_page(part.x, part.y, &x0, &y0);
	to_page(part.x + part.w - 1, part.y + part.h - 1, &x1, &y1);
	s8_fill(s, part, S8_WHITE);
	for (y = y0; y <= y1; y++) {
		for (x = x0; x <= x1; x++) {
			S8Rect dot = s8_rect(cv.x + (x - view_x) * FAT,
					     cv.y + (y - view_y) * FAT,
					     FAT - 1, FAT - 1);

			if (x >= doc.w || y >= doc.h)
				s8_fill(s, s8_rect(dot.x, dot.y, FAT, FAT),
					beyond);
			else if (shows_black(x, y))
				s8_fill(s, dot, S8_BLACK);
		}
	}
}

static void draw_canvas(S8Surface *s, S8Rect part)
{
	const S8Theme *t = s8_theme();
	S8Rect cv = canvas();
	S8Rect was = s8_clip(s, part);
	int i;

	if (zoom == 1)
		draw_page(s, part, t->shadow);
	else
		draw_fat(s, part, t->shadow);
	if (sel.on)
		draw_outline(s, part);
	/* A lasso on its way round: the line it has made so far. */
	for (i = 1; i < lasso_n; i++)
		s8_line(s, cv.x + (points[i - 1].x - view_x) * zoom,
			cv.y + (points[i - 1].y - view_y) * zoom,
			cv.x + (points[i].x - view_x) * zoom,
			cv.y + (points[i].y - view_y) * zoom, S8_BLACK);
	if (typing.on && blink) {
		S8Rect caret = in_window(s8_rect(typing.caret_x,
						 typing.caret_y, 1,
						 typing.caret_h));

		s8_fill(s, s8_rect(caret.x, caret.y, 1, caret.h), S8_BLACK);
	}
	s8_clip(s, was);
}

static void draw(S8Window *w, S8Surface *s, S8Rect dirty)
{
	const S8Theme *t = s8_theme();
	S8Rect cv = canvas();
	S8Rect part = s8_rect_intersect(dirty, cv);

	if (!s8_rect_empty(part))
		draw_canvas(s, part);
	if (dirty.x < PAL_W && dirty.y < w->h - STRIP_H)
		draw_tools(s, dirty);
	if (dirty.y + dirty.h > w->h - STRIP_H)
		draw_strip(s, dirty);
	/* The corner the two scroll bars leave between them. */
	s8_fill(s, s8_rect(w->w - BAR, cv.h + 1, BAR, BAR - 1), t->face);
}

/* ---- the tools at work ---- */

static int shift_down, option_down;	/* as the mouse went down */
static int track_x, track_y;		/* where it is in the window */
static int last_x, last_y;		/* the pixel it was last over */

/*
 * Waits for the mouse to move with its button held (or for timeout ms, if
 * that is not negative) and says which pixel of the page it is over.
 * Returns 0 once the button is let go: and the place is good then too.
 */
static int follow(int *x, int *y, int timeout)
{
	int held = s8_track(win, &track_x, &track_y, timeout);

	to_page(track_x, track_y, x, y);
	last_x = *x;
	last_y = *y;
	return held;
}

/* With the grid on, shapes begin and end on every eighth pixel. */
static void snap(int *x, int *y)
{
	if (!grid)
		return;
	*x = (*x + GRID / 2) / GRID * GRID;
	*y = (*y + GRID / 2) / GRID * GRID;
}

/* With Shift held, a line keeps to level, upright or halfway between, and
 * a shape is as wide as it is high. */
static void square_up(int x0, int y0, int *x, int *y, int line)
{
	int dx = *x - x0, dy = *y - y0;
	int ax = abs(dx), ay = abs(dy);
	int d = ax < ay ? ax : ay;

	if (!shift_down)
		return;
	if (line && ax > 2 * ay) {
		*y = y0;
	} else if (line && ay > 2 * ax) {
		*x = x0;
	} else {
		*x = x0 + (dx < 0 ? -d : d);
		*y = y0 + (dy < 0 ? -d : d);
	}
}

static S8Rect grown(S8Rect r, int by)
{
	return s8_rect(r.x - by, r.y - by, r.w + 2 * by, r.h + 2 * by);
}

static void put_shape(int kind, int x0, int y0, int x1, int y1)
{
	S8Rect r = between(x0, y0, x1, y1);
	const Pattern *fill = &patterns[pattern];

	switch (kind) {
	case T_LINE:
		bm_line(&doc, x0, y0, x1, y1, pen, &patterns[PAT_BLACK]);
		break;
	case T_RECT:
		bm_rect(&doc, r, pen, 0);
		break;
	case T_RECT_FILL:
		bm_rect(&doc, r, pen, fill);
		break;
	case T_RRECT:
		bm_round_rect(&doc, r, pen, 0);
		break;
	case T_RRECT_FILL:
		bm_round_rect(&doc, r, pen, fill);
		break;
	case T_OVAL:
		bm_oval(&doc, r, pen, 0);
		break;
	case T_OVAL_FILL:
		bm_oval(&doc, r, pen, fill);
		break;
	}
}

/* Lines and the shapes that are stretched from one corner to another. */
static void use_stretch(int x0, int y0)
{
	S8Rect was = s8_rect(0, 0, 0, 0), now;
	int x = x0, y = y0, held;

	snap(&x0, &y0);
	mark();
	do {
		held = follow(&x, &y, -1);
		snap(&x, &y);
		square_up(x0, y0, &x, &y, tool == T_LINE);
		restore(was);
		put_shape(tool, x0, y0, x, y);
		now = between(x0, y0, x, y);
		if (tool == T_LINE) {
			now.w += pen - 1;
			now.h += pen - 1;
		}
		damage(s8_rect_empty(was) ? now : s8_rect_union(was, now));
		was = now;
	} while (held);
}

/* The pencil draws black, unless it starts on black: then white. */
static void use_pencil(int x, int y)
{
	const Pattern *p = &patterns[bm_get(&doc, x, y) ? PAT_WHITE :
						    PAT_BLACK];
	int px = x, py = y, held = 1;

	mark();
	for (;;) {
		bm_line(&doc, px, py, x, y, 1, p);
		damage(between(px, py, x, y));
		px = x;
		py = y;
		if (!held)
			break;
		held = follow(&x, &y, -1);
	}
}

/* The brush, put down once: its shape, in the pattern. */
static void dab(int x, int y)
{
	int size = brushes[brush].size, i, j;

	x -= size / 2;
	y -= size / 2;
	for (j = 0; j < size; j++)
		for (i = 0; i < size; i++)
			if (brushes[brush].rows[j] & (0x8000 >> i))
				bm_put(&doc, x + i, y + j,
				       pat_bit(&patterns[pattern], x + i,
					       y + j));
}

static void use_brush(int x, int y)
{
	int size = brushes[brush].size;
	int px = x, py = y, held = 1;

	mark();
	for (;;) {
		/* Every pixel of the way from where it was. */
		int dx = abs(x - px), dy = abs(y - py);
		int sx = px < x ? 1 : -1, sy = py < y ? 1 : -1;
		int err = dx - dy, cx = px, cy = py;

		for (;;) {
			int twice = 2 * err;

			dab(cx, cy);
			if (cx == x && cy == y)
				break;
			if (twice > -dy) {
				err -= dy;
				cx += sx;
			}
			if (twice < dx) {
				err += dx;
				cy += sy;
			}
		}
		damage(grown(between(px, py, x, y), size));
		px = x;
		py = y;
		if (!held)
			break;
		held = follow(&x, &y, -1);
	}
}

static void use_eraser(int x, int y)
{
	int px = x, py = y, held = 1;

	mark();
	for (;;) {
		bm_line(&doc, px - ERASER / 2, py - ERASER / 2, x - ERASER / 2,
			y - ERASER / 2, ERASER, &patterns[PAT_WHITE]);
		damage(grown(between(px, py, x, y), ERASER));
		px = x;
		py = y;
		if (!held)
			break;
		held = follow(&x, &y, -1);
	}
}

/* Dots of the pattern, scattered round where the can points: more of
 * them the longer it stays. */
static void use_spray(int x, int y)
{
	static unsigned seed = 1;
	int held, i;

	mark();
	do {
		held = follow(&x, &y, SPRAY_MS);
		for (i = 0; i < 24; i++) {
			int dx, dy;

			seed = seed * 1103515245u + 12345u;
			dx = (int)(seed >> 16) % 21 - 10;
			seed = seed * 1103515245u + 12345u;
			dy = (int)(seed >> 16) % 21 - 10;
			if (dx * dx + dy * dy > 100)
				continue;
			bm_put(&doc, x + dx, y + dy,
			       pat_bit(&patterns[pattern], x + dx, y + dy));
		}
		damage(s8_rect(x - 10, y - 10, 21, 21));
	} while (held);
}

/* A shape drawn freehand: a line where the mouse goes, and, for the kind
 * that is filled, the pattern inside it once the mouse is let go. */
static void use_free(int x, int y)
{
	S8Rect box = s8_rect(x, y, 1, 1);
	int px = x, py = y, held = 1, n = 0, i;

	mark();
	for (;;) {
		bm_line(&doc, px, py, x, y, pen, &patterns[PAT_BLACK]);
		damage(grown(between(px, py, x, y), pen));
		box = s8_rect_union(box, s8_rect(x, y, 1, 1));
		if (n < MAX_POINTS &&
		    (!n || points[n - 1].x != x || points[n - 1].y != y)) {
			points[n].x = x;
			points[n].y = y;
			n++;
		}
		px = x;
		py = y;
		if (!held)
			break;
		held = follow(&x, &y, -1);
	}
	if (tool != T_FREE_FILL || n < 3)
		return;
	bm_polygon(&doc, points, n, &patterns[pattern]);
	for (i = 0; i < n; i++)
		bm_line(&doc, points[i].x, points[i].y, points[(i + 1) % n].x,
			points[(i + 1) % n].y, pen, &patterns[PAT_BLACK]);
	damage(grown(box, pen));
}

/* The hand takes hold of the page and moves it under the window. */
static void use_hand(void)
{
	int from_x = track_x, from_y = track_y;
	int was_x = view_x, was_y = view_y, held;

	do {
		int x = view_x, y = view_y;

		held = s8_track(win, &track_x, &track_y, -1);
		view_x = was_x - (track_x - from_x) / zoom;
		view_y = was_y - (track_y - from_y) / zoom;
		place_bars();
		if (view_x != x || view_y != y)
			s8_invalidate(win, canvas());
	} while (held);
}

/* The four sides of a rectangle of the page, and no more than them. */
static void damage_frame(S8Rect r)
{
	damage(s8_rect(r.x, r.y, r.w, 1));
	damage(s8_rect(r.x, r.y + r.h - 1, r.w, 1));
	damage(s8_rect(r.x, r.y, 1, r.h));
	damage(s8_rect(r.x + r.w - 1, r.y, 1, r.h));
}

static void use_marquee(int x0, int y0)
{
	int x = x0, y = y0, held;

	snap(&x0, &y0);
	do {
		S8Rect was = sel.r;
		int had = sel.on;

		held = follow(&x, &y, -1);
		snap(&x, &y);
		sel.on = 1;
		sel.r = s8_rect_intersect(between(x0, y0, x, y), page_rect());
		if (had) {
			/* The old sides first, so that the two lots of
			 * four do not run into one big piece to draw. */
			damage_frame(was);
			s8_update();
		}
		damage_frame(sel.r);
	} while (held);
	/* A click is not a selection. */
	if (sel.r.w < 2 || sel.r.h < 2) {
		sel_forget();
		return;
	}
	sel_timer();
	update_menus();
}

/*
 * The lasso: whatever the loop goes round is selected, and the loop is
 * then drawn in to hug it. The shape is the inside of the loop, with the
 * loop; less the white that reaches its edge.
 */
static void use_lasso(int x, int y)
{
	S8Rect box = s8_rect(x, y, 1, 1), tight;
	Bitmap part, cut;
	int held = 1, n, i;

	lasso_n = 0;
	for (;;) {
		if (x < 0)
			x = 0;
		if (y < 0)
			y = 0;
		if (x >= doc.w)
			x = doc.w - 1;
		if (y >= doc.h)
			y = doc.h - 1;
		n = lasso_n;
		if (n < MAX_POINTS &&
		    (!n || points[n - 1].x != x || points[n - 1].y != y)) {
			points[n].x = x;
			points[n].y = y;
			lasso_n++;
			box = s8_rect_union(box, s8_rect(x, y, 1, 1));
			if (n)
				damage(grown(between(points[n - 1].x,
						     points[n - 1].y, x, y),
					     1));
		}
		if (!held)
			break;
		held = follow(&x, &y, -1);
	}
	n = lasso_n;
	lasso_n = 0;
	damage(grown(box, 1));
	if (n < 3 || box.w < 2 || box.h < 2 || bm_init(&sel.mask, box.w, box.h))
		return;
	for (i = 0; i < n; i++) {
		points[i].x -= box.x;
		points[i].y -= box.y;
	}
	bm_polygon(&sel.mask, points, n, &patterns[PAT_BLACK]);
	for (i = 0; i < n; i++)
		bm_line(&sel.mask, points[i].x, points[i].y,
			points[(i + 1) % n].x, points[(i + 1) % n].y, 1,
			&patterns[PAT_BLACK]);
	if (!bm_init(&part, box.w, box.h)) {
		bm_blit(&part, -box.x, -box.y, &doc, 0, BM_COPY);
		bm_tighten(&sel.mask, &part);
		bm_free(&part);
	}
	/* Cut down to what is left of it. */
	tight = bm_bounds(&sel.mask);
	if (s8_rect_empty(tight) || bm_init(&cut, tight.w, tight.h)) {
		bm_free(&sel.mask);
		return;
	}
	bm_blit(&cut, -tight.x, -tight.y, &sel.mask, 0, BM_COPY);
	bm_free(&sel.mask);
	sel.mask = cut;
	sel.on = 1;
	sel.shaped = 1;
	sel.floating = 0;
	sel.r = s8_rect(box.x + tight.x, box.y + tight.y, tight.w, tight.h);
	damage(sel.r);
	sel_timer();
	update_menus();
}

/* A selection taken hold of and moved; with Option, a copy stays behind. */
static void drag_selection(int x, int y)
{
	int from_x = x, from_y = y, held;
	S8Rect start;

	mark();
	if (sel_lift(option_down)) {
		s8_beep();
		return;
	}
	start = sel.r;
	do {
		S8Rect was = sel.r;
		int dx, dy;

		held = follow(&x, &y, -1);
		dx = x - from_x;
		dy = y - from_y;
		snap(&dx, &dy);
		sel.r.x = start.x + dx;
		sel.r.y = start.y + dy;
		if (!s8_rect_equal(was, sel.r))
			damage(s8_rect_union(was, sel.r));
	} while (held);
}

static void type_start(int x, int y)
{
	type_end();
	memset(&typing, 0, sizeof(typing));
	typing.on = 1;
	typing.x = x;
	typing.y = y;
	type_draw();
	sel_timer();
}

/* ---- shapes with many corners: a click for each ---- */

static void poly_show(int x, int y)
{
	S8Rect was = poly.drawn, box = s8_rect(x, y, 1, 1);
	int i;

	restore(was);
	for (i = 0; i < poly.n; i++) {
		int nx = i + 1 < poly.n ? points[i + 1].x : x;
		int ny = i + 1 < poly.n ? points[i + 1].y : y;

		bm_line(&doc, points[i].x, points[i].y, nx, ny, pen,
			&patterns[PAT_BLACK]);
		box = s8_rect_union(box, s8_rect(points[i].x, points[i].y, 1,
						 1));
	}
	box = grown(box, pen);
	damage(s8_rect_empty(was) ? box : s8_rect_union(was, box));
	poly.drawn = box;
}

/* The last corner is joined to the first, and the shape is done; or with
 * cancel it is taken away again. */
static void poly_end(int cancel)
{
	int i;

	if (!poly.on)
		return;
	poly.on = 0;
	restore(poly.drawn);
	damage(poly.drawn);
	if (cancel)
		return;
	if (poly.filled && poly.n > 2)
		bm_polygon(&doc, points, poly.n, &patterns[pattern]);
	for (i = 0; i < poly.n; i++)
		bm_line(&doc, points[i].x, points[i].y,
			points[(i + 1) % poly.n].x, points[(i + 1) % poly.n].y,
			pen, &patterns[PAT_BLACK]);
}

static void poly_click(S8Event *ev, int x, int y)
{
	snap(&x, &y);
	if (!poly.on) {
		mark();
		memset(&poly, 0, sizeof(poly));
		poly.on = 1;
		poly.filled = tool == T_POLY_FILL;
	}
	/* A second click in one place, or one back where it began. */
	if (ev->clicks >= 2 || poly.n >= MAX_POINTS ||
	    (poly.n > 2 && abs(x - points[0].x) <= 3 &&
	     abs(y - points[0].y) <= 3)) {
		poly_end(0);
		return;
	}
	points[poly.n].x = x;
	points[poly.n].y = y;
	poly.n++;
	poly_show(x, y);
}

static void choose_tool(int t)
{
	if (t == tool || t < 0 || t >= TOOL_COUNT)
		return;
	type_end();
	poly_end(0);
	tool = t;
	s8_invalidate(win, s8_rect(0, 0, PAL_W, TOOLS_H));
}

static void canvas_down(S8Event *ev)
{
	int x, y;

	to_page(ev->x, ev->y, &x, &y);
	shift_down = ev->mods & S8_MOD_SHIFT;
	option_down = ev->mods & S8_MOD_OPTION;
	track_x = ev->x;
	track_y = ev->y;
	last_x = x;
	last_y = y;
	if (tool == T_HAND) {
		use_hand();
		return;
	}
	if (tool == T_LASSO || tool == T_MARQUEE) {
		if (sel.on && s8_rect_has(sel.r, x, y)) {
			drag_selection(x, y);
			return;
		}
		sel_drop();
		if (tool == T_LASSO)
			use_lasso(x, y);
		else
			use_marquee(x, y);
		return;
	}
	sel_drop();
	if (!s8_rect_has(page_rect(), x, y))
		return;
	switch (tool) {
	case T_TEXT:
		type_start(x, y);
		break;
	case T_BUCKET:
		mark();
		damage(bm_flood(&doc, x, y, &patterns[pattern]));
		break;
	case T_SPRAY:
		use_spray(x, y);
		break;
	case T_BRUSH:
		use_brush(x, y);
		break;
	case T_PENCIL:
		use_pencil(x, y);
		break;
	case T_ERASER:
		use_eraser(x, y);
		break;
	case T_FREE:
	case T_FREE_FILL:
		use_free(x, y);
		break;
	case T_POLY:
	case T_POLY_FILL:
		poly_click(ev, x, y);
		break;
	default:
		use_stretch(x, y);
		break;
	}
}

/* ---- what the menus do ---- */

static int clone(Bitmap *to, const Bitmap *from)
{
	if (bm_init(to, from->w, from->h))
		return -1;
	bm_copy(to, from);
	return 0;
}

static void set_zoom(int z)
{
	S8Rect cv = canvas();
	/* What stays in the middle: the selection, or else wherever the
	 * mouse was last at work. */
	int cx = sel.on ? sel.r.x + sel.r.w / 2 : last_x;
	int cy = sel.on ? sel.r.y + sel.r.h / 2 : last_y;

	zoom = z;
	view_x = cx - cv.w / zoom / 2;
	view_y = cy - cv.h / zoom / 2;
	place_bars();
	s8_invalidate(win, cv);
	update_menus();
}

static void erase_all(void)
{
	sel_drop();
	mark();
	bm_fill_rect(&doc, page_rect(), &patterns[PAT_WHITE]);
	s8_invalidate(win, canvas());
}

static void do_undo(void)
{
	uint8_t *bits;

	if (!have_undo) {
		s8_beep();
		return;
	}
	type_end();
	poly.on = 0;
	/* The picture as it looks now is what Undo next goes back to: so
	 * that undoing twice is doing again. */
	flatten(&spare);
	sel_forget();
	bits = doc.bits;
	doc.bits = undo.bits;
	undo.bits = spare.bits;
	spare.bits = bits;
	changed = 1;
	s8_invalidate(win, canvas());
	update_menus();
}

/* Returns 0 if there was something to copy and room to keep it. */
static int do_copy(void)
{
	Bitmap pix, mask = { 0 };

	if (!sel.on)
		return -1;
	if (sel.floating) {
		if (clone(&pix, &sel.pix))
			return -1;
	} else {
		if (bm_init(&pix, sel.r.w, sel.r.h))
			return -1;
		bm_blit(&pix, -sel.r.x, -sel.r.y, &doc, 0, BM_COPY);
	}
	if (sel.shaped && clone(&mask, &sel.mask)) {
		bm_free(&pix);
		return -1;
	}
	bm_free(&scrap.pix);
	bm_free(&scrap.mask);
	scrap.pix = pix;
	scrap.mask = mask;
	scrap.shaped = sel.shaped;
	scrap.on = 1;
	update_menus();
	return 0;
}

static void do_clear(void)
{
	if (!sel.on)
		return;
	mark();
	if (!sel.floating)
		bm_blit(&doc, sel.r.x, sel.r.y, 0, sel_mask(), BM_ERASE);
	sel_forget();
}

/* What was copied comes back floating in the middle of the window. */
static void do_paste(void)
{
	S8Rect cv = canvas();
	Bitmap pix, mask = { 0 };

	if (!scrap.on)
		return;
	type_end();
	poly_end(0);
	if (clone(&pix, &scrap.pix))
		return;
	if (scrap.shaped && clone(&mask, &scrap.mask)) {
		bm_free(&pix);
		return;
	}
	mark();
	sel_drop();
	sel.on = 1;
	sel.floating = 1;
	sel.shaped = scrap.shaped;
	sel.pix = pix;
	sel.mask = mask;
	sel.r = s8_rect(view_x + (cv.w / zoom - pix.w) / 2,
			view_y + (cv.h / zoom - pix.h) / 2, pix.w, pix.h);
	if (sel.r.x < 0)
		sel.r.x = 0;
	if (sel.r.y < 0)
		sel.r.y = 0;
	choose_tool(sel.shaped ? T_LASSO : T_MARQUEE);
	damage(sel.r);
	sel_timer();
	update_menus();
}

/* Things done to what is selected, which is lifted for them. */
static void change_selection(int what)
{
	S8Rect was = sel.r;
	int x, y;

	if (!sel.on)
		return;
	mark();
	if (sel_lift(0)) {
		s8_beep();
		return;
	}
	switch (what) {
	case E_INVERT:
		bm_blit(&sel.pix, 0, 0, 0, sel_mask(), BM_INVERT);
		break;
	case E_FILL:
		for (y = 0; y < sel.r.h; y++)
			for (x = 0; x < sel.r.w; x++)
				if (!sel.shaped || bm_get(&sel.mask, x, y))
					bm_put(&sel.pix, x, y,
					       pat_bit(&patterns[pattern],
						       sel.r.x + x,
						       sel.r.y + y));
		break;
	case E_FLIP_H:
	case E_FLIP_V:
		bm_flip(&sel.pix, what == E_FLIP_V);
		if (sel.shaped)
			bm_flip(&sel.mask, what == E_FLIP_V);
		break;
	case E_ROTATE:
		if (bm_rotate(&sel.pix) || (sel.shaped && bm_rotate(&sel.mask)))
			break;
		/* About its middle. */
		sel.r = s8_rect(was.x + (was.w - was.h) / 2,
				was.y + (was.h - was.w) / 2, was.h, was.w);
		break;
	}
	damage(s8_rect_union(was, sel.r));
}

/* ---- files ---- */

static const char *name_of(const char *p)
{
	const char *slash = strrchr(p, '/');

	return slash ? slash + 1 : p;
}

static void complain(const char *what, const char *name, const char *why)
{
	char text[400];

	snprintf(text, sizeof(text), "%s " LQ "%s" RQ "%s%s.", what, name,
		 why ? ": " : "", why ? why : "");
	s8_alert("alert_caution", text, "OK", 0, 0);
}

/* Starts afresh with whatever picture is now in doc. */
static void reset(const char *new_path, const char *new_title)
{
	type_end();
	poly.on = 0;
	sel_forget();
	have_undo = 0;
	changed = 0;
	zoom = 1;
	view_x = view_y = 0;
	snprintf(path, sizeof(path), "%s", new_path);
	snprintf(title, sizeof(title), "%s", new_title);
	s8_window_title(win, title);
	place_bars();
	s8_invalidate_all(win);
	update_menus();
}

static int load(const char *from)
{
	char err[200];
	uint8_t *bits;

	if (paint_read(from, &spare, err)) {
		complain("Could not open", name_of(from), err);
		return -1;
	}
	bits = doc.bits;
	doc.bits = spare.bits;
	spare.bits = bits;
	reset(from, name_of(from));
	return 0;
}

static int save_to(const char *to)
{
	char err[200], dir[512];
	char *slash;

	flatten(&spare);
	if (paint_write(to, &spare, err)) {
		complain("Could not save", name_of(to), err);
		return -1;
	}
	if (to != path)
		snprintf(path, sizeof(path), "%s", to);
	snprintf(title, sizeof(title), "%s", name_of(path));
	s8_window_title(win, title);
	changed = 0;
	/* The Finder may have the folder open: it should see the file. */
	snprintf(dir, sizeof(dir), "%s", path);
	slash = strrchr(dir, '/');
	if (slash && slash != dir)
		*slash = 0;
	s8_send("", S8_AE_REFRESH, dir);
	update_menus();
	return 0;
}

/* Asks for a name and saves under it, beside where the picture is or in
 * the Documents folder. Returns 0 if it was saved. */
static int save_as(void)
{
	char name[64], to[600], dir[512], text[200];
	char *slash;

	snprintf(name, sizeof(name), "%s", title);
	if (s8_ask("Save this picture as:", name, sizeof(name), "Save",
		   "Cancel") != 1 || !name[0])
		return -1;
	if (strchr(name, '/') || name[0] == '.') {
		complain("The name", name, "cannot be used: no slashes, and "
			 "no period at the start");
		return -1;
	}
	if (path[0]) {
		snprintf(dir, sizeof(dir), "%s", path);
		slash = strrchr(dir, '/');
		if (slash)
			*slash = 0;
	} else {
		snprintf(dir, sizeof(dir), "%s/Documents",
			 strcmp(s8_root(), "/") ? s8_root() : "");
		mkdir(dir, 0755);
	}
	snprintf(to, sizeof(to), "%s/%s", dir, name);
	if (strcmp(to, path) && !access(to, F_OK)) {
		snprintf(text, sizeof(text), "Replace the existing " LQ "%s" RQ
			 "?", name);
		if (s8_alert("alert_caution", text, "Replace", "Cancel", 0)
		    != 1)
			return -1;
	}
	return save_to(to);
}

static int save(void)
{
	return path[0] ? save_to(path) : save_as();
}

/* Before the picture is let go of: asks whether to save what has changed.
 * Returns 0 if it may go. */
static int let_go(void)
{
	char text[200];
	int answer;

	if (!changed)
		return 0;
	snprintf(text, sizeof(text), "Save changes to the picture " LQ "%s" RQ
		 " first?", title);
	answer = s8_alert("alert_caution", text, "Save", "Cancel",
			  "Don\xE2\x80\x99t Save");
	if (answer == 2)
		return -1;
	return answer == 1 ? save() : 0;
}

static void do_new(void)
{
	if (let_go())
		return;
	bm_fill_rect(&doc, page_rect(), &patterns[PAT_WHITE]);
	reset("", "untitled");
}

static void do_open(void)
{
	char from[400];

	snprintf(from, sizeof(from), "%s/Documents/",
		 strcmp(s8_root(), "/") ? s8_root() : "");
	if (s8_ask("Open the picture at:", from, sizeof(from), "Open",
		   "Cancel") != 1 || !from[0] || let_go())
		return;
	load(from);
}

static void do_revert(void)
{
	char text[200], from[512];

	if (!path[0])
		return;
	snprintf(text, sizeof(text), "Go back to " LQ "%s" RQ " as it was "
		 "last saved?", title);
	if (s8_alert("alert_caution", text, "Revert", "Cancel", 0) != 1)
		return;
	snprintf(from, sizeof(from), "%s", path);
	load(from);
}

static void do_quit(void)
{
	if (!let_go())
		s8_quit();
}

static void set_flag(S8Item *items, int count, int id, int flag, int on)
{
	int i;

	for (i = 0; i < count; i++)
		if (items[i].id == id)
			items[i].flags = on ? items[i].flags | flag :
					      items[i].flags & ~flag;
}

static void update_menus(void)
{
	static unsigned sent = ~0u;
	unsigned now = have_undo | sel.on << 1 | scrap.on << 2 |
		       (path[0] && changed) << 3 | grid << 4 |
		       (zoom != 1) << 5 | brush << 6 | text_font << 9 |
		       text_style << 11 | text_scale << 17;
	int i;

	if (now == sent)
		return;
	sent = now;
#define DIM(items, id, off) \
	set_flag(items, COUNT(items), id, S8_MI_DISABLED, off)
#define TICK(items, id, on) \
	set_flag(items, COUNT(items), id, S8_MI_CHECKED, on)
	DIM(file_items, F_REVERT, !(path[0] && changed));
	DIM(edit_items, E_UNDO, !have_undo);
	DIM(edit_items, E_PASTE, !scrap.on);
	for (i = E_CUT; i <= E_ROTATE; i++)
		if (i != E_PASTE && i != E_SELECT_ALL)
			DIM(edit_items, i, !sel.on);
	TICK(goodies_items, G_GRID, grid);
	TICK(goodies_items, G_FATBITS, zoom != 1);
	for (i = 0; i < BRUSH_COUNT; i++)
		TICK(goodies_items, G_BRUSH + i, i == brush);
	for (i = 0; i < 3; i++)
		TICK(font_items, N_FONT + i, i == text_font);
	TICK(style_items, S_PLAIN, !text_style);
	TICK(style_items, S_BOLD, text_style & S8_BOLD);
	TICK(style_items, S_ITALIC, text_style & S8_ITALIC);
	TICK(style_items, S_UNDERLINE, text_style & S8_UNDERLINE);
	TICK(style_items, S_OUTLINE, text_style & S8_OUTLINE);
	TICK(style_items, S_SHADOW, text_style & S8_SHADOW);
	TICK(style_items, S_SMALL, text_scale == 1);
	TICK(style_items, S_LARGE, text_scale == 2);
#undef DIM
#undef TICK
	s8_menus(menus, COUNT(menus));
}

/* The type that the text tool sets: what is being typed is set again. */
static void set_type(int item)
{
	static const int bits[] = { S8_BOLD, S8_ITALIC, S8_UNDERLINE,
				    S8_OUTLINE, S8_SHADOW };

	if (item >= N_FONT && item < N_FONT + 3)
		text_font = item - N_FONT;
	else if (item == S_PLAIN)
		text_style = 0;
	else if (item == S_SMALL || item == S_LARGE)
		text_scale = item == S_LARGE ? 2 : 1;
	else
		text_style ^= bits[item - S_BOLD];
	/* Outlined and shadowed are one or the other. */
	if (item == S_OUTLINE)
		text_style &= ~S8_SHADOW;
	if (item == S_SHADOW)
		text_style &= ~S8_OUTLINE;
	if (typing.on)
		type_draw();
	update_menus();
}

static void menu(int item)
{
	if (item >= N_FONT) {
		set_type(item);
		return;
	}
	if (item >= G_BRUSH) {
		brush = item - G_BRUSH;
		update_menus();
		return;
	}
	/* Whatever was half done is done with first. */
	if (item != E_UNDO) {
		type_end();
		poly_end(0);
	}
	switch (item) {
	case F_NEW:
		do_new();
		break;
	case F_OPEN:
		do_open();
		break;
	case F_CLOSE:
	case F_QUIT:
		do_quit();
		break;
	case F_SAVE:
		save();
		break;
	case F_SAVE_AS:
		save_as();
		break;
	case F_REVERT:
		do_revert();
		break;
	case E_UNDO:
		do_undo();
		break;
	case E_CUT:
		if (!do_copy())
			do_clear();
		break;
	case E_COPY:
		do_copy();
		break;
	case E_PASTE:
		do_paste();
		break;
	case E_CLEAR:
		do_clear();
		break;
	case E_SELECT_ALL:
		choose_tool(T_MARQUEE);
		sel_set(page_rect());
		break;
	case E_INVERT:
	case E_FILL:
	case E_FLIP_H:
	case E_FLIP_V:
	case E_ROTATE:
		change_selection(item);
		break;
	case G_GRID:
		grid = !grid;
		update_menus();
		break;
	case G_FATBITS:
		set_zoom(zoom == 1 ? FAT : 1);
		break;
	}
}

/* ---- the mouse and the keyboard ---- */

static void palette_down(S8Event *ev)
{
	int k;

	if (ev->y < TOOLS_H) {
		int t = ev->y / CELL * 2 + (ev->x >= CELL);

		choose_tool(t);
		/* Twice on a tool is a short way to something. */
		if (ev->clicks < 2)
			return;
		if (t == T_ERASER)
			erase_all();
		else if (t == T_PENCIL)
			set_zoom(zoom == 1 ? FAT : 1);
		else if (t == T_MARQUEE)
			sel_set(page_rect());
		return;
	}
	k = (ev->y - TOOLS_H - 1) / WIDTH_ROW;
	if (k >= 0 && k < 4 && pens[k] != pen) {
		pen = pens[k];
		s8_invalidate(win, s8_rect(0, TOOLS_H, PAL_W,
					   win->h - STRIP_H - TOOLS_H));
	}
}

static void strip_down(S8Event *ev)
{
	int top = win->h - STRIP_H;
	int column = (ev->x - PAL_W) / PAT_SIZE;
	int row = (ev->y - top - 1) / PAT_SIZE;

	if (ev->x < PAL_W || column >= PAT_COLS || row < 0 || row > 1)
		return;
	pattern = row * PAT_COLS + column;
	s8_invalidate(win, s8_rect(0, top, PAL_W, STRIP_H));
}

static void type_key(S8Event *ev)
{
	char utf8[4];
	int n = 0;

	if (ev->key == S8_KEY_BACKSPACE || ev->key == S8_KEY_DELETE) {
		if (!typing.len)
			return;
		typing.len--;
		while (typing.len > 0 &&
		       ((unsigned char)typing.text[typing.len] & 0xC0) == 0x80)
			typing.len--;
	} else if (ev->key == S8_KEY_RETURN || ev->key == S8_KEY_ENTER) {
		utf8[n++] = '\n';
	} else if (ev->key == S8_KEY_NONE && ev->ch >= 0x20 && ev->ch < 0x7F) {
		utf8[n++] = ev->ch;
	} else if (ev->key == S8_KEY_NONE && ev->ch >= 0xA0 && ev->ch < 0x800) {
		utf8[n++] = 0xC0 | ev->ch >> 6;
		utf8[n++] = 0x80 | (ev->ch & 0x3F);
	} else {
		return;
	}
	if (typing.len + n >= (int)sizeof(typing.text)) {
		s8_beep();
		return;
	}
	/* Before the first of it goes on: this is what Undo takes off. */
	if (s8_rect_empty(typing.drawn) && !typing.len)
		mark();
	memcpy(typing.text + typing.len, utf8, n);
	typing.len += n;
	type_draw();
}

static int key(S8Event *ev)
{
	int dx = 0, dy = 0;

	if (ev->mods & S8_MOD_CMD)
		return 0;
	if (typing.on) {
		type_key(ev);
		return 1;
	}
	switch (ev->key) {
	case S8_KEY_ESCAPE:
		poly_end(1);
		return 1;
	case S8_KEY_BACKSPACE:
	case S8_KEY_DELETE:
		do_clear();
		return 1;
	case S8_KEY_LEFT:
		dx = -1;
		break;
	case S8_KEY_RIGHT:
		dx = 1;
		break;
	case S8_KEY_UP:
		dy = -1;
		break;
	case S8_KEY_DOWN:
		dy = 1;
		break;
	default:
		return 0;
	}
	/* The arrows move what is selected a pixel at a time. */
	if (sel.on) {
		S8Rect was = sel.r;

		if (!sel.floating) {
			mark();
			if (sel_lift(0))
				return 1;
		}
		sel.r.x += dx;
		sel.r.y += dy;
		damage(s8_rect_union(was, sel.r));
	}
	return 1;
}

static int window_event(S8Window *w, S8Event *ev)
{
	S8Rect cv = canvas();
	int x, y;

	switch (ev->type) {
	case S8_EV_MOUSE_DOWN:
		if (s8_rect_has(cv, ev->x, ev->y))
			canvas_down(ev);
		else if (ev->y >= w->h - STRIP_H)
			strip_down(ev);
		else if (ev->x < PAL_W - 1)
			palette_down(ev);
		return 1;
	case S8_EV_MOUSE_MOVE:
		if (!s8_rect_has(cv, ev->x, ev->y)) {
			s8_cursor(S8_CURSOR_ARROW);
			return 1;
		}
		s8_cursor(tool == T_HAND ? S8_CURSOR_HAND :
			  tool == T_TEXT ? S8_CURSOR_IBEAM : S8_CURSOR_CROSS);
		to_page(ev->x, ev->y, &x, &y);
		last_x = x;
		last_y = y;
		if (poly.on) {
			snap(&x, &y);
			poly_show(x, y);
		}
		return 1;
	case S8_EV_KEY:
		return key(ev);
	case S8_EV_CLOSE:
		do_quit();
		return 1;
	case S8_EV_SIZED:
		place_bars();
		return 1;
	case S8_EV_ACTIVE:
	case S8_EV_IDLE:
		update_menus();
		return 1;
	}
	return 0;
}

static void scrolled(S8Control *c, int part)
{
	S8Rect cv = canvas();
	int line = zoom == 1 ? 16 : 2;
	int page = (c == vbar ? cv.h : cv.w) / zoom - line;
	long value = c->value;

	switch (part) {
	case S8_SB_UP:
		value -= line;
		break;
	case S8_SB_DOWN:
		value += line;
		break;
	case S8_SB_PAGE_UP:
		value -= page;
		break;
	case S8_SB_PAGE_DOWN:
		value += page;
		break;
	}
	s8_control_value(c, value);
	if (c == vbar)
		view_y = c->value;
	else
		view_x = c->value;
	s8_invalidate(win, cv);
}

/* Five times a second while there is something to show for it: the dashes
 * round a selection move on, and the mark where text goes winks. */
static void tick(void)
{
	if (sel.on && win->active) {
		ants = (ants + 1) & 7;
		if (!sel.shaped || zoom != 1)
			damage_frame(sel.r);
		else if (sel.r.w * sel.r.h <= 96 * 96)
			damage(sel.r);
	}
	if (typing.on) {
		blink = !blink;
		damage(s8_rect(typing.caret_x, typing.caret_y, 1,
			       typing.caret_h));
	}
}

static int app_event(S8Event *ev)
{
	switch (ev->type) {
	case S8_EV_MENU:
		menu(ev->item);
		return 1;
	case S8_EV_APP:
		if (ev->what == S8_AE_OPEN) {
			type_end();
			poly_end(0);
			if (!let_go())
				load(ev->text);
			return 1;
		}
		if (ev->what == S8_AE_QUIT) {
			do_quit();
			return 1;
		}
		break;
	case S8_EV_LOOK:
		s8_invalidate_all(win);
		return 1;
	}
	return 0;
}

/* The tables that are worked out and not written down. */
static void make_tables(void)
{
	int i, j, k;

	for (i = 0; i < 256; i++)
		for (j = 0; j < 8; j++)
			spread[i][j] = i & (0x80 >> j) ? S8_BLACK : S8_WHITE;
	for (k = 0; k < BRUSH_COUNT; k++) {
		int d = brushes[k].size;

		for (j = 0; j < d; j++) {
			for (i = 0; i < d; i++) {
				int dx = 2 * i + 1 - d, dy = 2 * j + 1 - d;
				int on = 1;

				if (k == 1 || k == 2)	/* round */
					on = dx * dx + dy * dy <= d * d;
				else if (k == 4)	/* a slanting stroke */
					on = i + j >= d - 2 && i + j <= d;
				if (on)
					brushes[k].rows[j] |= 0x8000 >> i;
			}
		}
		goodies_items[3 + k].text = brushes[k].name;
	}
}

int main(int argc, char **argv)
{
	int small;

	if (s8_init("Paint", "paint", 0)) {
		fprintf(stderr, "Paint: the window server is not running\n");
		return 1;
	}
	fonts[0] = s8_font_small();
	fonts[1] = s8_font_system();
	fonts[2] = s8_font_mono();
	make_tables();
	if (bm_init(&doc, PAGE_W, PAGE_H) || bm_init(&undo, PAGE_W, PAGE_H) ||
	    bm_init(&spare, PAGE_W, PAGE_H)) {
		fprintf(stderr, "Paint: no memory for a picture\n");
		return 1;
	}
	small = s8_screen_w() < 600;
	win = s8_window_new(S8_WIN_DOCUMENT,
			    S8_WF_CLOSE | S8_WF_ZOOM | S8_WF_COLLAPSE |
			    S8_WF_GROW, small ? 12 : 40,
			    S8_MENUBAR_H + S8_TITLE_H + (small ? 6 : 20),
			    small ? 480 : 560, small ? 290 : 400, title);
	if (!win)
		return 1;
	win->draw = draw;
	win->event = window_event;
	vbar = s8_scrollbar(win, s8_rect(0, 0, 16, 16), 1, scrolled);
	hbar = s8_scrollbar(win, s8_rect(0, 0, 16, 16), 0, scrolled);
	s8_window_limits(win, MIN_W, MIN_H, PAL_W + PAGE_W + BAR,
			 STRIP_H + PAGE_H + BAR);
	place_bars();
	s8_on_event(app_event);
	update_menus();
	if (argc > 1)
		load(argv[1]);
	s8_window_show(win, 1);
	s8_run();
	return 0;
}
