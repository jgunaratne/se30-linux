/* SPDX-License-Identifier: GPL-2.0 */
/*
 * The appearance: what colors things are and how controls are drawn.
 *
 * The window server draws the menu bar and the frames of windows; each
 * program draws the controls inside its own windows. Both do it through
 * here, with the theme the server hands out, so that they match. A theme
 * is a table of palette colors by role. On a 1-bit screen the roles are
 * filled with black, white and the grays that come out as patterns there,
 * and the same drawing code produces the black-and-white look.
 */
#ifndef S8_THEME_H
#define S8_THEME_H

#include "s8/gfx.h"

/* Appearances. Any of them falls back to black and white on a 1-bit screen. */
#define S8_LOOK_PLATINUM	0	/* the light gray one, as in Copland */
#define S8_LOOK_HITECH		1	/* the dark one */
#define S8_LOOK_GIZMO		2	/* the loud one */
#define S8_LOOK_BW		3	/* black and white, on a screen with more */
#define S8_LOOK_COUNT		4

/* Accent colors: scroll boxes, progress bars. */
#define S8_ACCENT_COUNT		7

/* Desktop patterns. */
#define S8_PATTERN_COUNT	6

typedef struct {
	uint8_t look;		/* S8_LOOK_* */
	uint8_t accent_no;	/* which accent color */
	uint8_t mono;		/* nonzero when drawn in black and white */
	uint8_t pattern_no;	/* desktop pattern */

	uint8_t face;		/* the surface of controls and frames */
	uint8_t light;		/* edge that catches the light */
	uint8_t shadow;		/* edge that does not */
	uint8_t dark;		/* a stronger shadow */
	uint8_t frame;		/* outlines */
	uint8_t text;		/* text on a face */
	uint8_t text_dim;	/* the same when it cannot be used */
	uint8_t pressed;	/* a face while the mouse holds it down */
	uint8_t pressed_text;

	uint8_t window;		/* inside of a document: paper */
	uint8_t window_text;
	uint8_t hilite;		/* behind selected text */
	uint8_t hilite_text;
	uint8_t select;		/* behind a selected name or row */
	uint8_t select_text;

	uint8_t menu;		/* menu bar and menus */
	uint8_t menu_text;
	uint8_t menu_dim;
	uint8_t menu_sel;	/* behind the item under the mouse */
	uint8_t menu_sel_text;

	uint8_t title;		/* title bar of the front window */
	uint8_t title_light;	/* its stripes: this above... */
	uint8_t title_dark;	/* ...this */
	uint8_t title_text;
	uint8_t idle;		/* title bar of the other windows */
	uint8_t idle_text;
	uint8_t idle_frame;
	uint8_t drop;		/* the shadow a window casts */

	uint8_t accent;		/* scroll boxes, progress */
	uint8_t accent_light;
	uint8_t accent_dark;
	uint8_t track;		/* what a scroll box slides in */
	uint8_t track_shadow;

	uint8_t desk;		/* the desktop where no pattern is drawn */
	uint8_t reserved[3];
} S8Theme;

/* Sizes, in pixels. The same in every appearance. */
#define S8_MENUBAR_H	20
#define S8_TITLE_H	19	/* title bar, between the frame lines */
#define S8_SCROLL_W	16	/* a scroll bar, with its frame */
#define S8_GROW		15	/* the size box in a window's corner */
#define S8_BUTTON_H	20
#define S8_ITEM_H	18	/* a menu item */
#define S8_SEP_H	8	/* a dividing line in a menu */

/* Fills in a theme. mono: the screen has one bit per pixel, which leaves
 * black and white whatever look is asked for. */
void s8_theme_make(S8Theme *t, int look, int accent, int pattern, int mono);
const char *s8_look_name(int look);
const char *s8_accent_name(int accent);
const char *s8_pattern_name(int pattern);
/* The desktop, where nothing is on it. */
void s8_draw_desk(S8Surface *s, const S8Theme *t, S8Rect r);

/* The fonts everything is set in. */
const S8Font *s8_font_system(void);	/* menus, titles, buttons */
const S8Font *s8_font_small(void);	/* names of icons, lists */
const S8Font *s8_font_mono(void);	/* the terminal */

/* How a control is, or'ed together. */
#define S8_PRESSED	1
#define S8_DISABLED	2
#define S8_DEFAULT	4	/* the button Return presses */
#define S8_CHECKED	8
#define S8_INACTIVE	16	/* its window is not the front one */
#define S8_FOCUS	32	/* it has the keyboard */
#define S8_MIXED	64

void s8_draw_button(S8Surface *s, const S8Theme *t, S8Rect r,
		    const char *label, int state);
void s8_draw_checkbox(S8Surface *s, const S8Theme *t, S8Rect r,
		      const char *label, int state);
void s8_draw_radio(S8Surface *s, const S8Theme *t, S8Rect r,
		   const char *label, int state);
/* A raised or sunken box in the face color, without contents. */
void s8_draw_raised(S8Surface *s, const S8Theme *t, S8Rect r, int state);
void s8_draw_sunken(S8Surface *s, const S8Theme *t, S8Rect r);
/* The frame around something typed into or scrolled: r is its outside. */
void s8_draw_well(S8Surface *s, const S8Theme *t, S8Rect r, int state);
/* A strip along the top of a window that says something about it. */
void s8_draw_placard(S8Surface *s, const S8Theme *t, S8Rect r);
/* A heading above a column in a list. */
void s8_draw_header(S8Surface *s, const S8Theme *t, S8Rect r,
		    const char *label, int state);
void s8_draw_progress(S8Surface *s, const S8Theme *t, S8Rect r, long done,
		      long total);
void s8_draw_separator(S8Surface *s, const S8Theme *t, int x, int y, int w);
/* The size box, in the bottom-right S8_GROW pixels of a window. */
void s8_draw_grow(S8Surface *s, const S8Theme *t, S8Rect r, int state);
/* A small triangle: pointing right, or down when open. */
void s8_draw_triangle(S8Surface *s, const S8Theme *t, int x, int y, int open,
		      int state);

/* Parts of a scroll bar, for drawing and for finding what the mouse hit. */
enum {
	S8_SB_NONE,
	S8_SB_UP,		/* the arrow at the top or left */
	S8_SB_DOWN,
	S8_SB_PAGE_UP,		/* the track before the box */
	S8_SB_PAGE_DOWN,
	S8_SB_THUMB,
};

typedef struct {
	S8Rect r;		/* S8_SCROLL_W across */
	int vertical;
	long value, max;	/* 0..max; max <= 0 is nothing to scroll */
	long page;		/* how much one screenful is, for the box */
	int pressed;		/* S8_SB_* held down, or 0 */
} S8ScrollBar;

void s8_draw_scrollbar(S8Surface *s, const S8Theme *t, const S8ScrollBar *sb,
		       int state);
int s8_scrollbar_part(const S8ScrollBar *sb, int x, int y);
/* Where the box is; empty if there is none. */
S8Rect s8_scrollbar_thumb(const S8ScrollBar *sb);
/* The value for the box having been dragged so that its top (or left)
 * edge is at pos, in the same coordinates as sb->r. */
long s8_scrollbar_value_at(const S8ScrollBar *sb, int pos);

#endif
