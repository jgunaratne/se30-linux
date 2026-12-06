/* SPDX-License-Identifier: GPL-2.0 */
/* The appearance: theme colors, and how each kind of control is drawn. */
#include <string.h>

#include "s8/theme.h"
#include "assets.h"

const S8Font *s8_font_system(void)
{
	return &s8_font_system12;
}

const S8Font *s8_font_small(void)
{
	return &s8_font_small9;
}

const S8Font *s8_font_mono(void)
{
	return &s8_font_mono9;
}

static const char *const look_names[S8_LOOK_COUNT] = {
	"Platinum", "Hi-Tech", "Gizmo", "Black & White",
};

/* The middle and the dark shade of each accent color; its light shade is
 * the theme's own light. */
static const struct {
	const char *name;
	uint8_t mid[3], dark[3];
} accents[S8_ACCENT_COUNT] = {
	{ "Lavender", { 0xCC, 0xCC, 0xFF }, { 0x66, 0x66, 0xCC } },
	{ "Gold",     { 0xFF, 0xCC, 0x66 }, { 0xCC, 0x99, 0x33 } },
	{ "Green",    { 0x99, 0xCC, 0x99 }, { 0x33, 0x99, 0x66 } },
	{ "Blue",     { 0x99, 0xCC, 0xFF }, { 0x33, 0x66, 0xCC } },
	{ "Rose",     { 0xFF, 0x99, 0xCC }, { 0xCC, 0x33, 0x66 } },
	{ "Teal",     { 0x66, 0xCC, 0xCC }, { 0x33, 0x99, 0x99 } },
	{ "Silver",   { 0xCC, 0xCC, 0xCC }, { 0x88, 0x88, 0x88 } },
};

const char *s8_look_name(int look)
{
	return look >= 0 && look < S8_LOOK_COUNT ? look_names[look] : "";
}

const char *s8_accent_name(int accent)
{
	return accent >= 0 && accent < S8_ACCENT_COUNT ? accents[accent].name
						       : "";
}

static const struct {
	const char *name;
	const S8Pattern *tile;
} desks[S8_PATTERN_COUNT] = {
	{ "Lilac", &s8_pattern_desk_lilac },
	{ "Slate", &s8_pattern_desk_slate },
	{ "Teal", &s8_pattern_desk_teal },
	{ "Gray", &s8_pattern_desk_gray },
	{ "Denim", &s8_pattern_desk_denim },
	{ "Brick", &s8_pattern_desk_brick },
};

const char *s8_pattern_name(int pattern)
{
	return pattern >= 0 && pattern < S8_PATTERN_COUNT ?
	       desks[pattern].name : "";
}

void s8_draw_desk(S8Surface *s, const S8Theme *t, S8Rect r)
{
	/* One bit per pixel has one desktop: the even gray. */
	if (t->mono || t->pattern_no >= S8_PATTERN_COUNT)
		s8_fill(s, r, t->desk);
	else
		s8_fill_pattern(s, r, desks[t->pattern_no].tile);
}

static int rgb3(const uint8_t c[3])
{
	return s8_rgb(c[0], c[1], c[2]);
}

void s8_theme_make(S8Theme *t, int look, int accent, int pattern, int mono)
{
	if (look < 0 || look >= S8_LOOK_COUNT)
		look = S8_LOOK_PLATINUM;
	if (accent < 0 || accent >= S8_ACCENT_COUNT)
		accent = 0;
	memset(t, 0, sizeof(*t));
	t->look = look;
	t->accent_no = accent;
	t->pattern_no = pattern;
	/* Black and white because the screen is, or because it was asked
	 * for: the look of an SE/30 on a screen that could do more. */
	mono = mono || look == S8_LOOK_BW;
	t->mono = mono != 0;

	if (mono) {
		/*
		 * Black and white. Faces are white and cast no shadow, so
		 * controls come out as plain outlines. The grays are the ones
		 * a 1-bit screen shows as patterns: a quarter black for what a
		 * scroll box slides in, half for dimmed text and the desktop.
		 */
		int white = S8_WHITE, black = S8_BLACK;
		int half = s8_gray(0x88), quarter = s8_gray(0xAA);

		t->face = t->light = t->shadow = white;
		t->dark = t->frame = t->text = black;
		t->text_dim = half;
		t->pressed = black;
		t->pressed_text = white;
		t->window = white;
		t->window_text = black;
		t->hilite = t->select = black;
		t->hilite_text = t->select_text = white;
		t->menu = white;
		t->menu_text = black;
		t->menu_dim = half;
		t->menu_sel = black;
		t->menu_sel_text = white;
		t->title = t->title_light = white;
		t->title_dark = t->title_text = black;
		t->idle = white;
		t->idle_text = t->idle_frame = t->drop = black;
		t->accent = t->accent_light = white;
		t->accent_dark = black;
		t->track = t->track_shadow = quarter;
		t->desk = half;
		return;
	}

	switch (look) {
	case S8_LOOK_HITECH:
		/* Dark metal, light lettering, paper left white. */
		t->face = s8_gray(0x55);
		t->light = s8_gray(0x88);
		t->shadow = s8_gray(0x33);
		t->dark = s8_gray(0x11);
		t->frame = S8_BLACK;
		t->text = S8_WHITE;
		t->text_dim = s8_gray(0x99);
		t->pressed = s8_gray(0x22);
		t->pressed_text = S8_WHITE;
		t->menu = s8_gray(0x33);
		t->menu_text = S8_WHITE;
		t->menu_dim = s8_gray(0x88);
		t->menu_sel = rgb3(accents[accent].mid);
		t->menu_sel_text = S8_BLACK;
		t->title = s8_gray(0x33);
		t->title_light = s8_gray(0x77);
		t->title_dark = S8_BLACK;
		t->title_text = S8_WHITE;
		t->idle = s8_gray(0x55);
		t->idle_text = s8_gray(0xAA);
		t->idle_frame = s8_gray(0x22);
		t->drop = S8_BLACK;
		t->track = s8_gray(0x22);
		t->track_shadow = S8_BLACK;
		t->desk = s8_rgb(0x33, 0x33, 0x66);
		break;
	case S8_LOOK_GIZMO:
		/* Crayon colors. */
		t->face = s8_rgb(0xFF, 0xCC, 0x66);
		t->light = s8_rgb(0xFF, 0xFF, 0x99);
		t->shadow = s8_rgb(0xCC, 0x99, 0x33);
		t->dark = s8_rgb(0x99, 0x66, 0x00);
		t->frame = s8_rgb(0x33, 0x00, 0x66);
		t->text = s8_rgb(0x33, 0x00, 0x66);
		t->text_dim = s8_rgb(0xCC, 0x99, 0x33);
		t->pressed = s8_rgb(0xCC, 0x66, 0x00);
		t->pressed_text = S8_WHITE;
		t->menu = s8_rgb(0x99, 0xFF, 0x99);
		t->menu_text = s8_rgb(0x33, 0x00, 0x66);
		t->menu_dim = s8_rgb(0x66, 0xCC, 0x66);
		t->menu_sel = s8_rgb(0xFF, 0x33, 0x99);
		t->menu_sel_text = S8_WHITE;
		t->title = s8_rgb(0x66, 0xCC, 0xFF);
		t->title_light = S8_WHITE;
		t->title_dark = s8_rgb(0x33, 0x66, 0xCC);
		t->title_text = s8_rgb(0x33, 0x00, 0x66);
		t->idle = s8_rgb(0xCC, 0xFF, 0xFF);
		t->idle_text = s8_rgb(0x66, 0x99, 0xCC);
		t->idle_frame = s8_rgb(0x66, 0x66, 0x99);
		t->drop = s8_rgb(0x33, 0x00, 0x66);
		t->track = s8_rgb(0xFF, 0x99, 0x33);
		t->track_shadow = s8_rgb(0xCC, 0x66, 0x00);
		t->desk = s8_rgb(0x33, 0x99, 0x99);
		break;
	default:
		/* Platinum: light gray, lit from the top left. */
		t->face = s8_gray(0xDD);
		t->light = S8_WHITE;
		t->shadow = s8_gray(0xAA);
		t->dark = s8_gray(0x77);
		t->frame = S8_BLACK;
		t->text = S8_BLACK;
		t->text_dim = s8_gray(0x88);
		t->pressed = s8_gray(0x66);
		t->pressed_text = S8_WHITE;
		t->menu = s8_gray(0xDD);
		t->menu_text = S8_BLACK;
		t->menu_dim = s8_gray(0x88);
		t->menu_sel = s8_rgb(0x33, 0x33, 0x99);
		t->menu_sel_text = S8_WHITE;
		t->title = s8_gray(0xCC);
		t->title_light = S8_WHITE;
		t->title_dark = s8_gray(0x77);
		t->title_text = S8_BLACK;
		t->idle = s8_gray(0xDD);
		t->idle_text = s8_gray(0x77);
		t->idle_frame = s8_gray(0x55);
		t->drop = s8_gray(0x55);
		t->track = s8_gray(0xAA);
		t->track_shadow = s8_gray(0x77);
		t->desk = s8_rgb(0x66, 0x66, 0x99);
		break;
	}
	t->window = S8_WHITE;
	t->window_text = S8_BLACK;
	t->hilite = rgb3(accents[accent].mid);
	t->hilite_text = S8_BLACK;
	t->select = S8_BLACK;
	t->select_text = S8_WHITE;
	t->accent = rgb3(accents[accent].mid);
	t->accent_light = S8_WHITE;
	t->accent_dark = rgb3(accents[accent].dark);
}

/* The row of the baseline for text centered up and down in h rows from y. */
static int baseline_in(const S8Font *font, int y, int h)
{
	int cap = font->ascent - 1;	/* the top row is for overshoot */

	return y + (h - cap) / 2 + cap - 1;
}

/* A frame, and its inside, with corners rounded two pixels deep. */
static void round2_frame(S8Surface *s, S8Rect r, int color)
{
	if (r.w < 6 || r.h < 6) {
		s8_round_frame(s, r, color);
		return;
	}
	s8_hline(s, r.x + 2, r.y, r.w - 4, color);
	s8_hline(s, r.x + 2, r.y + r.h - 1, r.w - 4, color);
	s8_vline(s, r.x, r.y + 2, r.h - 4, color);
	s8_vline(s, r.x + r.w - 1, r.y + 2, r.h - 4, color);
	s8_pixel(s, r.x + 1, r.y + 1, color);
	s8_pixel(s, r.x + r.w - 2, r.y + 1, color);
	s8_pixel(s, r.x + 1, r.y + r.h - 2, color);
	s8_pixel(s, r.x + r.w - 2, r.y + r.h - 2, color);
}

static void round2_fill(S8Surface *s, S8Rect r, int color)
{
	if (r.w < 6 || r.h < 6) {
		s8_round_fill(s, r, color);
		return;
	}
	s8_hline(s, r.x + 2, r.y, r.w - 4, color);
	s8_hline(s, r.x + 1, r.y + 1, r.w - 2, color);
	s8_fill(s, s8_rect(r.x, r.y + 2, r.w, r.h - 4), color);
	s8_hline(s, r.x + 1, r.y + r.h - 2, r.w - 2, color);
	s8_hline(s, r.x + 2, r.y + r.h - 1, r.w - 4, color);
}

void s8_draw_raised(S8Surface *s, const S8Theme *t, S8Rect r, int state)
{
	if (state & S8_PRESSED) {
		s8_fill(s, r, t->pressed);
		s8_bevel(s, r, t->dark, t->mono ? t->pressed : t->shadow);
	} else {
		s8_fill(s, r, t->face);
		s8_bevel(s, r, t->light, t->shadow);
	}
}

void s8_draw_sunken(S8Surface *s, const S8Theme *t, S8Rect r)
{
	s8_fill(s, r, t->face);
	s8_bevel(s, r, t->shadow, t->light);
}

void s8_draw_button(S8Surface *s, const S8Theme *t, S8Rect r,
		    const char *label, int state)
{
	const S8Font *font = s8_font_system();
	int pressed = (state & S8_PRESSED) && !(state & S8_DISABLED);
	int outline = (state & S8_DISABLED) && !t->mono ? t->dark : t->frame;
	int ink = (state & S8_DISABLED) ? t->text_dim :
		  pressed ? t->pressed_text : t->text;
	S8Rect in = s8_rect_inset(r, 1, 1);

	if (state & S8_DEFAULT) {
		/* A ring around the button: the one Return presses. */
		S8Rect ring = s8_rect_inset(r, -3, -3);

		round2_fill(s, ring, t->face);
		round2_frame(s, ring, outline);
		if (t->mono) {
			round2_frame(s, s8_rect_inset(r, -2, -2), outline);
		} else {
			S8Rect lit = s8_rect_inset(r, -2, -2);

			s8_hline(s, lit.x + 2, lit.y, lit.w - 5, t->light);
			s8_vline(s, lit.x, lit.y + 2, lit.h - 5, t->light);
			s8_hline(s, lit.x + 3, lit.y + lit.h - 1, lit.w - 5,
				 t->shadow);
			s8_vline(s, lit.x + lit.w - 1, lit.y + 3, lit.h - 5,
				 t->shadow);
		}
	}
	round2_fill(s, r, pressed ? t->pressed : t->face);
	round2_frame(s, r, outline);
	if (!t->mono) {
		int top = pressed ? t->dark : t->light;
		int bottom = pressed ? t->pressed : t->shadow;

		s8_hline(s, in.x + 1, in.y, in.w - 3, top);
		s8_vline(s, in.x, in.y + 1, in.h - 3, top);
		s8_hline(s, in.x + 2, in.y + in.h - 1, in.w - 3, bottom);
		s8_vline(s, in.x + in.w - 1, in.y + 2, in.h - 3, bottom);
	}
	s8_text_center(s, r.x + 4, baseline_in(font, r.y, r.h), r.w - 8, font,
		       label, ink, 0);
}

/* A box or a circle 12 pixels across, then the label. */
static int toggle_ink(const S8Theme *t, int state)
{
	return (state & S8_DISABLED) ? t->text_dim : t->text;
}

static void toggle_label(S8Surface *s, const S8Theme *t, S8Rect r,
			 const char *label, int state)
{
	const S8Font *font = s8_font_system();

	if (label && *label)
		s8_text_fit(s, r.x + 17, baseline_in(font, r.y, r.h),
			    r.w - 17, font, label, toggle_ink(t, state), 0);
}

void s8_draw_checkbox(S8Surface *s, const S8Theme *t, S8Rect r,
		      const char *label, int state)
{
	S8Rect box = s8_rect(r.x, r.y + (r.h - 12) / 2, 12, 12);
	int ink = toggle_ink(t, state);
	int pressed = (state & S8_PRESSED) && !(state & S8_DISABLED);

	s8_fill(s, box, pressed ? t->pressed : t->face);
	s8_frame(s, box, (state & S8_DISABLED) && !t->mono ? t->dark
							  : t->frame);
	if (!t->mono && !pressed)
		s8_bevel(s, s8_rect_inset(box, 1, 1), t->light, t->shadow);
	if (pressed)
		ink = t->pressed_text;
	if (state & S8_MIXED) {
		s8_fill(s, s8_rect(box.x + 3, box.y + 5, 6, 2), ink);
	} else if (state & S8_CHECKED) {
		/* A tick, two pixels thick. */
		s8_line(s, box.x + 3, box.y + 5, box.x + 5, box.y + 7, ink);
		s8_line(s, box.x + 3, box.y + 6, box.x + 5, box.y + 8, ink);
		s8_line(s, box.x + 5, box.y + 7, box.x + 9, box.y + 3, ink);
		s8_line(s, box.x + 5, box.y + 8, box.x + 9, box.y + 4, ink);
	}
	toggle_label(s, t, r, label, state);
}

void s8_draw_radio(S8Surface *s, const S8Theme *t, S8Rect r,
		   const char *label, int state)
{
	/* The circle: o is outline, a dot is inside. */
	static const char shape[12][13] = {
		"    oooo    ",
		"  oo....oo  ",
		" o........o ",
		" o........o ",
		"o..........o",
		"o..........o",
		"o..........o",
		"o..........o",
		" o........o ",
		" o........o ",
		"  oo....oo  ",
		"    oooo    ",
	};
	int x = r.x, y = r.y + (r.h - 12) / 2;
	int ink = toggle_ink(t, state);
	int pressed = (state & S8_PRESSED) && !(state & S8_DISABLED);
	int outline = (state & S8_DISABLED) && !t->mono ? t->dark : t->frame;
	int row, col;

	for (row = 0; row < 12; row++) {
		for (col = 0; col < 12; col++) {
			if (shape[row][col] == 'o')
				s8_pixel(s, x + col, y + row, outline);
			else if (shape[row][col] == '.')
				s8_pixel(s, x + col, y + row,
					 pressed ? t->pressed : t->face);
		}
	}
	if (state & S8_CHECKED) {
		s8_fill(s, s8_rect(x + 4, y + 3, 4, 6),
			pressed ? t->pressed_text : ink);
		s8_fill(s, s8_rect(x + 3, y + 4, 6, 4),
			pressed ? t->pressed_text : ink);
	}
	toggle_label(s, t, r, label, state);
}

void s8_draw_well(S8Surface *s, const S8Theme *t, S8Rect r, int state)
{
	if (!t->mono)
		s8_bevel(s, r, t->shadow, t->light);
	s8_frame(s, s8_rect_inset(r, 1, 1),
		 (state & S8_INACTIVE) && !t->mono ? t->dark : t->frame);
}

void s8_draw_placard(S8Surface *s, const S8Theme *t, S8Rect r)
{
	s8_fill(s, r, t->face);
	if (!t->mono) {
		s8_hline(s, r.x, r.y, r.w, t->light);
		s8_vline(s, r.x, r.y, r.h - 1, t->light);
	}
	s8_hline(s, r.x, r.y + r.h - 1, r.w, t->mono ? t->frame : t->dark);
}

void s8_draw_header(S8Surface *s, const S8Theme *t, S8Rect r,
		    const char *label, int state)
{
	const S8Font *font = s8_font_small();
	int pressed = state & S8_PRESSED;
	int ink = pressed ? t->pressed_text : t->text;

	s8_fill(s, r, pressed ? t->pressed : t->face);
	if (!t->mono && !pressed) {
		s8_hline(s, r.x, r.y, r.w - 1, t->light);
		s8_vline(s, r.x, r.y, r.h - 1, t->light);
	}
	s8_vline(s, r.x + r.w - 1, r.y, r.h, t->mono ? t->frame : t->shadow);
	s8_hline(s, r.x, r.y + r.h - 1, r.w, t->mono ? t->frame : t->dark);
	if (label && *label)
		s8_text_fit(s, r.x + 4, baseline_in(font, r.y, r.h - 1),
			    r.w - 8, font, label, ink,
			    (state & S8_CHECKED) ? S8_UNDERLINE : 0);
}

void s8_draw_progress(S8Surface *s, const S8Theme *t, S8Rect r, long done,
		      long total)
{
	S8Rect in = s8_rect_inset(r, 1, 1);
	int fill;

	if (done < 0)
		done = 0;
	if (total <= 0)
		total = 1;
	if (done > total)
		done = total;
	fill = (int)((long long)in.w * done / total);
	s8_frame(s, r, t->frame);
	s8_fill(s, in, t->track);
	if (!t->mono) {
		s8_hline(s, in.x, in.y, in.w, t->track_shadow);
		s8_vline(s, in.x, in.y, in.h, t->track_shadow);
	}
	if (fill > 0) {
		S8Rect bar = s8_rect(in.x, in.y, fill, in.h);

		if (t->mono) {
			s8_fill(s, bar, t->frame);
		} else {
			s8_fill(s, bar, t->accent);
			s8_bevel(s, bar, t->accent_light, t->accent_dark);
			if (fill < in.w)
				s8_vline(s, in.x + fill, in.y, in.h, t->frame);
		}
	}
}

void s8_draw_separator(S8Surface *s, const S8Theme *t, int x, int y, int w)
{
	if (t->mono) {
		s8_hline(s, x, y, w, t->text_dim);
		return;
	}
	s8_hline(s, x, y, w, t->shadow);
	s8_hline(s, x, y + 1, w, t->light);
}

void s8_draw_grow(S8Surface *s, const S8Theme *t, S8Rect r, int state)
{
	int i;

	/* r is the S8_GROW square; the lines along its top and left belong
	 * to whatever is next to it. */
	if (state & S8_INACTIVE) {
		s8_fill(s, r, t->mono ? t->window : t->face);
		return;
	}
	s8_fill(s, r, t->face);
	if (!t->mono) {
		s8_hline(s, r.x, r.y, r.w, t->light);
		s8_vline(s, r.x, r.y, r.h, t->light);
	}
	/* Three ridges across the corner. */
	for (i = 0; i < 3; i++) {
		int d = 4 + i * 3;

		s8_line(s, r.x + r.w - 2, r.y + d, r.x + d, r.y + r.h - 2,
			t->mono ? t->frame : t->dark);
		if (!t->mono)
			s8_line(s, r.x + r.w - 2, r.y + d + 1, r.x + d + 1,
				r.y + r.h - 2, t->light);
	}
}

void s8_draw_triangle(S8Surface *s, const S8Theme *t, int x, int y, int open,
		      int state)
{
	int ink = (state & S8_PRESSED) ? t->frame : t->mono ? t->frame : t->dark;
	int i;

	if (open) {
		/* Pointing down: 9 wide, 5 tall. */
		for (i = 0; i < 5; i++)
			s8_hline(s, x + i, y + 2 + i, 9 - 2 * i, ink);
	} else {
		/* Pointing right: 5 wide, 9 tall. */
		for (i = 0; i < 5; i++)
			s8_vline(s, x + 2 + i, y + i, 9 - 2 * i, ink);
	}
}

/* ---- scroll bars ---- */

/* Along the bar: where it starts, how long it is, and the track inside the
 * two arrows. */
static void sb_span(const S8ScrollBar *sb, int *start, int *len, int *track,
		    int *track_len)
{
	*start = sb->vertical ? sb->r.y : sb->r.x;
	*len = sb->vertical ? sb->r.h : sb->r.w;
	*track = *start + S8_SCROLL_W;
	*track_len = *len - 2 * S8_SCROLL_W;
}

/* The box: where it starts along the bar and how long it is. 0 if none. */
static int sb_thumb(const S8ScrollBar *sb, int *pos, int *size)
{
	int start, len, track, track_len;
	long page = sb->page > 0 ? sb->page : 1;
	long value = sb->value;

	sb_span(sb, &start, &len, &track, &track_len);
	if (sb->max <= 0 || track_len < S8_SCROLL_W + 4)
		return 0;
	if (value < 0)
		value = 0;
	if (value > sb->max)
		value = sb->max;
	/* As much of the track as a screenful is of the whole. */
	*size = (int)((long long)track_len * page / (sb->max + page));
	if (*size < S8_SCROLL_W)
		*size = S8_SCROLL_W;
	if (*size > track_len - 4)
		*size = track_len - 4;
	*pos = track + (int)((long long)(track_len - *size) * value / sb->max);
	return 1;
}

S8Rect s8_scrollbar_thumb(const S8ScrollBar *sb)
{
	int pos, size;

	if (!sb_thumb(sb, &pos, &size))
		return s8_rect(0, 0, 0, 0);
	if (sb->vertical)
		return s8_rect(sb->r.x, pos, S8_SCROLL_W, size);
	return s8_rect(pos, sb->r.y, size, S8_SCROLL_W);
}

long s8_scrollbar_value_at(const S8ScrollBar *sb, int at)
{
	int start, len, track, track_len, pos, size;
	long value;

	if (!sb_thumb(sb, &pos, &size))
		return 0;
	sb_span(sb, &start, &len, &track, &track_len);
	if (track_len <= size)
		return 0;
	value = (long)((long long)(at - track) * sb->max / (track_len - size));
	if (value < 0)
		value = 0;
	if (value > sb->max)
		value = sb->max;
	return value;
}

int s8_scrollbar_part(const S8ScrollBar *sb, int x, int y)
{
	int start, len, track, track_len, pos, size;
	int at = sb->vertical ? y : x;

	if (!s8_rect_has(sb->r, x, y) || sb->max <= 0)
		return S8_SB_NONE;
	sb_span(sb, &start, &len, &track, &track_len);
	if (at < track)
		return S8_SB_UP;
	if (at >= track + track_len)
		return S8_SB_DOWN;
	if (!sb_thumb(sb, &pos, &size))
		return S8_SB_NONE;
	if (at < pos)
		return S8_SB_PAGE_UP;
	if (at >= pos + size)
		return S8_SB_PAGE_DOWN;
	return S8_SB_THUMB;
}

/* An arrow head 7 by 4 centered in box, pointing one of four ways. */
static void sb_arrow(S8Surface *s, S8Rect box, int vertical, int forward,
		     int ink)
{
	int cx = box.x + box.w / 2, cy = box.y + box.h / 2;
	int i;

	for (i = 0; i < 4; i++) {
		int half = forward ? 3 - i : i;

		if (vertical)
			s8_hline(s, cx - half, cy - 2 + i, 2 * half + 1, ink);
		else
			s8_vline(s, cx - 2 + i, cy - half, 2 * half + 1, ink);
	}
}

void s8_draw_scrollbar(S8Surface *s, const S8Theme *t, const S8ScrollBar *sb,
		       int state)
{
	S8Rect r = sb->r, in = s8_rect_inset(r, 1, 1);
	int start, len, track, track_len, pos, size, end, i;
	int live = sb->max > 0 && !(state & (S8_INACTIVE | S8_DISABLED));

	if (state & S8_INACTIVE) {
		/* Behind another window: an empty channel. */
		s8_fill(s, in, t->mono ? t->window : t->face);
		s8_frame(s, r, t->mono ? t->frame : t->dark);
		return;
	}
	s8_frame(s, r, t->frame);
	sb_span(sb, &start, &len, &track, &track_len);
	if (track_len < 0) {
		s8_fill(s, in, t->face);
		return;
	}
	end = track + track_len;	/* where the second arrow starts */

	/* The two arrows, and the lines that part them from the track. */
	for (i = 0; i < 2; i++) {
		int part = i ? S8_SB_DOWN : S8_SB_UP;
		int at = i ? end : start + 1;
		int hit = live && sb->pressed == part;
		S8Rect box = sb->vertical ?
			s8_rect(in.x, at, in.w, S8_SCROLL_W - 1) :
			s8_rect(at, in.y, S8_SCROLL_W - 1, in.h);

		s8_draw_raised(s, t, box, hit ? S8_PRESSED : 0);
		sb_arrow(s, box, sb->vertical, i,
			 !live ? t->text_dim : hit ? t->pressed_text : t->text);
		if (sb->vertical)
			s8_hline(s, in.x, i ? end - 1 : track - 1, in.w,
				 t->frame);
		else
			s8_vline(s, i ? end - 1 : track - 1, in.y, in.h,
				 t->frame);
	}
	/* Between those two lines, the track. */
	{
		S8Rect tr = sb->vertical ?
			s8_rect(in.x, track, in.w, track_len - 1) :
			s8_rect(track, in.y, track_len - 1, in.h);

		if (!live) {
			s8_fill(s, tr, t->mono ? t->window : t->face);
			return;
		}
		s8_fill(s, tr, t->track);
		if (!t->mono) {
			s8_hline(s, tr.x, tr.y, tr.w, t->track_shadow);
			s8_vline(s, tr.x, tr.y, tr.h, t->track_shadow);
		}
	}
	if (!sb_thumb(sb, &pos, &size))
		return;
	/* The box overlaps the dividing line when it is hard against it. */
	{
		S8Rect box = sb->vertical ?
			s8_rect(r.x, pos - 1, r.w, size + 1) :
			s8_rect(pos - 1, r.y, size + 1, r.h);
		S8Rect face = s8_rect_inset(box, 1, 1);
		int held = sb->pressed == S8_SB_THUMB;
		int mid = sb->vertical ? face.y + face.h / 2
				       : face.x + face.w / 2;

		s8_frame(s, box, t->frame);
		s8_fill(s, face, held && !t->mono ? t->accent_dark : t->accent);
		if (!t->mono)
			s8_bevel(s, face, t->accent_light,
				 held ? t->accent : t->accent_dark);
		/* Grip lines across the middle. */
		for (i = -3; i <= 3; i += 2) {
			int ink = t->mono ? t->frame : t->accent_dark;

			if (sb->vertical) {
				s8_hline(s, face.x + 3, mid + i, face.w - 6,
					 ink);
				if (!t->mono)
					s8_hline(s, face.x + 4, mid + i + 1,
						 face.w - 7, t->accent_light);
			} else {
				s8_vline(s, mid + i, face.y + 3, face.h - 6,
					 ink);
				if (!t->mono)
					s8_vline(s, mid + i + 1, face.y + 4,
						 face.h - 7, t->accent_light);
			}
		}
	}
}
