/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Windows: which is in front of which, the frames around them, and what
 * the mouse does to them.
 *
 * Each program draws the inside of its windows into memory it shares with
 * us. We keep, for every window, the region of it that nothing covers, and
 * when part of the screen has to be redrawn (it is "damaged") each window
 * paints only where that region and the damage meet. So moving a window
 * needs nothing from the programs: what comes into view is copied from
 * pictures we already have.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/stat.h>

#include "server.h"
#define SPLASH_LAYOUT_ONLY
#include "splash.h"

#define BOX		11	/* close, zoom and roll-up boxes */
#define ALERT_BORDER	5
#define DOUBLE_CLICK_MS	500
#define MIN_W		96
#define MIN_H		48

S8Theme theme;
Window *front, *back;
Window *active;
Client *active_client;

static S8Region damage;
static S8Region desk_vis;	/* where no window is */
static int splash;
static int splash_pct;
static char splash_msg[64];
static int shut_mode;

/* What the mouse is in the middle of. */
enum {
	T_NONE,
	T_CLIENT,	/* held down inside a window: the program's business */
	T_MOVE,		/* dragging a window by its title bar */
	T_SIZE,		/* dragging a size box */
	T_BOX,		/* holding one of the title bar's boxes */
	T_MENU,		/* in the menus */
	T_DRAG,		/* a program's outlines follow the pointer */
};
static int track;
static Window *track_win;
static int track_part;
static int track_dx, track_dy;	/* pointer to the thing's corner */
static int live_move = 1;	/* the window being moved moves whole, not as
				 * an outline */

/*
 * How long this machine takes to paint and show 65536 pixels, in ms, by the
 * last few times it had that much to do: 0 on one too fast to tell. An
 * SE/30 and a Quadra are a long way apart, and what is pleasant on one is
 * painful on the other, so a few things ask.
 */
#define SPEED_SAMPLE	16384	/* pixels worth timing */
#define KEEP_UP_MS	60	/* a step of a move is to take no longer */
static unsigned ms_per_64k;

static struct {
	Client *client;
	S8Drag msg;
} drag;

/* A pointer position still to be told to a program: only the latest. */
static struct {
	Window *win;
	int drag;
} motion;

static struct {
	Window *win;
	uint32_t when;
	int x, y, count;
} click;

static struct {
	S8Rect from, to;
	int steps;
	uint32_t start, next;
} zoom;
#define ZOOM_STEPS	7
#define ZOOM_STEP_MS	22

static const S8Cursor *const cursors[S8_CURSOR_COUNT] = {
	&s8_cursor_arrow, &s8_cursor_ibeam, &s8_cursor_watch,
	&s8_cursor_cross, &s8_cursor_hand,
};

/* ---- shapes ---- */

static int has_title(const Window *w)
{
	return w->kind == S8_WIN_DOCUMENT || w->kind == S8_WIN_DIALOG;
}

static int has_frame(const Window *w)
{
	return w->kind != S8_WIN_DESKTOP && w->kind != S8_WIN_BARE;
}

/* Can be the front window, with its title bar lit. */
static int can_activate(const Window *w)
{
	return has_frame(w) && w->visible;
}

static S8Rect frame_rect(const Window *w)
{
	S8Rect c = w->content;

	switch (w->kind) {
	case S8_WIN_DOCUMENT:
	case S8_WIN_DIALOG:
		/* A line, the title bar, a line, the inside, a line. */
		return s8_rect(c.x - 1, c.y - S8_TITLE_H - 2, c.w + 2,
			       S8_TITLE_H + 2 +
			       (w->collapsed ? 0 : c.h + 1));
	case S8_WIN_ALERT:
		return s8_rect_inset(c, -ALERT_BORDER, -ALERT_BORDER);
	case S8_WIN_PLAIN:
		return s8_rect_inset(c, -1, -1);
	}
	return c;
}

static S8Rect title_rect(const Window *w)
{
	S8Rect f = frame_rect(w);

	return s8_rect(f.x + 1, f.y + 1, f.w - 2, S8_TITLE_H);
}

static S8Rect box_rect(const Window *w, int part)
{
	S8Rect t = title_rect(w);
	int y = t.y + (S8_TITLE_H - BOX) / 2;
	int right = t.x + t.w - 7 - BOX;

	switch (part) {
	case PART_CLOSE:
		if (w->flags & S8_WF_CLOSE)
			return s8_rect(t.x + 7, y, BOX, BOX);
		break;
	case PART_COLLAPSE:
		if (w->flags & S8_WF_COLLAPSE)
			return s8_rect(right, y, BOX, BOX);
		break;
	case PART_ZOOM:
		if (w->flags & S8_WF_ZOOM)
			return s8_rect((w->flags & S8_WF_COLLAPSE) ?
				       right - BOX - 5 : right, y, BOX, BOX);
		break;
	case PART_GROW:
		if ((w->flags & S8_WF_GROW) && !w->collapsed)
			return s8_rect(w->content.x + w->content.w - S8_GROW,
				       w->content.y + w->content.h - S8_GROW,
				       S8_GROW, S8_GROW);
		break;
	}
	return s8_rect(0, 0, 0, 0);
}

/* Everything the window covers: its frame, and the shadow along its right
 * and bottom edges, which starts two pixels in. */
static void shape_of(const Window *w, S8Region *shape)
{
	S8Rect f = frame_rect(w);

	s8_region_set(shape, f);
	if (has_frame(w)) {
		s8_region_add(shape, s8_rect(f.x + f.w, f.y + 2, 1, f.h - 1));
		s8_region_add(shape, s8_rect(f.x + 2, f.y + f.h, f.w - 1, 1));
	}
}

static int part_at(const Window *w, int x, int y)
{
	int part;

	if (!w->collapsed && s8_rect_has(w->content, x, y)) {
		if (s8_rect_has(box_rect(w, PART_GROW), x, y))
			return PART_GROW;
		return PART_CONTENT;
	}
	if (has_title(w) && s8_rect_has(title_rect(w), x, y)) {
		for (part = PART_CLOSE; part <= PART_COLLAPSE; part++)
			if (s8_rect_has(box_rect(w, part), x, y))
				return part;
		return PART_TITLE;
	}
	return PART_FRAME;
}

static Window *window_at(int x, int y)
{
	Window *w;

	for (w = front; w; w = w->below)
		if (w->visible && s8_region_has(&w->vis, x, y))
			return w;
	return 0;
}

/* ---- damage ---- */

void wm_damage(S8Rect r)
{
	s8_region_add(&damage, s8_rect_intersect(r, s8_surface_bounds(&screen)));
}

void wm_damage_all(void)
{
	wm_damage(s8_surface_bounds(&screen));
}

static void damage_shape(const Window *w)
{
	S8Rect f = frame_rect(w);

	/* The frame and its shadow, as one box. */
	wm_damage(s8_rect(f.x, f.y, f.w + 1, f.h + 1));
}

/* The parts that look different when a window comes to the front. */
static void damage_frame(const Window *w)
{
	S8Rect f = frame_rect(w);

	if (!has_title(w)) {
		damage_shape(w);
		return;
	}
	wm_damage(s8_rect(f.x, f.y, f.w + 1, S8_TITLE_H + 2));
	wm_damage(s8_rect(f.x, f.y, 1, f.h + 1));
	wm_damage(s8_rect(f.x + f.w - 1, f.y, 2, f.h + 1));
	wm_damage(s8_rect(f.x, f.y + f.h - 1, f.w + 1, 2));
	if (w->flags & S8_WF_GROW)
		wm_damage(s8_rect_inset(box_rect(w, PART_GROW), -1, -1));
}

void wm_restack(void)
{
	S8Rect all = s8_surface_bounds(&screen);
	S8Region covered, shape;
	Window *w;

	s8_region_init(&covered);
	s8_region_init(&shape);
	/* The menu bar is in front of everything. */
	s8_region_set(&covered, s8_rect(0, 0, screen.w, S8_MENUBAR_H));
	for (w = front; w; w = w->below) {
		s8_region_clear(&w->vis);
		if (!w->visible)
			continue;
		shape_of(w, &shape);
		s8_region_clip(&shape, all);
		s8_region_copy(&w->vis, &shape);
		s8_region_subtract_region(&w->vis, &covered);
		s8_region_add_region(&covered, &shape);
	}
	s8_region_set(&desk_vis, all);
	s8_region_subtract_region(&desk_vis, &covered);
	s8_region_free(&covered);
	s8_region_free(&shape);
}

/* ---- drawing frames ---- */

static void draw_box(const Window *w, int part)
{
	const S8Theme *t = &theme;
	S8Rect b = box_rect(w, part);
	S8Rect in = s8_rect_inset(b, 2, 2);
	int held = w->pressed == part;
	int ink;

	if (s8_rect_empty(b))
		return;
	if (t->mono) {
		/* A plain square, clear of the stripes. */
		s8_fill(&screen, s8_rect_inset(b, -1, 0), t->title);
		s8_frame(&screen, b, t->frame);
		in = s8_rect_inset(b, 1, 1);
		s8_fill(&screen, in, held ? t->frame : t->title);
		ink = held ? t->title : t->frame;
	} else {
		/* Set into the bar: a groove, an outline, a raised face. */
		s8_fill(&screen, s8_rect_inset(b, -1, 0), t->title);
		s8_bevel(&screen, b, t->title_dark, t->title_light);
		s8_frame(&screen, s8_rect_inset(b, 1, 1), t->frame);
		s8_fill(&screen, in, held ? t->dark : t->face);
		if (held)
			s8_bevel(&screen, in, t->frame, t->shadow);
		else
			s8_bevel(&screen, in, t->light, t->shadow);
		ink = t->frame;
	}
	if (part == PART_ZOOM) {
		/* A smaller box in its corner. */
		int size = in.w - 3;

		s8_hline(&screen, in.x, in.y + size, size + 1, ink);
		s8_vline(&screen, in.x + size, in.y, size, ink);
	} else if (part == PART_COLLAPSE) {
		/* A bar across it: what is left when it rolls up. */
		int mid = in.y + in.h / 2;

		s8_hline(&screen, in.x, mid - 1, in.w, ink);
		s8_hline(&screen, in.x, mid + 1, in.w, ink);
	}
}

static void draw_title(const Window *w)
{
	const S8Theme *t = &theme;
	const S8Font *font = s8_font_system();
	S8Rect r = title_rect(w);
	int lit = w == active;
	int left = r.x + 3, right = r.x + r.w - 3;
	int text_w = s8_text_width(font, w->title, 0);
	int room, text_x, baseline, part, i;

	s8_fill(&screen, r, lit ? t->title : t->idle);
	if (lit && !t->mono)
		s8_bevel(&screen, r, t->title_light, t->shadow);
	/* The boxes take their share of the bar from either end. */
	if (lit) {
		for (part = PART_CLOSE; part <= PART_COLLAPSE; part++) {
			S8Rect b = box_rect(w, part);

			if (s8_rect_empty(b))
				continue;
			if (part == PART_CLOSE)
				left = b.x + b.w + 3;
			else if (b.x - 3 < right)
				right = b.x - 3;
		}
	}
	room = right - left - 16;
	if (text_w > room)
		text_w = room > 0 ? room : 0;
	text_x = r.x + (r.w - text_w) / 2;
	if (text_x < left + 8)
		text_x = left + 8;
	baseline = r.y + (S8_TITLE_H - (font->ascent - 1)) / 2 +
		   font->ascent - 2;
	if (lit) {
		/* Six ridges, from the boxes to the name. */
		for (i = 0; i < 6; i++) {
			int y = r.y + 4 + 2 * i;
			int gap0 = text_w ? text_x - 6 : right;
			int gap1 = text_x + text_w + 6;

			if (gap0 > left) {
				s8_hline(&screen, left, y - 1, gap0 - left,
					 t->title_light);
				s8_hline(&screen, left, y, gap0 - left,
					 t->title_dark);
			}
			if (text_w && right > gap1) {
				s8_hline(&screen, gap1, y - 1, right - gap1,
					 t->title_light);
				s8_hline(&screen, gap1, y, right - gap1,
					 t->title_dark);
			}
		}
		for (part = PART_CLOSE; part <= PART_COLLAPSE; part++)
			draw_box(w, part);
	}
	if (text_w > 0)
		s8_text_fit(&screen, text_x, baseline, text_w, font, w->title,
			    lit ? t->title_text : t->idle_text, 0);
}

static void draw_frame(const Window *w)
{
	const S8Theme *t = &theme;
	S8Rect f = frame_rect(w);
	int lit = w == active;
	int line = lit ? t->frame : t->idle_frame;
	int cast = lit ? t->drop : t->idle_frame;

	s8_frame(&screen, f, line);
	s8_vline(&screen, f.x + f.w, f.y + 2, f.h - 1, cast);
	s8_hline(&screen, f.x + 2, f.y + f.h, f.w - 1, cast);
	if (has_title(w)) {
		draw_title(w);
		if (!w->collapsed)
			s8_hline(&screen, f.x, f.y + S8_TITLE_H + 1, f.w, line);
	} else if (w->kind == S8_WIN_ALERT) {
		S8Rect r = s8_rect_inset(f, 1, 1);

		/* A raised rim, wide enough to look like it means it. */
		s8_frame(&screen, r, t->face);
		s8_frame(&screen, s8_rect_inset(r, 1, 1), t->face);
		s8_frame(&screen, s8_rect_inset(r, 2, 2), t->face);
		s8_frame(&screen, s8_rect_inset(r, 3, 3), t->face);
		if (!t->mono) {
			s8_bevel(&screen, r, t->light, t->shadow);
			s8_bevel(&screen, s8_rect_inset(r, 3, 3), t->shadow,
				 t->light);
		} else {
			s8_frame(&screen, s8_rect_inset(r, 1, 1), t->frame);
			s8_frame(&screen, s8_rect_inset(r, 2, 2), t->frame);
		}
	}
}

static void draw_grow(const Window *w)
{
	S8Rect g = box_rect(w, PART_GROW);
	int line = w == active ? theme.frame : theme.idle_frame;

	if (s8_rect_empty(g))
		return;
	s8_draw_grow(&screen, &theme, g, w == active ? 0 : S8_INACTIVE);
	s8_hline(&screen, g.x - 1, g.y - 1, g.w + 1, line);
	s8_vline(&screen, g.x - 1, g.y - 1, g.h + 1, line);
}

/* Paints the part of w inside r, which is all visible. */
static void paint_window(const Window *w, S8Rect r)
{
	S8Rect old = s8_clip(&screen, r);
	S8Rect c = w->content;

	if (!w->collapsed && !s8_rect_empty(s8_rect_intersect(r, c))) {
		if (w->buf.pixels)
			s8_blit(&screen, c.x, c.y, &w->buf,
				s8_rect(0, 0, c.w, c.h));
		/* While a window grows, its picture is still the old size. */
		if (!w->buf.pixels || w->buf.w < c.w)
			s8_fill(&screen,
				s8_rect(c.x + w->buf.w, c.y, c.w - w->buf.w,
					c.h), theme.window);
		if (w->buf.pixels && w->buf.h < c.h)
			s8_fill(&screen,
				s8_rect(c.x, c.y + w->buf.h, c.w,
					c.h - w->buf.h), theme.window);
		if (w->flags & S8_WF_GROW)
			draw_grow(w);
	}
	if (has_frame(w) && (w->collapsed || !s8_rect_contains(c, r)))
		draw_frame(w);
	s8_clip(&screen, old);
}

static void paint_splash(void)
{
	const S8Font *font = s8_font_system();
	const S8Font *small = s8_font_small();
	int mono = screen_depth < 8 || theme.mono;
	int bx = (screen.w - SPLASH_BOX_W) / 2;
	int by = (screen.h - SPLASH_BOX_H) / 2;
	int ix = bx + SPLASH_INSET;
	int iy = by + SPLASH_INSET;
	int iw = SPLASH_INNER_W;
	int ih = SPLASH_INNER_H;
	int px = ix + (iw - SPLASH_BAR_W) / 2;
	int py = iy + SPLASH_BAR_Y;
	int in_w = SPLASH_BAR_W - 2;
	int in_h = SPLASH_BAR_H - 2;
	int pct = splash_pct < 0 ? 0 : splash_pct > 100 ? 100 : splash_pct;
	int fill = in_w * pct / 100;
	int title_len = (int)strlen(SPLASH_TITLE_TEXT);
	int tw;

	/* Drop shadow. */
	s8_fill(&screen, s8_rect(bx + 2, by + SPLASH_BOX_H, SPLASH_BOX_W, 2),
		S8_BLACK);
	s8_fill(&screen, s8_rect(bx + SPLASH_BOX_W, by + 2, 2, SPLASH_BOX_H),
		S8_BLACK);

	if (mono) {
		s8_fill(&screen, s8_rect(bx, by, SPLASH_BOX_W, SPLASH_BOX_H),
			S8_WHITE);
		s8_frame(&screen, s8_rect(bx, by, SPLASH_BOX_W, SPLASH_BOX_H),
			 S8_BLACK);
		s8_frame(&screen, s8_rect(bx + 3, by + 3, SPLASH_BOX_W - 6,
					  SPLASH_BOX_H - 6), S8_BLACK);
		s8_frame(&screen, s8_rect(bx + 4, by + 4, SPLASH_BOX_W - 8,
					  SPLASH_BOX_H - 8), S8_BLACK);
	} else {
		int hi = s8_gray(0xEE), face = s8_gray(0xDD);
		int dark = s8_gray(0xAA), shad = s8_gray(0x88);

		s8_frame(&screen, s8_rect(bx, by, SPLASH_BOX_W, SPLASH_BOX_H),
			 S8_BLACK);
		s8_fill(&screen, s8_rect(bx + 1, by + 1, SPLASH_BOX_W - 2,
					 SPLASH_BOX_H - 2), face);
		s8_bevel(&screen, s8_rect(bx + 1, by + 1, SPLASH_BOX_W - 2,
					  SPLASH_BOX_H - 2), S8_WHITE, shad);
		s8_bevel(&screen, s8_rect(bx + 2, by + 2, SPLASH_BOX_W - 4,
					  SPLASH_BOX_H - 4), hi, dark);
		s8_frame(&screen, s8_rect(bx + 6, by + 6, SPLASH_BOX_W - 12,
					  SPLASH_BOX_H - 12), S8_BLACK);
		s8_fill(&screen, s8_rect(ix, iy, iw, ih), S8_WHITE);
	}

	if (mono)
		s8_icon_mono(&screen, ix + (iw - s8_icon_finder.w) / 2,
			     iy + SPLASH_ICON_Y, &s8_icon_finder, 0);
	else
		s8_icon(&screen, ix + (iw - s8_icon_finder.w) / 2,
			iy + SPLASH_ICON_Y, &s8_icon_finder);
	tw = s8_text_scaled_width(font, SPLASH_TITLE_TEXT, title_len, 0, 2);
	s8_text_scaled(&screen, ix + (iw - tw) / 2,
		       iy + SPLASH_TITLE_Y + font->ascent * 2 - 1, font,
		       SPLASH_TITLE_TEXT, title_len, S8_BLACK, 0, 2);
	s8_text_center(&screen, ix, iy + SPLASH_SUB_Y + font->ascent - 1, iw,
		       font, SPLASH_SUB_TEXT,
		       mono ? S8_BLACK : s8_rgb(0x66, 0x66, 0x99), 0);

	if (mono) {
		s8_frame(&screen, s8_rect(px, py, SPLASH_BAR_W, SPLASH_BAR_H),
			 S8_BLACK);
		s8_fill(&screen, s8_rect(px + 1, py + 1, in_w, in_h),
			s8_gray(0xAA));
		if (fill > 0)
			s8_fill(&screen, s8_rect(px + 1, py + 1, fill, in_h),
				S8_BLACK);
	} else {
		int mid = s8_gray(0xCC), shad = s8_gray(0x88);
		int lavl = s8_rgb(0xCC, 0xCC, 0xFF);
		int lavm = s8_rgb(0x99, 0x99, 0xFF);
		int lavd = s8_rgb(0x66, 0x66, 0xCC);

		s8_bevel(&screen, s8_rect(px - 1, py - 1, SPLASH_BAR_W + 2,
					  SPLASH_BAR_H + 2), shad, S8_WHITE);
		s8_frame(&screen, s8_rect(px, py, SPLASH_BAR_W, SPLASH_BAR_H),
			 S8_BLACK);
		s8_fill(&screen, s8_rect(px + 1, py + 1, in_w, in_h), mid);
		s8_hline(&screen, px + 1, py + 1, in_w, shad);
		s8_vline(&screen, px + 1, py + 1, in_h, shad);
		if (fill > 0) {
			s8_fill(&screen, s8_rect(px + 1, py + 1, fill, in_h),
				lavm);
			s8_bevel(&screen, s8_rect(px + 1, py + 1, fill, in_h),
				 lavl, lavd);
			if (fill > 3)
				s8_hline(&screen, px + 2, py + 3, fill - 3,
					 lavl);
			if (fill < in_w)
				s8_vline(&screen, px + 1 + fill, py + 1, in_h,
					 S8_BLACK);
		}
	}

	if (splash_msg[0])
		s8_text_center(&screen, ix,
			       iy + SPLASH_MSG_Y + small->ascent - 1, iw,
			       small, splash_msg,
			       mono ? S8_BLACK : s8_gray(0x55), 0);
}

#define SHUT_BOX_W	368
#define SHUT_BOX_H	144
#define SHUT_INSET	7

static void paint_shutdown(void)
{
	const S8Font *font = s8_font_system();
	const S8Font *small = s8_font_small();
	int mono = screen_depth < 8 || theme.mono;
	int bx = (screen.w - SHUT_BOX_W) / 2;
	int by = (screen.h - SHUT_BOX_H) / 2;
	int ix = bx + SHUT_INSET;
	int iy = by + SHUT_INSET;
	int iw = SHUT_BOX_W - 2 * SHUT_INSET;
	int ih = SHUT_BOX_H - 2 * SHUT_INSET;
	const char *title = "It's now safe to turn off this Macintosh.";
	const char *sub = "All disks have been safely unmounted.";

	if (shut_mode == WM_SHUT_DOWN) {
		title = "Shutting down\xE2\x80\xA6";
		sub = "Please wait while disks are saved\xE2\x80\xA6";
	} else if (shut_mode == WM_SHUT_RESTART) {
		title = "Restarting\xE2\x80\xA6";
		sub = "Please wait while disks are saved\xE2\x80\xA6";
	}

	/* Drop shadow. */
	s8_fill(&screen, s8_rect(bx + 2, by + SHUT_BOX_H, SHUT_BOX_W, 2),
		S8_BLACK);
	s8_fill(&screen, s8_rect(bx + SHUT_BOX_W, by + 2, 2, SHUT_BOX_H),
		S8_BLACK);

	if (mono) {
		s8_fill(&screen, s8_rect(bx, by, SHUT_BOX_W, SHUT_BOX_H),
			S8_WHITE);
		s8_frame(&screen, s8_rect(bx, by, SHUT_BOX_W, SHUT_BOX_H),
			 S8_BLACK);
		s8_frame(&screen, s8_rect(bx + 3, by + 3, SHUT_BOX_W - 6,
					  SHUT_BOX_H - 6), S8_BLACK);
		s8_frame(&screen, s8_rect(bx + 4, by + 4, SHUT_BOX_W - 8,
					  SHUT_BOX_H - 8), S8_BLACK);
	} else {
		int hi = s8_gray(0xEE), face = s8_gray(0xDD);
		int dark = s8_gray(0xAA), shad = s8_gray(0x88);

		s8_frame(&screen, s8_rect(bx, by, SHUT_BOX_W, SHUT_BOX_H),
			 S8_BLACK);
		s8_fill(&screen, s8_rect(bx + 1, by + 1, SHUT_BOX_W - 2,
					 SHUT_BOX_H - 2), face);
		s8_bevel(&screen, s8_rect(bx + 1, by + 1, SHUT_BOX_W - 2,
					  SHUT_BOX_H - 2), S8_WHITE, shad);
		s8_bevel(&screen, s8_rect(bx + 2, by + 2, SHUT_BOX_W - 4,
					  SHUT_BOX_H - 4), hi, dark);
		s8_frame(&screen, s8_rect(bx + 6, by + 6, SHUT_BOX_W - 12,
					  SHUT_BOX_H - 12), S8_BLACK);
		s8_fill(&screen, s8_rect(ix, iy, iw, ih), S8_WHITE);
	}

	if (mono)
		s8_icon_mono(&screen, ix + (iw - s8_icon_finder.w) / 2,
			     iy + 20, &s8_icon_finder, 0);
	else
		s8_icon(&screen, ix + (iw - s8_icon_finder.w) / 2,
			iy + 20, &s8_icon_finder);

	s8_text_center(&screen, ix, iy + 68 + font->ascent - 1, iw,
		       font, title, S8_BLACK, 0);
	s8_text_center(&screen, ix, iy + 96 + small->ascent - 1, iw,
		       small, sub, mono ? S8_BLACK : s8_gray(0x55), 0);
}

/* The corners of the screen, rounded off as a Mac's are. */
static void paint_corners(void)
{
	static const uint8_t cut[5] = { 5, 3, 2, 1, 1 };
	int i;

	for (i = 0; i < 5; i++) {
		int y = screen.h - 1 - i;

		s8_hline(&screen, 0, i, cut[i], S8_BLACK);
		s8_hline(&screen, screen.w - cut[i], i, cut[i], S8_BLACK);
		s8_hline(&screen, 0, y, cut[i], S8_BLACK);
		s8_hline(&screen, screen.w - cut[i], y, cut[i], S8_BLACK);
	}
}

void wm_paint(void)
{
	Window *w;
	int i, j;

	for (i = 0; i < damage.count; i++) {
		S8Rect d = damage.rects[i];
		S8Rect old;

		if (splash || shut_mode) {
			old = s8_clip(&screen, d);
			s8_fill_pattern(&screen, d, &s8_pattern_desk_gray);
			if (shut_mode)
				paint_shutdown();
			else
				paint_splash();
			paint_corners();
			s8_clip(&screen, old);
			screen_dirty(d);
			continue;
		}
		for (w = front; w; w = w->below) {
			if (!w->visible)
				continue;
			for (j = 0; j < w->vis.count; j++) {
				S8Rect r = s8_rect_intersect(d, w->vis.rects[j]);

				if (!s8_rect_empty(r))
					paint_window(w, r);
			}
		}
		for (j = 0; j < desk_vis.count; j++) {
			S8Rect r = s8_rect_intersect(d, desk_vis.rects[j]);

			if (s8_rect_empty(r))
				continue;
			old = s8_clip(&screen, r);
			s8_draw_desk(&screen, &theme, r);
			s8_clip(&screen, old);
		}
		old = s8_clip(&screen, d);
		menu_draw(d);
		/* Only where it reaches a corner: a game's window, changed
		 * thirty times a second in small pieces, is far from them. */
		if (d.x < 5 || d.y < 5 || d.x + d.w > screen.w - 5 ||
		    d.y + d.h > screen.h - 5)
			paint_corners();
		s8_clip(&screen, old);
		screen_dirty(d);
	}
	s8_region_clear(&damage);
}

void wm_splash(int on)
{
	on = on != 0;
	if (splash == on)
		return;
	splash = on;
	screen_cursor_hide(on);
	if (on) {
		splash_pct = 90;
		snprintf(splash_msg, sizeof(splash_msg),
			 "Starting Finder\xE2\x80\xA6");
	}
	wm_damage_all();
}

void wm_splash_progress(int pct, const char *msg)
{
	int bx, by;

	if (!splash)
		return;
	splash_pct = pct;
	if (msg)
		snprintf(splash_msg, sizeof(splash_msg), "%s", msg);
	bx = (screen.w - SPLASH_BOX_W) / 2;
	by = (screen.h - SPLASH_BOX_H) / 2;
	wm_damage(s8_rect(bx + SPLASH_INSET,
			  by + SPLASH_INSET + SPLASH_BAR_Y - 1,
			  SPLASH_INNER_W,
			  SPLASH_MSG_Y + SPLASH_MSG_H - SPLASH_BAR_Y + 2));
}

void wm_shutdown_screen(int kind)
{
	shut_mode = kind;
	splash = 0;
	screen_outlines(0, 0);
	screen_cursor_hide(kind != 0);
	wm_damage_all();
}

/* Paints what is damaged and puts it on the screen; and when that is a
 * good deal, takes note of how long this machine was about it. */
void wm_refresh(void)
{
	unsigned long pixels = 0;
	uint32_t before = 0;
	int i;

	for (i = 0; i < damage.count; i++)
		pixels += (unsigned long)damage.rects[i].w * damage.rects[i].h;
	if (pixels >= SPEED_SAMPLE)
		before = now_ms();
	wm_paint();
	screen_flush();
	if (pixels >= SPEED_SAMPLE) {
		unsigned took = now_ms() - before;
		unsigned rate = took > 30000 ? 30000 : took;

		rate = (rate << 16) / pixels;
		/* Half the old figure and half the new: one odd reading
		 * does not settle it. */
		ms_per_64k = ms_per_64k ? (ms_per_64k + rate + 1) / 2 : rate;
	}
}

/* Whether this machine can paint and show that many pixels, over and over,
 * and keep up with a hand on the mouse. */
static int keeps_up(unsigned long pixels)
{
	return ms_per_64k * (pixels >> 6) / 1024 <= KEEP_UP_MS;
}

unsigned wm_speed(void)
{
	return ms_per_64k;
}

void wm_look(int look, int accent, int pattern)
{
	s8_theme_make(&theme, look, accent, pattern, screen_depth == 1);
	screen_mono(theme.mono);
	wm_damage_all();
	look_changed();
}

/* ---- the order of windows ---- */

static int layer_of(const Window *w)
{
	if (w->kind == S8_WIN_DESKTOP)
		return 0;
	return (w->flags & S8_WF_FLOAT) ? 2 : 1;
}

static void unlink_window(Window *w)
{
	if (w->above)
		w->above->below = w->below;
	else if (front == w)
		front = w->below;
	if (w->below)
		w->below->above = w->above;
	else if (back == w)
		back = w->above;
	w->above = w->below = 0;
}

/* Puts w in front of everything in its layer and the layers under it. */
static void link_front(Window *w)
{
	Window *under = front;

	while (under && layer_of(under) > layer_of(w))
		under = under->below;
	w->below = under;
	w->above = under ? under->above : back;
	if (w->above)
		w->above->below = w;
	else
		front = w;
	if (under)
		under->above = w;
	else
		back = w;
}

static void send_window_event(Window *w, int what)
{
	S8WindowEvent m = { { S8_S_WINDOW, sizeof(m) } };

	m.id = w->id;
	m.what = what;
	m.x = w->content.x;
	m.y = w->content.y;
	m.w = w->content.w;
	m.h = w->content.h;
	client_send(w->client, &m);
}

void wm_set_active_client(Client *c)
{
	S8AppEvent m = { { S8_S_APP, sizeof(m) } };

	if (c == active_client)
		return;
	menu_close();
	if (active_client) {
		m.what = S8_AE_BACK;
		client_send(active_client, &m);
	}
	active_client = c;
	if (c) {
		m.what = S8_AE_FRONT;
		client_send(c, &m);
	}
	menu_layout();
}

static void set_active(Window *w)
{
	Window *old = active;

	if (old != w) {
		active = w;
		if (old) {
			damage_frame(old);
			send_window_event(old, S8_WE_IDLE);
		}
		if (w) {
			damage_frame(w);
			send_window_event(w, S8_WE_ACTIVE);
		}
	}
	if (w)
		wm_set_active_client(w->client);
}

static void raise_window(Window *w)
{
	if (w->kind == S8_WIN_DESKTOP)
		return;
	if (w == front || (w->above && layer_of(w->above) > layer_of(w)))
		return;			/* already as far up as it goes */
	unlink_window(w);
	link_front(w);
	wm_restack();
	damage_shape(w);
}

/* The window that should be in front once the one that was is gone:
 * another of the same program's if it has one. */
static Window *next_active(Client *prefer)
{
	Window *w;

	for (w = front; w; w = w->below)
		if (can_activate(w) && (!prefer || w->client == prefer))
			return w;
	return 0;
}

/* The window of c that must be answered before its others, if any. */
static Window *modal_of(Client *c)
{
	Window *w;

	for (w = front; w; w = w->below)
		if (w->client == c && w->visible &&
		    (w->flags & S8_WF_MODAL || w->kind == S8_WIN_ALERT))
			return w;
	return 0;
}

/* Where keys go: the front window, or else the desktop of the program in
 * front (so that the Finder hears them when its windows are all closed). */
static Window *key_window(void)
{
	Window *w;

	if (active)
		return active;
	for (w = back; w; w = w->above)
		if (w->kind == S8_WIN_DESKTOP && w->visible &&
		    (!active_client || w->client == active_client))
			return w;
	return 0;
}

/* ---- windows coming and going ---- */

void wm_init(void)
{
	s8_region_init(&damage);
	s8_region_init(&desk_vis);
	wm_restack();
	wm_damage_all();
	screen_cursor(&s8_cursor_arrow);
}

Window *wm_find(Client *c, uint32_t id)
{
	Window *w;

	for (w = front; w; w = w->below)
		if (w->client == c && w->id == id)
			return w;
	return 0;
}

/* Makes the picture in file the one w shows. Takes the file over. */
static int attach(Window *w, int fd, int width, int height)
{
	struct stat st;
	size_t len = (size_t)width * height;
	void *map;

	if (fd < 0)
		return -1;
	if (width < 1 || height < 1 || width > 4096 || height > 4096 ||
	    fstat(fd, &st) || (size_t)st.st_size < len) {
		close(fd);
		return -1;
	}
	map = mmap(0, len, PROT_READ, MAP_SHARED, fd, 0);
	close(fd);
	if (map == MAP_FAILED)
		return -1;
	if (w->map)
		munmap(w->map, w->map_len);
	w->map = map;
	w->map_len = len;
	s8_surface_init(&w->buf, map, width, height, width);
	return 0;
}

static void clamp_position(Window *w)
{
	S8Rect f = frame_rect(w);
	int dx = 0, dy = 0;

	if (!has_frame(w))
		return;
	/* The title bar stays below the menu bar, and enough of it on the
	 * screen to get hold of. */
	if (f.y < S8_MENUBAR_H)
		dy = S8_MENUBAR_H - f.y;
	else if (f.y > screen.h - 12)
		dy = screen.h - 12 - f.y;
	if (f.x + f.w < 40)
		dx = 40 - (f.x + f.w);
	else if (f.x > screen.w - 40)
		dx = screen.w - 40 - f.x;
	w->content.x += dx;
	w->content.y += dy;
}

Window *wm_window_new(Client *c, const S8WindowNew *m, int fd)
{
	static int cascade;
	Window *w = calloc(1, sizeof(*w));
	int top = S8_MENUBAR_H + S8_TITLE_H + 2;

	if (!w) {
		if (fd >= 0)
			close(fd);
		return 0;
	}
	w->client = c;
	w->id = m->id;
	w->kind = m->kind <= S8_WIN_BARE ? m->kind : S8_WIN_DOCUMENT;
	w->flags = m->flags;
	w->min_w = m->min_w;
	w->min_h = m->min_h;
	w->max_w = m->max_w;
	w->max_h = m->max_h;
	memcpy(w->title, m->title, sizeof(w->title));
	w->title[sizeof(w->title) - 1] = 0;
	s8_region_init(&w->vis);
	w->content = s8_rect(m->x, m->y, m->w, m->h);
	if (attach(w, fd, m->w, m->h)) {
		LOG("%s: window %u: no usable picture", c->name,
		    (unsigned)m->id);
		free(w);
		return 0;
	}
	if (w->kind == S8_WIN_DESKTOP) {
		w->content.x = w->content.y = 0;
	} else if (m->flags & S8_WF_CENTER) {
		/* A third of the way down, where the eye falls. */
		w->content.x = (screen.w - m->w) / 2;
		w->content.y = top + (screen.h - top - m->h) / 3;
	} else if (m->x == S8_POS_AUTO || m->y == S8_POS_AUTO) {
		w->content.x = 10 + 18 * (cascade % 8);
		w->content.y = top + 6 + 18 * (cascade % 8);
		cascade++;
	}
	clamp_position(w);
	w->visible = !(m->flags & S8_WF_HIDDEN);
	link_front(w);
	wm_restack();
	if (w->visible) {
		damage_shape(w);
		if (can_activate(w))
			set_active(w);
	}
	if (w->kind == S8_WIN_DESKTOP) {
		static int said;

		wm_splash(0);
		if (!said) {
			/* For whoever wonders how long starting up takes. */
			uint32_t ms = now_ms();

			LOG("the desktop is up, %u.%u s after the kernel "
			    "started", (unsigned)(ms / 1000),
			    (unsigned)(ms % 1000 / 100));
			said = 1;
		}
	}
	return w;
}

/* Forgets w wherever the mouse may still be holding on to it. */
static void forget(Window *w)
{
	if (track_win == w) {
		track = T_NONE;
		track_win = 0;
		screen_outlines(0, 0);
	}
	if (motion.win == w)
		motion.win = 0;
	if (click.win == w)
		click.win = 0;
}

void wm_window_free(Window *w)
{
	Client *c = w->client;
	int was_active = w == active;

	forget(w);
	if (w->visible)
		damage_shape(w);
	unlink_window(w);
	if (was_active)
		active = 0;
	wm_restack();
	if (was_active)
		set_active(next_active(c));
	if (w->map)
		munmap(w->map, w->map_len);
	s8_region_free(&w->vis);
	free(w);
}

void wm_window_show(Window *w, int show)
{
	show = show != 0;
	if (w->visible == show)
		return;
	if (!show) {
		forget(w);
		damage_shape(w);
	}
	w->visible = show;
	wm_restack();
	if (show) {
		damage_shape(w);
		if (can_activate(w)) {
			raise_window(w);
			set_active(w);
		}
	} else if (w == active) {
		active = 0;
		set_active(next_active(w->client));
	}
}

void wm_window_front(Window *w)
{
	if (!w->visible)
		return;
	raise_window(w);
	if (can_activate(w))
		set_active(w);
}

void wm_window_title(Window *w, const char *title)
{
	snprintf(w->title, sizeof(w->title), "%s", title);
	if (w->visible && has_title(w)) {
		S8Rect t = title_rect(w);

		wm_damage(t);
	}
}

void wm_window_place(Window *w, const S8WindowPlace *m, int fd)
{
	int move = m->x != S8_POS_AUTO &&
		   (m->x != w->content.x || m->y != w->content.y);
	int resize = 0;

	/* Only a new picture changes the size: a window is as big as what
	 * there is to show in it. */
	if (m->has_file) {
		if (attach(w, fd, m->w, m->h))
			LOG("%s: window %u: no usable picture",
			    w->client->name, (unsigned)w->id);
		else
			resize = m->w != w->content.w || m->h != w->content.h;
	} else if (fd >= 0) {
		close(fd);
	}
	if (w->kind == S8_WIN_DESKTOP)
		move = resize = 0;
	if (w->visible)
		damage_shape(w);
	if (move) {
		w->content.x = m->x;
		w->content.y = m->y;
	}
	if (resize) {
		w->content.w = m->w;
		w->content.h = m->h;
	}
	clamp_position(w);
	wm_restack();
	if (w->visible)
		damage_shape(w);
}

void wm_window_damage(Window *w, S8Rect r)
{
	if (!w->visible || w->collapsed)
		return;
	r = s8_rect_intersect(r, s8_rect(0, 0, w->content.w, w->content.h));
	wm_damage(s8_rect_offset(r, w->content.x, w->content.y));
}

void wm_client_gone(Client *c)
{
	Window *w, *next;

	if (drag.client == c)
		drag.client = 0;
	for (w = front; w; w = next) {
		next = w->below;
		if (w->client == c)
			wm_window_free(w);
	}
	if (active_client == c) {
		Window *top = next_active(0);

		active_client = 0;
		menu_close();
		if (top)
			set_active(top);
		else
			wm_set_active_client(client_finder());
		menu_layout();
	}
}

void wm_client_front(Client *c)
{
	Window *list[64];
	Window *w;
	int n = 0, i;

	/* Its windows from the back, so that brought forward one by one
	 * they end up in the order they were in. */
	for (w = back; w && n < 64; w = w->above)
		if (w->client == c && w->visible && w->kind != S8_WIN_DESKTOP)
			list[n++] = w;
	for (i = 0; i < n; i++) {
		unlink_window(list[i]);
		link_front(list[i]);
	}
	wm_restack();
	wm_damage_all();
	w = next_active(c);
	if (w)
		set_active(w);
	else {
		set_active(0);
		wm_set_active_client(c);
	}
}

/* ---- zooming, rolling up, growing ---- */

static void zoom_toggle(Window *w)
{
	S8Rect to;
	int top = S8_MENUBAR_H + S8_TITLE_H + 3;

	if (w->zoomed) {
		to = w->unzoomed;
	} else {
		/* As big as its program says is any use, or as fits. */
		int room_w = screen.w - 8, room_h = screen.h - top - 6;

		w->unzoomed = w->content;
		to = w->content;
		to.w = w->max_w && w->max_w < room_w ? w->max_w : room_w;
		to.h = w->max_h && w->max_h < room_h ? w->max_h : room_h;
		if (to.x + to.w > screen.w - 4)
			to.x = screen.w - 4 - to.w;
		if (to.x < 3)
			to.x = 3;
		if (to.y + to.h > screen.h - 3)
			to.y = screen.h - 3 - to.h;
		if (to.y < top)
			to.y = top;
	}
	w->zoomed = !w->zoomed;
	if (s8_rect_equal(to, w->content))
		return;
	damage_shape(w);
	w->content = to;
	wm_restack();
	damage_shape(w);
	send_window_event(w, S8_WE_SIZED);
}

static void collapse_toggle(Window *w)
{
	damage_shape(w);
	w->collapsed = !w->collapsed;
	wm_restack();
	damage_shape(w);
}

static void move_window(Window *w, int x, int y)
{
	if (x == w->content.x && y == w->content.y)
		return;
	damage_shape(w);
	w->content.x = x;
	w->content.y = y;
	clamp_position(w);
	wm_restack();
	damage_shape(w);
}

/* The inside a size box dragged to the pointer would give. */
static S8Rect sized_content(const Window *w)
{
	S8Rect c = w->content;
	int min_w = w->min_w > MIN_W ? w->min_w : MIN_W;
	int min_h = w->min_h > MIN_H ? w->min_h : MIN_H;

	c.w = mouse_x + track_dx - c.x;
	c.h = mouse_y + track_dy - c.y;
	if (w->max_w && c.w > w->max_w)
		c.w = w->max_w;
	if (w->max_h && c.h > w->max_h)
		c.h = w->max_h;
	if (c.w < min_w)
		c.w = min_w;
	if (c.h < min_h)
		c.h = min_h;
	return c;
}

/* The outline of a frame around inside c, as w's would be. */
static void outline_for(const Window *w, S8Rect c)
{
	Window probe = *w;
	S8Rect lines[2];

	probe.content = c;
	lines[0] = frame_rect(&probe);
	lines[1] = s8_rect(lines[0].x, lines[0].y, lines[0].w,
			   has_title(w) ? S8_TITLE_H + 2 : 0);
	screen_outlines(lines, 2);
}

/* ---- the mouse ---- */

static void update_cursor(void)
{
	const S8Cursor *shape = &s8_cursor_arrow;
	Window *w = track == T_CLIENT ? track_win : 0;

	if (track == T_NONE && !menu_is_open() && mouse_y >= S8_MENUBAR_H) {
		w = window_at(mouse_x, mouse_y);
		if (w && part_at(w, mouse_x, mouse_y) != PART_CONTENT)
			w = 0;
	}
	if (w && w->client->cursor < S8_CURSOR_COUNT)
		shape = cursors[w->client->cursor];
	screen_cursor(shape);
}

static void send_mouse(Window *w, int what, int clicks)
{
	S8Mouse m = { { S8_S_MOUSE, sizeof(m) } };

	m.id = w->id;
	m.what = what;
	m.mods = key_mods;
	m.x = mouse_x - w->content.x;
	m.y = mouse_y - w->content.y;
	m.gx = mouse_x;
	m.gy = mouse_y;
	m.clicks = clicks;
	m.down = mouse_down;
	m.when = now_ms();
	if (what == S8_MOVE)
		client_send_droppable(w->client, &m);
	else
		client_send(w->client, &m);
}

static void send_drag(int what)
{
	S8DragEvent m = { { S8_S_DRAG, sizeof(m) } };
	Window *w = window_at(mouse_x, mouse_y);

	if (!drag.client)
		return;
	if (w && w->client == drag.client && !w->collapsed &&
	    part_at(w, mouse_x, mouse_y) == PART_CONTENT) {
		m.id = w->id;
		m.x = mouse_x - w->content.x;
		m.y = mouse_y - w->content.y;
	}
	m.what = what;
	m.mods = key_mods;
	m.gx = mouse_x;
	m.gy = mouse_y;
	if (what == S8_DRAG_OVER)
		client_send_droppable(drag.client, &m);
	else
		client_send(drag.client, &m);
}

void wm_flush_motion(void)
{
	if (motion.drag) {
		send_drag(S8_DRAG_OVER);
	} else if (motion.win) {
		send_mouse(motion.win, S8_MOVE, 0);
	}
	motion.win = 0;
	motion.drag = 0;
}

static void drag_outlines(void)
{
	S8Rect rects[S8_DRAG_RECTS];
	int i;

	for (i = 0; i < drag.msg.count; i++)
		rects[i] = s8_rect(mouse_x + drag.msg.rects[i].dx,
				   mouse_y + drag.msg.rects[i].dy,
				   drag.msg.rects[i].w, drag.msg.rects[i].h);
	screen_outlines(rects, drag.msg.count);
}

void wm_drag_begin(Client *c, const S8Drag *m)
{
	if (track != T_CLIENT || !track_win || track_win->client != c)
		return;
	drag.client = c;
	drag.msg = *m;
	if (drag.msg.count > S8_DRAG_RECTS)
		drag.msg.count = S8_DRAG_RECTS;
	track = T_DRAG;
	drag_outlines();
}

static int count_click(Window *w)
{
	uint32_t now = now_ms();
	int dx = mouse_x - click.x, dy = mouse_y - click.y;

	if (click.win == w && now - click.when < DOUBLE_CLICK_MS &&
	    dx > -5 && dx < 5 && dy > -5 && dy < 5)
		click.count++;
	else
		click.count = 1;
	click.win = w;
	click.when = now;
	click.x = mouse_x;
	click.y = mouse_y;
	return click.count;
}

void wm_mouse_down(void)
{
	Window *w, *must;
	int part, was_front, clicks;

	if (menu_mouse_down(mouse_x, mouse_y)) {
		track = menu_is_open() ? T_MENU : T_NONE;
		update_cursor();
		return;
	}
	w = window_at(mouse_x, mouse_y);
	if (!w)
		return;
	part = part_at(w, mouse_x, mouse_y);
	must = modal_of(w->client);
	if (must && must != w) {
		/* Its program is waiting for an answer in another window. */
		wm_beep();
		raise_window(must);
		set_active(must);
		return;
	}
	clicks = count_click(w);
	if (!has_frame(w)) {
		/* The desktop, or a bare picture: straight to its program.
		 * Clicking the desktop lets go of the front window. */
		if (w->kind == S8_WIN_DESKTOP) {
			set_active(0);
			wm_set_active_client(w->client);
		}
		send_mouse(w, S8_DOWN, clicks);
		track = T_CLIENT;
		track_win = w;
		return;
	}
	was_front = w == active;
	if (part != PART_TITLE || !(key_mods & S8_MOD_CMD)) {
		raise_window(w);
		set_active(w);
	}
	track_win = w;
	track_part = part;
	switch (part) {
	case PART_TITLE:
		if (clicks == 2 && (w->flags & S8_WF_COLLAPSE)) {
			collapse_toggle(w);
			click.win = 0;
			break;
		}
		track = T_MOVE;
		track_dx = w->content.x - mouse_x;
		track_dy = w->content.y - mouse_y;
		/*
		 * Copland's windows moved whole. Each step of that shows the
		 * window twice over, where it was and where it is: on a
		 * machine that cannot do that as fast as the hand moves, an
		 * outline goes instead, as it always did on a Mac.
		 */
		{
			S8Rect f = frame_rect(w);

			live_move = keeps_up(2ul * f.w * f.h);
		}
		if (!live_move)
			outline_for(w, w->content);
		break;
	case PART_CLOSE:
	case PART_ZOOM:
	case PART_COLLAPSE:
		track = T_BOX;
		w->pressed = part;
		wm_damage(box_rect(w, part));
		break;
	case PART_GROW:
		track = T_SIZE;
		track_dx = w->content.x + w->content.w - mouse_x;
		track_dy = w->content.y + w->content.h - mouse_y;
		outline_for(w, w->content);
		break;
	case PART_CONTENT:
		if (!was_front && !(w->flags & S8_WF_CLICK_THROUGH))
			break;		/* that click only brought it forward */
		send_mouse(w, S8_DOWN, clicks);
		track = T_CLIENT;
		break;
	}
	update_cursor();
}

void wm_mouse_moved(void)
{
	Window *w = track_win;

	switch (track) {
	case T_MENU:
		menu_mouse_moved(mouse_x, mouse_y);
		break;
	case T_CLIENT:
		motion.win = w;
		break;
	case T_DRAG:
		drag_outlines();
		motion.drag = 1;
		break;
	case T_MOVE:
		if (live_move) {
			move_window(w, mouse_x + track_dx, mouse_y + track_dy);
		} else {
			/* Where the window would be let go, not where it
			 * could not go. */
			Window probe = *w;

			probe.content.x = mouse_x + track_dx;
			probe.content.y = mouse_y + track_dy;
			clamp_position(&probe);
			outline_for(w, probe.content);
		}
		break;
	case T_SIZE:
		outline_for(w, sized_content(w));
		break;
	case T_BOX: {
		int in = s8_rect_has(box_rect(w, track_part), mouse_x, mouse_y);

		if ((w->pressed == track_part) != in) {
			w->pressed = in ? track_part : 0;
			wm_damage(box_rect(w, track_part));
		}
		break;
	}
	case T_NONE:
		if (menu_is_open()) {
			menu_mouse_moved(mouse_x, mouse_y);
			break;
		}
		/* Not held: the window under the pointer hears where it is
		 * if it is the one in front, or the desktop. */
		w = window_at(mouse_x, mouse_y);
		if (w && (w == active || !has_frame(w)) &&
		    part_at(w, mouse_x, mouse_y) == PART_CONTENT)
			motion.win = w;
		update_cursor();
		break;
	}
}

void wm_mouse_up(void)
{
	Window *w = track_win;
	int was = track;

	track = T_NONE;
	track_win = 0;
	switch (was) {
	case T_MENU:
		menu_mouse_up(mouse_x, mouse_y);
		break;
	case T_CLIENT:
		motion.win = 0;
		send_mouse(w, S8_UP, click.count);
		break;
	case T_DRAG:
		motion.drag = 0;
		screen_outlines(0, 0);
		send_drag(S8_DRAG_DROP);
		send_mouse(w, S8_UP, click.count);
		drag.client = 0;
		break;
	case T_MOVE:
		if (!live_move) {
			screen_outlines(0, 0);
			move_window(w, mouse_x + track_dx, mouse_y + track_dy);
		}
		send_window_event(w, S8_WE_MOVED);
		break;
	case T_SIZE: {
		S8Rect c = sized_content(w);

		screen_outlines(0, 0);
		if (c.w == w->content.w && c.h == w->content.h)
			break;
		damage_shape(w);
		w->content = c;
		w->zoomed = 0;
		wm_restack();
		damage_shape(w);
		send_window_event(w, S8_WE_SIZED);
		break;
	}
	case T_BOX:
		if (w->pressed != track_part)
			break;
		w->pressed = 0;
		wm_damage(box_rect(w, track_part));
		if (track_part == PART_CLOSE)
			send_window_event(w, S8_WE_CLOSE);
		else if (track_part == PART_ZOOM)
			zoom_toggle(w);
		else
			collapse_toggle(w);
		break;
	}
	update_cursor();
}

/* ---- keys ---- */

void wm_key(int key, unsigned ch, int mods, int repeat)
{
	S8Key m = { { S8_S_KEY, sizeof(m) } };
	Window *w;

	if (menu_is_open()) {
		if (key == S8_KEY_ESCAPE)
			menu_close();
		return;
	}
	/* Control stands in for Command, which a PC keyboard under an
	 * emulator may not be able to send; except where a program wants
	 * Control for itself. */
	if ((mods & S8_MOD_CTRL) &&
	    !(active_client && (active_client->flags & S8_APP_RAW_CTRL)))
		mods |= S8_MOD_CMD;
	if ((mods & S8_MOD_CMD) && ch && !repeat && menu_shortcut(ch, mods))
		return;
	w = key_window();
	if (!w)
		return;
	m.id = w->id;
	m.what = S8_DOWN;
	m.mods = mods;
	m.key = key;
	m.repeat = repeat;
	m.ch = ch;
	client_send(w->client, &m);
}

/* ---- things that take a moment ---- */

void wm_beep(void)
{
	if (!sound_play(0))
		menu_flash_bar();
}

void wm_zoom(const S8Zoom *m)
{
	zoom.from = s8_rect(m->from_x, m->from_y, m->from_w, m->from_h);
	zoom.to = s8_rect(m->to_x, m->to_y, m->to_w, m->to_h);
	zoom.steps = ZOOM_STEPS;
	zoom.start = zoom.next = now_ms();
}

static S8Rect between(S8Rect a, S8Rect b, int step, int steps)
{
	return s8_rect(a.x + (b.x - a.x) * step / steps,
		       a.y + (b.y - a.y) * step / steps,
		       a.w + (b.w - a.w) * step / steps,
		       a.h + (b.h - a.h) * step / steps);
}

void wm_tick(uint32_t now)
{
	S8Rect lines[3];
	int i, n = 0, at;

	if (!zoom.steps || (int32_t)(now - zoom.next) < 0)
		return;
	/* How far along it should be by now. A machine too slow to draw
	 * every step leaves some out, and is no longer about it. */
	at = (now - zoom.start) / ZOOM_STEP_MS;
	if (at > zoom.steps + 2) {
		zoom.steps = 0;
		if (track != T_DRAG && track != T_SIZE && track != T_MOVE)
			screen_outlines(0, 0);
		return;
	}
	/* Three rectangles on the way from one to the other, moving on. */
	for (i = 0; i < 3; i++) {
		int step = at - i;

		if (step >= 0 && step <= zoom.steps)
			lines[n++] = between(zoom.from, zoom.to, step,
					     zoom.steps);
	}
	if (track != T_DRAG && track != T_SIZE && track != T_MOVE)
		screen_outlines(lines, n);
	zoom.next = zoom.start + (at + 1) * ZOOM_STEP_MS;
}

int wm_next_tick(uint32_t now)
{
	int wait;

	if (!zoom.steps)
		return -1;
	wait = (int32_t)(zoom.next - now);
	return wait > 0 ? wait : 0;
}

/* ---- for the tests ---- */

void wm_forget_click(void)
{
	click.win = 0;
}

/* A menu has opened under a held button: the mouse is its business now,
 * and the program that asked hears no more of this press. */
void wm_menu_took_mouse(void)
{
	if (mouse_down && menu_is_open()) {
		track = T_MENU;
		track_win = 0;
		motion.win = 0;
	}
	update_cursor();
}

void wm_cursor_changed(void)
{
	update_cursor();
}

int wm_list(char *out, int room)
{
	static const char *const kinds[] = {
		"document", "dialog", "alert", "plain", "desktop", "bare",
	};
	Window *w;
	int used = 0;

	for (w = front; w && used < room - 200; w = w->below)
		used += snprintf(out + used, room - used,
				 "window\tid=%u\tapp=%s\tkind=%s\tat=%d,%d\t"
				 "size=%dx%d\tshown=%d\tfront=%d\trolled=%d\t"
				 "title=%s\n",
				 (unsigned)w->id, w->client->name,
				 kinds[w->kind], w->content.x, w->content.y,
				 w->content.w, w->content.h, w->visible,
				 w == active, w->collapsed, w->title);
	return used;
}
