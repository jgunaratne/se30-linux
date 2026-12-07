/* SPDX-License-Identifier: GPL-2.0 */
/*
 * What a System 8 program is made with: windows, events, menus, controls.
 *
 * A program connects to the window server (s8_init), makes windows, and
 * then mostly waits (s8_run). A window has a surface, which the program
 * draws on whenever it likes; it says which part has changed
 * (s8_invalidate) and the window's "draw" function is called for that part
 * before the program next waits. What the user does arrives as events,
 * which go to the control under the mouse, or else to the window's "event"
 * function, or else to the function given to s8_on_event.
 */
#ifndef S8_APP_H
#define S8_APP_H

#include "s8/gfx.h"
#include "s8/proto.h"
#include "s8/theme.h"

typedef struct S8Window S8Window;
typedef struct S8Control S8Control;

#define S8_DIRTY_RECTS	16

enum {
	S8_EV_NONE,
	S8_EV_MOUSE_DOWN,
	S8_EV_MOUSE_UP,
	S8_EV_MOUSE_MOVE,
	S8_EV_KEY,
	S8_EV_CLOSE,		/* the close box was clicked */
	S8_EV_SIZED,		/* the window has a new size */
	S8_EV_MOVED,
	S8_EV_ACTIVE,		/* the window came to the front */
	S8_EV_IDLE,		/* ...or stopped being there */
	S8_EV_MENU,		/* menu and item say which */
	S8_EV_APP,		/* what is S8_AE_*, with text */
	S8_EV_LOOK,		/* the appearance changed */
	S8_EV_DRAG_OVER,	/* something dragged is over window, or 0 */
	S8_EV_DROP,		/* ...and was let go there */
	S8_EV_CLASSIC,		/* classic compatibility settings changed */
	S8_EV_SOUND,		/* sound volume or alert sound changed */
};

typedef struct {
	int type;
	S8Window *window;
	int x, y;		/* in the window */
	int gx, gy;		/* on the screen */
	int mods;		/* S8_MOD_* */
	int clicks;
	int down;
	int key;		/* S8_KEY_*, or 0 */
	unsigned ch;		/* the character typed, or 0 */
	int repeat;
	int menu, item;
	int what;
	char text[S8_TEXT_MAX];
} S8Event;

struct S8Window {
	S8Window *next;
	uint32_t id;
	int kind, flags;
	int x, y, w, h;		/* the inside, on the screen */
	int shown;
	int active;
	S8Surface surface;
	/* Draws what is in dirty; the clip is already set to it. */
	void (*draw)(S8Window *w, S8Surface *s, S8Rect dirty);
	/* Returns nonzero if it dealt with the event. */
	int (*event)(S8Window *w, S8Event *ev);
	void *user;		/* the program's own */
	S8Control *controls;
	S8Control *focus;	/* the one that is typed into */
	/* The rest is the library's. What has to be drawn again is a few
	 * rectangles, kept apart so that two small changes far from each
	 * other do not cost everything between them. */
	S8Rect dirty[S8_DIRTY_RECTS];
	int ndirty;
	size_t map_len;
	int fd;			/* the file of a surface the server has yet to
				 * be given, or -1 */
};

typedef struct {
	int id;			/* 0 for a dividing line */
	const char *text;
	int shortcut;		/* 'N' for Command-N, or 0 */
	int flags;		/* S8_MI_* */
} S8Item;

typedef struct {
	int id;
	const char *title;
	S8Item *items;
	int count;
} S8Menu;

/* ---- the program (app.c) ---- */

/* Connects to the window server. icon names one of icons/, flags are
 * S8_APP_*. Returns 0, or -1 if there is no server to connect to. */
int s8_init(const char *name, const char *icon, int flags);
const S8Theme *s8_theme(void);
int s8_screen_w(void);
int s8_screen_h(void);
int s8_screen_depth(void);
const char *s8_root(void);	/* the disk System 8 is on */

/* Gets events to where they belong until s8_quit is called. */
void s8_run(void);
void s8_quit(void);
int s8_quitting(void);
/* One event, waiting up to timeout_ms for it (-1: as long as it takes).
 * Returns 0 if none came. */
int s8_next_event(S8Event *ev, int timeout_ms);
void s8_dispatch(S8Event *ev);
/* Events no window or control wanted go to handler. */
void s8_on_event(int (*handler)(S8Event *ev));
/* Calls fn every interval_ms while the program waits; 0 stops it. */
void s8_on_idle(void (*fn)(void), int interval_ms);
/* Calls fn when fd can be read. */
void s8_watch(int fd, void (*fn)(int fd));
void s8_unwatch(int fd);
/* Says that something the program was asked for is still going on behind
 * the scenes (1), or is over (-1). Until all of it is over the program has
 * not caught up, as far as someone waiting for it to is told. */
void s8_busy(int more);
/* For a process the program has made of itself with fork(), to do some
 * work on its own: lets go of what is the program's and not its. It has
 * no windows, and nothing here is for it to call any more. */
void s8_forked(void);

/* While the button that went down in w is held: waits for the mouse to
 * move (or timeout_ms to pass, if not negative), puts where it is in *x
 * and *y, and returns 1; returns 0 once it has been let go. */
int s8_track(S8Window *w, int *x, int *y, int timeout_ms);

/* ---- windows ---- */

/* A window, not yet shown: set its draw and event functions, then show
 * it. x or y may be S8_POS_AUTO. */
S8Window *s8_window_new(int kind, int flags, int x, int y, int w, int h,
			const char *title);
void s8_window_free(S8Window *w);
void s8_window_show(S8Window *w, int show);
void s8_window_front(S8Window *w);
void s8_window_title(S8Window *w, const char *title);
void s8_window_move(S8Window *w, int x, int y);
void s8_window_resize(S8Window *w, int width, int height);
/* The sizes the user can drag it to; 0 for no limit. The largest is also
 * what its zoom box zooms to. */
void s8_window_limits(S8Window *w, int min_w, int min_h, int max_w,
		      int max_h);
void s8_invalidate(S8Window *w, S8Rect r);
void s8_invalidate_all(S8Window *w);
/* Draws what has been invalidated, now rather than when next waiting. */
void s8_update(void);
S8Window *s8_windows(void);	/* the first; follow next */

/* ---- menus and other things the server does ---- */

void s8_menus(const S8Menu *menus, int count);
/* A menu at (gx, gy) on the screen, from inside the handling of a mouse
 * press. Returns the id of the item chosen, or 0. No S8_EV_MOUSE_UP follows
 * for that press. */
int s8_popup(S8Window *w, int gx, int gy, const S8Item *items, int count);
void s8_cursor(int cursor);	/* S8_CURSOR_* */
void s8_beep(void);
/* Outlines that follow the pointer until the button held in w is let go;
 * each rectangle is given relative to the pointer. S8_EV_DRAG_OVER and
 * S8_EV_DROP say where they are. */
void s8_drag(S8Window *w, const S8Rect *rects, int count);
/* A flurry of rectangles from one place to another, on the screen. */
void s8_zoom(S8Rect from, S8Rect to);
/* Starts the program at path, with a document if arg is not empty; or, if
 * it is running, brings it forward and has it open the document. */
void s8_launch(const char *path, const char *arg);
/* An S8_EV_APP for the program called app ("" for the Finder). */
void s8_send(const char *app, int what, const char *text);
void s8_look(int look, int accent, int pattern);
const S8ClassicCfg *s8_classic(void);
int s8_classic_running(void);
void s8_classic_set(const S8ClassicCfg *cfg, int action);
const S8SoundCfg *s8_sound(void);
void s8_sound_set(const S8SoundCfg *cfg, int action);
int s8_sound_list(S8SoundList *list);
void s8_sound_play(const char *name);
void s8_sound_pcm(const uint8_t *samples, int count);
void s8_shut_down(int how);	/* S8_SHUT_DOWN or S8_RESTART */
/* The programs that are running. Returns how many. */
int s8_apps(S8Apps *apps);
/* The clipboard. s8_scrap_get returns text to be freed, or 0. */
void s8_scrap_set(const char *text, int length);
char *s8_scrap_get(int *length);

/* ---- controls (control.c) ---- */

enum {
	S8_CTL_BUTTON,
	S8_CTL_CHECKBOX,
	S8_CTL_RADIO,
	S8_CTL_LABEL,
	S8_CTL_SCROLLBAR,
	S8_CTL_EDIT,
	S8_CTL_PROGRESS,
	S8_CTL_ICON,
};

#define S8_HIDDEN	0x100	/* a control state, beside those in theme.h */
#define S8_CANCEL	0x200	/* the button Escape presses */
#define S8_PLAIN_BOX	0x400	/* a text field with a plain outline */

struct S8Control {
	S8Control *next;
	S8Window *win;
	int kind;
	int id;			/* the program's own */
	S8Rect r;
	int state;		/* S8_DISABLED, S8_CHECKED, S8_DEFAULT, ... */
	char *text;
	const S8Font *font;	/* labels */
	int style;
	int align;		/* labels: 0 left, 1 centered, 2 right */
	const S8Icon *icon;
	long value, max, page;	/* scroll bars, progress */
	int vertical;
	int part;		/* scroll bars: the part held down */
	int caret, anchor;	/* text fields: the selection, in bytes */
	int scroll;
	int limit;		/* text fields: the most bytes */
	/* A button was clicked, a box ticked, text changed; or for a scroll
	 * bar, part (S8_SB_*) is asking to be scrolled by. */
	void (*action)(S8Control *c, int part);
	void *user;
	int shown_active;	/* the library's: whether its window was in
				 * front when it was last drawn, or -1 */
};

S8Control *s8_button(S8Window *w, S8Rect r, const char *label,
		     void (*action)(S8Control *c, int part));
S8Control *s8_checkbox(S8Window *w, S8Rect r, const char *label,
		       void (*action)(S8Control *c, int part));
S8Control *s8_radio(S8Window *w, S8Rect r, const char *label,
		    void (*action)(S8Control *c, int part));
S8Control *s8_label(S8Window *w, S8Rect r, const char *text,
		    const S8Font *font);
S8Control *s8_scrollbar(S8Window *w, S8Rect r, int vertical,
			void (*action)(S8Control *c, int part));
S8Control *s8_edit(S8Window *w, S8Rect r, const char *text, int limit);
S8Control *s8_progress(S8Window *w, S8Rect r);
S8Control *s8_icon_control(S8Window *w, int x, int y, const S8Icon *icon);
void s8_control_free(S8Control *c);
void s8_control_text(S8Control *c, const char *text);
void s8_control_value(S8Control *c, long value);
void s8_control_range(S8Control *c, long max, long page);
void s8_control_state(S8Control *c, int bits, int on);
void s8_control_place(S8Control *c, S8Rect r);
void s8_focus(S8Control *c);		/* give a text field the keyboard */
void s8_edit_select(S8Control *c, int from, int to);
/* What the Edit menu does to the text field that has the keyboard. */
enum { S8_EDIT_CUT, S8_EDIT_COPY, S8_EDIT_PASTE, S8_EDIT_CLEAR,
       S8_EDIT_SELECT_ALL };
int s8_edit_command(S8Window *w, int command);
/* The library's part in an event: controls. Nonzero if one took it. */
int s8_controls_event(S8Window *w, S8Event *ev);
void s8_controls_draw(S8Window *w, S8Surface *s, S8Rect dirty);
void s8_controls_blink(void);

/* ---- asking the user (dialog.c) ---- */

/* A box with a message and up to three buttons, the first the one Return
 * presses. icon: "alert_note", "alert_caution", "alert_stop". Returns 1,
 * 2 or 3: the button clicked. */
int s8_alert(const char *icon, const char *message, const char *button1,
	     const char *button2, const char *button3);
/* The same, with a line to type into under the message: text is what it
 * starts as and what it comes back with. Returns 1 for the first button. */
int s8_ask(const char *message, char *text, int size, const char *button1,
	   const char *button2);
/* Draws text in r, breaking lines between words. Returns the height it
 * took; with s 0, only measures. */
int s8_text_box(S8Surface *s, S8Rect r, const S8Font *font, const char *text,
		int color);
/* Runs until *done is set, with every window but w deaf to the mouse. */
void s8_modal(S8Window *w, int *done);

#endif
