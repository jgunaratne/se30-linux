/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Finder: the desktop of System 8.
 *
 * It is an ordinary program, started by the window server (and started
 * again by it should it ever stop): it shows the disks and the Trash on
 * the desktop, opens windows onto folders, starts programs, and moves,
 * copies, renames and throws away files.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

#include "finder.h"

#define DOTS "\xE2\x80\xA6"
#define LQ "\xE2\x80\x9C"
#define RQ "\xE2\x80\x9D"

enum { M_FILE = 1, M_EDIT, M_VIEW, M_SPECIAL, M_HELP };
enum {
	F_NEW_FOLDER = 1, F_OPEN, F_CLOSE, F_INFO, F_DUPLICATE, F_TRASH,
	E_UNDO, E_CUT, E_COPY, E_PASTE, E_CLEAR, E_SELECT_ALL,
	V_ICONS, V_LIST, V_CLEAN_UP,
	S_EMPTY_TRASH, S_RESTART, S_SHUT_DOWN,
	H_READ_ME,
};

static S8Item file_items[] = {
	{ F_NEW_FOLDER, "New Folder", 'N' },
	{ F_OPEN, "Open", 'O' },
	{ F_CLOSE, "Close Window", 'W' },
	{ 0, "" },
	{ F_INFO, "Get Info", 'I' },
	{ F_DUPLICATE, "Duplicate", 'D' },
	{ 0, "" },
	{ F_TRASH, "Move To Trash", 8 },
};

static S8Item edit_items[] = {
	{ E_UNDO, "Undo", 'Z', S8_MI_DISABLED },
	{ 0, "" },
	{ E_CUT, "Cut", 'X' },
	{ E_COPY, "Copy", 'C' },
	{ E_PASTE, "Paste", 'V' },
	{ E_CLEAR, "Clear" },
	{ E_SELECT_ALL, "Select All", 'A' },
};

static S8Item view_items[] = {
	{ V_ICONS, "as Icons" },
	{ V_LIST, "as List" },
	{ 0, "" },
	{ V_CLEAN_UP, "Clean Up" },
};

static S8Item special_items[] = {
	{ S_EMPTY_TRASH, "Empty Trash" DOTS },
	{ 0, "" },
	{ S_RESTART, "Restart" },
	{ S_SHUT_DOWN, "Shut Down" },
};

static S8Item help_items[] = {
	{ H_READ_ME, "About System 8" },
};

#define COUNT(a) ((int)(sizeof(a) / sizeof((a)[0])))

static S8Menu menus[] = {
	{ M_FILE, "File", file_items, COUNT(file_items) },
	{ M_EDIT, "Edit", edit_items, COUNT(edit_items) },
	{ M_VIEW, "View", view_items, COUNT(view_items) },
	{ M_SPECIAL, "Special", special_items, COUNT(special_items) },
	{ M_HELP, "Help", help_items, COUNT(help_items) },
};

static S8Item *item_of(S8Item *items, int count, int id)
{
	int i;

	for (i = 0; i < count; i++)
		if (items[i].id == id)
			return &items[i];
	return &items[0];
}

static void set_flag(S8Item *items, int count, int id, int flag, int on)
{
	S8Item *item = item_of(items, count, id);

	item->flags = on ? item->flags | flag : item->flags & ~flag;
}

/* The window in front, whether or not it is onto a folder. */
static S8Window *front_window(void)
{
	S8Window *w;

	for (w = s8_windows(); w; w = w->next)
		if (w->active)
			return w;
	return 0;
}

void menus_update(void)
{
	static unsigned sent = ~0u;
	View *v = view_front();
	Item *first = 0;
	int count = view_selection(v, &first);
	int folder = v && !v->desktop;
	int files = count && first->kind != K_VOLUME && first->kind != K_TRASH;
	int typing = v && v->renaming >= 0;
	unsigned now = 0;
	int i, j;

#define DIM(items, id, off) \
	set_flag(items, COUNT(items), id, S8_MI_DISABLED, off)
	DIM(file_items, F_NEW_FOLDER, !folder);
	DIM(file_items, F_OPEN, !count);
	DIM(file_items, F_CLOSE, !front_window());
	DIM(file_items, F_INFO, !count);
	DIM(file_items, F_DUPLICATE, !files);
	DIM(file_items, F_TRASH, !files);
	DIM(edit_items, E_CUT, !typing);
	DIM(edit_items, E_COPY, !typing);
	DIM(edit_items, E_PASTE, !typing);
	DIM(edit_items, E_CLEAR, !typing);
	DIM(view_items, V_ICONS, !folder);
	DIM(view_items, V_LIST, !folder);
	DIM(view_items, V_CLEAN_UP, !folder);
	DIM(special_items, S_EMPTY_TRASH, !trash_count());
#undef DIM
	set_flag(view_items, COUNT(view_items), V_ICONS, S8_MI_CHECKED,
		 folder && v->mode == VIEW_ICONS);
	set_flag(view_items, COUNT(view_items), V_LIST, S8_MI_CHECKED,
		 folder && v->mode == VIEW_LIST);
	/* The server is told only when something is different. */
	for (i = 0; i < COUNT(menus); i++)
		for (j = 0; j < menus[i].count; j++)
			now = now * 5 + menus[i].items[j].flags;
	if (now == sent)
		return;
	sent = now;
	s8_menus(menus, COUNT(menus));
}

void complain(const char *what, const char *why)
{
	char text[400];

	snprintf(text, sizeof(text), "%s%s%s", what, why && *why ? " " : "",
		 why ? why : "");
	s8_alert("alert_caution", text, "OK", 0, 0);
}

/* ---- what the menus do ---- */

void open_item(View *v, Item *item)
{
	char app[PATH_ROOM], text[300];
	S8Rect from = view_item_on_screen(v, item);
	S8Rect mid = s8_rect(s8_screen_w() / 2 - 150, s8_screen_h() / 2 - 100,
			     300, 200);
	/* The program that opens each kind of document. */
	const char *opener = item->kind == K_TEXT ? "SimpleText" :
			     item->kind == K_PAINT ? "Paint" :
			     item->kind == K_WRITE ? "Write" :
			     item->kind == K_SHEETS ? "Sheets" : 0;

	switch (item->kind) {
	case K_FOLDER:
	case K_VOLUME:
	case K_TRASH:
		view_open(item->path, from);
		break;
	case K_APP:
		snprintf(app, sizeof(app), "%s/System Folder/System",
			 strcmp(s8_root(), "/") ? s8_root() : "");
		if (!strcmp(item->path, app)) {
			complain("The System file cannot be opened: it is "
				 "what is running everything you see.", "");
			break;
		}
		snprintf(app, sizeof(app), "%s/System Folder/Classic",
			 strcmp(s8_root(), "/") ? s8_root() : "");
		if (!strcmp(item->path, app)) {
			complain("The Classic file cannot be opened directly: "
				 "open a Classic Mac OS application instead, "
				 "or use the Classic control panel.", "");
			break;
		}
		s8_zoom(from, mid);
		s8_launch(item->path, "");
		break;
	case K_MAC_APP:
		if (!s8_classic()->enabled) {
			snprintf(text, sizeof(text),
				 "The Classic Mac OS application " LQ "%s" RQ
				 " could not be opened, because Mac OS "
				 "compatibility is turned off.", item->name);
			complain(text,
				 "Turn it on in the Classic control panel.");
			break;
		}
		s8_zoom(from, mid);
		s8_launch(item->path, "");
		break;
	case K_TEXT:
	case K_PAINT:
	case K_WRITE:
	case K_SHEETS:
		snprintf(app, sizeof(app), "%s/Applications/%s",
			 strcmp(s8_root(), "/") ? s8_root() : "", opener);
		if (access(app, X_OK)) {
			snprintf(text, sizeof(text), "%s, which opens "
				 "documents like this one, is not in the "
				 "Applications folder.", opener);
			complain(text, "");
			break;
		}
		s8_zoom(from, mid);
		s8_launch(app, item->path);
		break;
	default:
		snprintf(text, sizeof(text),
			 "The document " LQ "%s" RQ " could not be opened, "
			 "because the application program that created it "
			 "could not be found.", item->name);
		complain(text, "");
		break;
	}
}

void do_open(View *v)
{
	char **paths;
	int n = 0, i, j;

	/* By path: opening one thing may change the window they are in. */
	paths = calloc(v->count + 1, sizeof(*paths));
	for (i = 0; paths && i < v->count; i++)
		if (v->items[i].selected)
			paths[n++] = strdup(v->items[i].path);
	for (j = 0; j < n; j++) {
		for (i = 0; i < v->count; i++) {
			if (!strcmp(v->items[i].path, paths[j])) {
				open_item(v, &v->items[i]);
				break;
			}
		}
		free(paths[j]);
	}
	free(paths);
}

void do_new_folder(View *v)
{
	char name[80], err[200];
	int i;

	if (v->desktop)
		return;
	if (file_new_folder(v->path, name, sizeof(name), err)) {
		complain("A new folder could not be made.", err);
		return;
	}
	view_reload(v);
	view_select_name(v, name);
	/* It starts out ready to be given a name. */
	for (i = 0; i < v->count; i++)
		if (!strcmp(v->items[i].name, name))
			view_rename_begin(v, i);
}

/* Does one thing to each selected file, then reads the folders again. */
static void each_selected(View *v, int (*fn)(const char *path, char *err),
			  const char *failure)
{
	char err[200] = "";
	char **paths;
	int n = 0, failed = 0, i;

	paths = calloc(v->count + 1, sizeof(*paths));
	for (i = 0; paths && i < v->count; i++)
		if (v->items[i].selected && v->items[i].kind != K_VOLUME &&
		    v->items[i].kind != K_TRASH)
			paths[n++] = strdup(v->items[i].path);
	for (i = 0; i < n; i++) {
		if (fn(paths[i], err) && !failed++)
			complain(failure, err);
		free(paths[i]);
	}
	free(paths);
	view_reload(v);
	view_reload_path(trash_path);
}

void do_trash(View *v)
{
	each_selected(v, file_trash, "That could not be put in the Trash.");
}

void do_duplicate(View *v)
{
	file_made[0] = 0;
	each_selected(v, file_duplicate, "That could not be duplicated.");
	/* The copy is what is selected afterwards, ready to be renamed. */
	if (file_made[0])
		view_select_name(v, file_made);
}

static void do_empty_trash(void)
{
	char text[200], err[200];
	int n = trash_count();

	if (!n)
		return;
	snprintf(text, sizeof(text),
		 "The Trash contains %d item%s. Are you sure you want to "
		 "permanently remove %s?", n, n == 1 ? "" : "s",
		 n == 1 ? "it" : "them");
	if (s8_alert("alert_caution", text, "OK", "Cancel", 0) != 1)
		return;
	if (trash_empty(err))
		complain("Not everything in the Trash could be removed.", err);
	view_reload_path(trash_path);
	menus_update();
}

static void do_close(void)
{
	S8Window *w = front_window();
	View *v = w ? view_of(w) : 0;
	S8Event ev = { S8_EV_CLOSE, w };

	if (v)
		view_close(v);
	else if (w)
		s8_dispatch(&ev);	/* as if its close box were clicked */
}

static void do_read_me(void)
{
	char path[PATH_ROOM], app[PATH_ROOM];
	const char *root = strcmp(s8_root(), "/") ? s8_root() : "";

	snprintf(path, sizeof(path), "%s/Read Me", root);
	snprintf(app, sizeof(app), "%s/Applications/SimpleText", root);
	if (access(path, R_OK) || access(app, X_OK))
		about_open();
	else
		s8_launch(app, path);
}

/* Leaving stops whatever is being copied, and what it had made so far is
 * removed: worth a question first. leave is what the menu calls it. */
static int may_leave(const char *leave)
{
	char text[160];

	if (!copy_count())
		return 1;
	snprintf(text, sizeof(text), "Files are still being copied. %s now, "
		 "and stop copying them?", leave);
	return s8_alert("alert_caution", text, leave, "Cancel", 0) == 1;
}

static void menu(int item)
{
	View *v = view_front();
	Item *first = 0;

	switch (item) {
	case F_NEW_FOLDER:
		do_new_folder(v);
		break;
	case F_OPEN:
		do_open(v);
		break;
	case F_CLOSE:
		do_close();
		break;
	case F_INFO:
		view_selection(v, &first);
		if (first)
			info_open(first);
		break;
	case F_DUPLICATE:
		do_duplicate(v);
		break;
	case F_TRASH:
		do_trash(v);
		break;
	case E_CUT:
		s8_edit_command(v->win, S8_EDIT_CUT);
		break;
	case E_COPY:
		s8_edit_command(v->win, S8_EDIT_COPY);
		break;
	case E_PASTE:
		s8_edit_command(v->win, S8_EDIT_PASTE);
		break;
	case E_CLEAR:
		s8_edit_command(v->win, S8_EDIT_CLEAR);
		break;
	case E_SELECT_ALL:
		if (v->renaming >= 0)
			s8_edit_command(v->win, S8_EDIT_SELECT_ALL);
		else
			view_select_all(v);
		break;
	case V_ICONS:
		view_set_mode(v, VIEW_ICONS);
		break;
	case V_LIST:
		view_set_mode(v, VIEW_LIST);
		break;
	case V_CLEAN_UP:
		view_reload(v);
		break;
	case S_EMPTY_TRASH:
		do_empty_trash();
		break;
	case S_RESTART:
		if (may_leave("Restart"))
			s8_shut_down(S8_RESTART);
		break;
	case S_SHUT_DOWN:
		if (may_leave("Shut Down"))
			s8_shut_down(S8_SHUT_DOWN);
		break;
	case H_READ_ME:
		do_read_me();
		break;
	}
}

static int app_event(S8Event *ev)
{
	switch (ev->type) {
	case S8_EV_MENU:
		menu(ev->item);
		return 1;
	case S8_EV_APP:
		if (ev->what == S8_AE_ABOUT) {
			about_open();
			return 1;
		}
		if (ev->what == S8_AE_REFRESH) {
			view_reload_path(ev->text);
			return 1;
		}
		if (ev->what == S8_AE_OPEN) {
			view_open(ev->text, s8_rect(0, 0, 0, 0));
			return 1;
		}
		break;
	case S8_EV_LOOK:
		menus_update();
		return 1;
	}
	return 0;
}

static void idle(void)
{
	views_check();
	info_tick();
	menus_update();
}

int main(void)
{
	const char *root;

	if (s8_init("Finder", "finder", S8_APP_FINDER)) {
		fprintf(stderr, "Finder: the window server is not running\n");
		return 1;
	}
	root = s8_root();
	snprintf(trash_path, sizeof(trash_path), "%s/.Trash",
		 strcmp(root, "/") ? root : "");
	mkdir(trash_path, 0755);
	s8_darken_table(dark_table, 55);
	s8_on_event(app_event);
	s8_on_idle(idle, 2000);
	desktop_open();
	menus_update();
	s8_run();
	copy_stop_all();
	return 0;
}
