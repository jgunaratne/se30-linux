/* SPDX-License-Identifier: GPL-2.0 */
/*
 * The window server: what its parts share.
 *
 *   main.c    starting up, the loop that waits for things to happen,
 *             programs coming and going, what they ask for
 *   screen.c  the frame buffer: getting pictures onto the real screen
 *   input.c   the mouse and the keyboard
 *   wm.c      windows: their order, frames and what the mouse does to them
 *   menu.c    the menu bar and its menus
 *   sound.c   alert sounds and volume (Apple Sound Chip, host, WAV capture)
 *   control.c the back door the tests come in by
 */
#ifndef S8_SERVER_H
#define S8_SERVER_H

#include <stddef.h>
#include <stdint.h>

#include "s8/gfx.h"
#include "s8/proto.h"
#include "s8/theme.h"
#include "assets.h"

typedef struct Client Client;
typedef struct Window Window;

typedef struct {
	uint16_t id;
	uint16_t flags;		/* S8_MI_* */
	uint16_t shortcut;
	char *text;
} MenuItem;

typedef struct {
	uint16_t id;
	char *title;
	int nitems;
	MenuItem *items;
} Menu;

/* A message that could not be sent yet. */
typedef struct Out {
	struct Out *next;
	int size;
	char data[];
} Out;

struct Client {
	Client *next;
	int fd;
	int pid;
	int said_hello;
	int flags;		/* S8_APP_* */
	char name[S8_NAME_MAX];
	char icon[S8_NAME_MAX];
	char path[S8_PATH_MAX];	/* the program's file, if known */
	Menu *menus;
	int nmenus;
	int cursor;		/* S8_CURSOR_* over its windows */
	Out *out_head, *out_tail;
	int out_count;
	uint32_t pong;		/* the last ping it answered */
	int gone;		/* to be dropped at the end of this round */
};

/* Parts of a window the mouse can land on. */
enum {
	PART_NONE,
	PART_CONTENT,
	PART_TITLE,
	PART_CLOSE,
	PART_ZOOM,
	PART_COLLAPSE,
	PART_GROW,
	PART_FRAME,
};

struct Window {
	Window *above, *below;	/* toward the front, toward the back */
	Client *client;
	uint32_t id;
	int kind;		/* S8_WIN_* */
	int flags;		/* S8_WF_* */
	S8Rect content;		/* its inside, on the screen */
	char title[S8_TITLE_MAX];
	int visible;
	int collapsed;		/* rolled up into its title bar */
	int zoomed;
	S8Rect unzoomed;	/* where it was before it was zoomed */
	int min_w, min_h, max_w, max_h;
	S8Surface buf;		/* the program's picture of the inside */
	void *map;
	size_t map_len;
	S8Region vis;		/* the part of it not covered, on the screen */
	int pressed;		/* PART_* of a box the mouse holds down */
};

/* ---- main.c ---- */
extern Client *clients;
extern const char *s8_root;		/* the disk System 8 lives on */
extern int quitting;
extern S8ClassicCfg classic_cfg;

/* What to put in front of "/System Folder" and the like: the disk's path,
 * or nothing when the disk is the root of everything. */
const char *root_prefix(void);

void logf_(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
#define LOG(...) logf_(__VA_ARGS__)
uint32_t now_ms(void);
void client_send(Client *c, const void *msg);	/* msg starts with S8Header */
void client_send_droppable(Client *c, const void *msg);
Client *client_finder(void);
int launch(const char *path, const char *arg);
void begin_shut_down(int how);
void quit_now(int status);
uint32_t ping_all(void);		/* returns the serial to wait for */
int pongs_in(uint32_t serial);
int programs_starting(void);
void look_changed(void);		/* the theme was replaced: tell all */
void prefs_save(void);
int classic_running_count(void);
void classic_set(const S8ClassicCfg *cfg, int action);

/* ---- screen.c ---- */
extern S8Surface screen;		/* everything is drawn here first */
extern int screen_depth;		/* bits per pixel of the real one */

int screen_open(const char *spec);	/* "fbdev", "mem:WxHxD[:STRIDE]" */
void screen_close(void);
void screen_close_keep(void);		/* detach without clearing or leaving KD_GRAPHICS */
void screen_palette(void);		/* (re)load the colors */
void screen_dirty(S8Rect r);		/* this part of screen has changed */
void screen_flush(void);		/* show what has changed */
void screen_cursor(const S8Cursor *shape);
void screen_cursor_at(int x, int y);
void screen_cursor_hide(int hidden);
void screen_outlines(const S8Rect *rects, int count);
int screen_shot(const char *path);	/* the real screen, as a PPM file */
int screen_census(char *out, int room);	/* how much of it is what color */
void screen_mono(int on);		/* show grays as patterns of dots */
const char *screen_describe(void);

/* ---- input.c ---- */
extern int mouse_x, mouse_y, mouse_down;
extern int key_mods;			/* S8_MOD_* held now */

void input_open(void);
void input_close(void);
int input_fds(int *fds, int max);
void input_read(int fd);
/* Also what the tests call: */
void input_motion(int dx, int dy);
void input_warp(int x, int y);
void input_button(int down);
void input_key(int key, unsigned ch, int mods, int repeat);
void input_hold(int mods);		/* modifier keys held from now on */

/* ---- wm.c ---- */
extern S8Theme theme;
extern Window *front, *back;
extern Window *active;			/* the front window, if any */
extern Client *active_client;		/* whose menus are in the bar */

void wm_init(void);
void wm_damage(S8Rect r);
void wm_damage_all(void);
void wm_paint(void);			/* redraw what is damaged */
void wm_refresh(void);			/* that, and onto the screen */
unsigned wm_speed(void);		/* ms this machine takes over 65536
					 * pixels of it; 0 if too few to tell */
void wm_restack(void);			/* work out again what covers what */
Window *wm_window_new(Client *c, const S8WindowNew *m, int fd);
void wm_window_free(Window *w);
Window *wm_find(Client *c, uint32_t id);
void wm_window_show(Window *w, int show);
void wm_window_front(Window *w);
void wm_window_title(Window *w, const char *title);
void wm_window_place(Window *w, const S8WindowPlace *m, int fd);
void wm_window_damage(Window *w, S8Rect r);
void wm_client_gone(Client *c);
void wm_client_front(Client *c);	/* bring all its windows forward */
void wm_set_active_client(Client *c);
void wm_mouse_down(void);
void wm_mouse_up(void);
void wm_mouse_moved(void);
void wm_key(int key, unsigned ch, int mods, int repeat);
void wm_drag_begin(Client *c, const S8Drag *m);
void wm_zoom(const S8Zoom *m);
void wm_beep(void);
void wm_tick(uint32_t now);		/* animations; called often */
int wm_next_tick(uint32_t now);		/* ms until it wants calling, or -1 */
void wm_flush_motion(void);		/* send the latest pointer position */
void wm_splash(int on);
void wm_splash_progress(int pct, const char *msg);
enum {
	WM_SHUT_NONE = 0,
	WM_SHUT_DOWN = 1,
	WM_SHUT_RESTART = 2,
	WM_SHUT_SAFE_OFF = 3,
};
void wm_shutdown_screen(int kind);
void wm_look(int look, int accent, int pattern);
void wm_menu_took_mouse(void);
void wm_cursor_changed(void);
void wm_forget_click(void);
int wm_list(char *out, int room);	/* for the tests: one line a window */

/* ---- menu.c ---- */
void menu_client_set(Client *c, const char *data, int len, int count);
void menu_client_free(Client *c);
void menu_layout(void);			/* the bar's titles changed */
void menu_draw(S8Rect clip);		/* the bar and any menu that is open */
int menu_is_open(void);
S8Rect menu_open_rect(void);
int menu_mouse_down(int x, int y);	/* 1: the click was the menus' */
void menu_mouse_moved(int x, int y);
void menu_mouse_up(int x, int y);
void menu_close(void);
int menu_shortcut(unsigned ch, int mods);	/* 1: it was a shortcut */
void menu_popup(Client *c, const S8Popup *m, const char *data, int len);
void menu_tick(uint32_t now);
int menu_next_tick(uint32_t now);
void menu_flash_bar(void);
int menu_list(char *out, int room);	/* for the tests */

/* ---- sound.c ---- */
extern S8SoundCfg sound_cfg;

void sound_open(const char *spec, const char *fb_spec, const char *socket);
void sound_close(void);
const char *sound_describe(void);
void sound_rescan(void);
void sound_list_send(Client *to);
int sound_play(const char *name);	/* 1: audio played; 0: flash menu bar */
void sound_pcm(const uint8_t *samples, int count);
void sound_set(const S8SoundCfg *cfg, int action);
int sound_status(char *out, int room);
int sound_list_text(char *out, int room);

/* ---- control.c ---- */
int control_open(const char *path);
int control_fds(int *fds, int max);
void control_ready(int fd);
void control_tick(uint32_t now);
int control_next_tick(uint32_t now);

/* ---- shutdown.c ---- */
enum {
	SHUT_MODE_NONE = 0,
	SHUT_MODE_POWEROFF = 1,
	SHUT_MODE_RESTART = 2,
	SHUT_MODE_UNMOUNT = 3,
	SHUT_MODE_SAFE_OFF = 4,
	SHUT_MODE_SHUTTING_DOWN = 5,
};
int shutdown_run(int mode, const char *fb_spec, const char *shot_path);

#endif
