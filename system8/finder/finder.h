/* SPDX-License-Identifier: GPL-2.0 */
/*
 * The Finder: the desktop, and windows onto folders.
 *
 *   main.c   starting, the menus and what each item in them does
 *   files.c  what is on a disk: reading folders; copying, moving, deleting
 *   copy.c   copies that go on while the Finder does other things
 *   view.c   a window onto a folder, as icons or as a list; the desktop
 *   info.c   About This Computer, and Get Info
 */
#ifndef FINDER_H
#define FINDER_H

#include <time.h>

#include "s8/app.h"
#include "s8/macbin.h"
#include "assets.h"

#define PATH_ROOM	1024
#define ERR_ROOM	200	/* for the reason something failed */
/* What a copy is called until all of it is there (copy.c): a name the
 * Finder does not show, as it shows none that starts with a period. */
#define PART_NAME	".copy-"

/* Milliseconds, by a clock that only goes forwards. */
static inline uint32_t ticks(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint32_t)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

enum {
	K_FOLDER,
	K_VOLUME,
	K_TRASH,
	K_APP,
	K_MAC_APP,		/* classic 68k Mac OS application */
	K_TEXT,
	K_PAINT,		/* a picture: Paint's */
	K_WRITE,		/* a document of Write's */
	K_SHEETS,		/* a spreadsheet of Sheets's */
	K_DOC,
};

typedef struct {
	char *name;
	char *path;
	int kind;
	int alias;		/* a link to the real thing */
	long long size;
	time_t mtime;
	const S8Icon *icon, *small;
	S8MacIcon *mac_icon;	/* owned custom Classic Mac icon, if any */
	int selected;
	S8Rect icon_r, name_r;	/* where it is drawn, before scrolling */
} Item;

enum { VIEW_ICONS, VIEW_LIST };

typedef struct View View;
struct View {
	View *next;
	S8Window *win;
	char path[PATH_ROOM];	/* the folder; empty for the desktop */
	int desktop;
	int mode;
	Item *items;
	int count;
	int scroll_x, scroll_y;
	int content_w, content_h;
	S8Control *vbar, *hbar;
	int renaming;		/* the item being renamed, or -1 */
	S8Control *edit;
	int target;		/* the item something is dragged over, or -1 */
	time_t stamp;		/* the folder's date when it was last read */
	S8Rect marquee;		/* the selection rectangle, while dragged */
};

extern View *views;
extern View *desktop;
extern uint8_t dark_table[256];
extern char trash_path[PATH_ROOM];
extern char file_made[320];	/* the name of what was last made */

/* ---- files.c ---- */
const char *base_name(const char *path);
void join(char *out, int room, const char *dir, const char *name);
void dir_of(const char *path, char *out, int room);
void items_load(View *v);
void items_free(View *v);
const char *kind_name(const Item *item);
void format_size(long long bytes, char *out, int room);
void format_date(time_t when, char *out, int room);
/* The name a disk goes by, from where it is mounted. */
void volume_name(const char *path, char *out, int room);
int is_container(const Item *item);
void disk_space(const char *path, long long *total, long long *avail);
long long tree_size(const char *path, int *count);
int trash_count(void);
/* Each returns 0, or -1 with the reason in err. That a copy of anything
 * but a small file has been started does not mean it is there yet: see
 * copy.c. */
int file_new_folder(const char *dir, char *made, int room, char *err);
int file_rename(const char *path, const char *new_name, char *err);
int file_move(const char *path, const char *to_dir, int copy, char *err);
int file_duplicate(const char *path, char *err);
int file_trash(const char *path, char *err);
int file_delete(const char *path, char *err);
int trash_empty(char *err);
/* For copy.c: the copying itself, and tidying up after it. */
int file_copy_tree(const char *from, const char *to, int report);
int file_copy_now(const char *from, const char *to, int and_remove, char *err);
int file_delete_tree(const char *path);	/* -1 with the reason in errno */

/* ---- copy.c ---- */
/* Starts copying from to the new name to, in a process of its own; with
 * and_remove the original goes when the copy is there. Returns 1 if it is
 * on its way, 0 if it is there already, or -1 with the reason in err. */
int copy_start(const char *from, const char *to, int and_remove, char *err);
int copy_count(void);		/* how many are going on */
/* Whether path is the name something being copied will have. */
int copy_pending(const char *path);
/* Whether something is being copied into the folder dir. */
int copy_into(const char *dir);
void copy_stop_all(void);	/* the Finder is leaving */

/* ---- view.c ---- */
void desktop_open(void);
View *view_open(const char *path, S8Rect from);
View *view_for(const char *path);
View *view_of(S8Window *w);
void view_close(View *v);
void view_reload(View *v);
void view_reload_path(const char *dir);
void views_check(void);		/* reload those whose folders changed */
void view_set_mode(View *v, int mode);
View *view_front(void);		/* the one commands apply to */
int view_selection(View *v, Item **first);
void view_select_all(View *v);
void view_select_name(View *v, const char *name);
void view_rename_begin(View *v, int n);
void view_rename_end(View *v, int keep);
/* Where an item is on the screen: for things that fly out of it. */
S8Rect view_item_on_screen(View *v, const Item *item);

/* ---- main.c ---- */
void open_item(View *v, Item *item);
void menus_update(void);
void complain(const char *what, const char *why);
void do_new_folder(View *v);
void do_trash(View *v);
void do_duplicate(View *v);
void do_open(View *v);

/* ---- info.c ---- */
void about_open(void);
void info_open(const Item *item);
void info_tick(void);

#endif
