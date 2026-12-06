/* SPDX-License-Identifier: GPL-2.0 */
/*
 * A window onto a folder, showing what is in it as icons or as a list;
 * and the desktop, which is the same thing without a window around it and
 * with the disks and the Trash for its contents.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include "finder.h"

#define HEADER_H	18	/* the strip that says how much there is */
#define HEADS_H		17	/* the headings of a list's columns */
#define CELL_W		80	/* icons are set out on a grid of these */
#define CELL_H		58
#define ROW_H		17
#define NAME_W		190	/* the columns of a list */
#define SIZE_W		64
#define KIND_W		128
#define DATE_W		150
#define LIST_W		(NAME_W + SIZE_W + KIND_W + DATE_W + 24)
#define MAX_GHOSTS	12	/* outlines that follow a drag */
#define ELLIPSIS	"\xE2\x80\xA6"

View *views;
View *desktop;
uint8_t dark_table[256];

static char typed[32];		/* letters typed to find a name by */
static uint32_t typed_when;

/* ---- where things are ---- */

/* The part of the window the contents show through. */
static S8Rect viewport(const View *v)
{
	int top;

	if (v->desktop)
		return s8_rect(0, 0, v->win->w, v->win->h);
	top = HEADER_H + (v->mode == VIEW_LIST ? HEADS_H : 0);
	return s8_rect(0, top, v->win->w - 15, v->win->h - 15 - top);
}

/* An item's rectangle, from the contents to the window. */
static S8Rect to_window(const View *v, S8Rect r)
{
	S8Rect vp = viewport(v);

	return s8_rect_offset(r, vp.x - v->scroll_x, vp.y - v->scroll_y);
}

S8Rect view_item_on_screen(View *v, const Item *item)
{
	return s8_rect_offset(to_window(v, item->icon_r), v->win->x,
			      v->win->y);
}

static int name_width(const Item *item)
{
	return s8_text_width(s8_font_small(), item->name,
			     item->alias ? S8_ITALIC : 0);
}

static void layout_desktop(View *v)
{
	int x = v->win->w - CELL_W - 6;
	int y = S8_MENUBAR_H + 8;
	int i;

	/* The disks down the right-hand side, the Trash in the corner. */
	for (i = 0; i < v->count; i++) {
		Item *item = &v->items[i];
		int tw = name_width(item) + 6;
		int cy = y;

		if (item->kind == K_TRASH)
			cy = v->win->h - CELL_H - 4;
		else
			y += CELL_H + 4;
		if (tw > CELL_W + 20)
			tw = CELL_W + 20;
		item->icon_r = s8_rect(x + (CELL_W - 32) / 2, cy + 2, 32, 32);
		item->name_r = s8_rect(x + (CELL_W - tw) / 2, cy + 37, tw, 13);
	}
}

static void place_bars(View *v)
{
	S8Rect vp = viewport(v);
	int w = v->win->w, h = v->win->h;
	int max_x = v->content_w - vp.w, max_y = v->content_h - vp.h;

	if (max_x < 0)
		max_x = 0;
	if (max_y < 0)
		max_y = 0;
	if (v->scroll_x > max_x)
		v->scroll_x = max_x;
	if (v->scroll_y > max_y)
		v->scroll_y = max_y;
	/* Their outer edges lie on the window's own frame. */
	s8_control_place(v->vbar, s8_rect(w - 15, HEADER_H - 1, 16,
					  h - 15 - (HEADER_H - 1)));
	s8_control_place(v->hbar, s8_rect(-1, h - 15, w - 14, 16));
	s8_control_range(v->vbar, max_y, vp.h);
	s8_control_range(v->hbar, max_x, vp.w);
	s8_control_value(v->vbar, v->scroll_y);
	s8_control_value(v->hbar, v->scroll_x);
}

static void layout(View *v)
{
	S8Rect vp = viewport(v);
	int i;

	if (v->desktop) {
		layout_desktop(v);
		s8_invalidate_all(v->win);
		return;
	}
	if (v->mode == VIEW_LIST) {
		for (i = 0; i < v->count; i++) {
			Item *item = &v->items[i];
			int tw = name_width(item) + 6;

			if (tw > NAME_W - 26)
				tw = NAME_W - 26;
			item->icon_r = s8_rect(4, i * ROW_H, 16, 16);
			item->name_r = s8_rect(23, i * ROW_H + 1, tw, 14);
		}
		v->content_w = LIST_W;
		v->content_h = v->count * ROW_H + 2;
	} else {
		int cols = (vp.w - 8) / CELL_W;
		int rows;

		if (cols < 1)
			cols = 1;
		rows = (v->count + cols - 1) / cols;
		for (i = 0; i < v->count; i++) {
			Item *item = &v->items[i];
			int cx = 6 + (i % cols) * CELL_W;
			int cy = 4 + (i / cols) * CELL_H;
			int tw = name_width(item) + 6;

			if (tw > CELL_W - 2)
				tw = CELL_W - 2;
			item->icon_r = s8_rect(cx + (CELL_W - 32) / 2, cy + 2,
					       32, 32);
			item->name_r = s8_rect(cx + (CELL_W - tw) / 2, cy + 37,
					       tw, 13);
		}
		v->content_w = 6 + cols * CELL_W;
		v->content_h = 4 + rows * CELL_H + 4;
	}
	place_bars(v);
	s8_invalidate_all(v->win);
}

/* The item at a point in the contents, or -1. *on_name: it was the name
 * that was hit and not the picture. */
static int item_at(const View *v, int x, int y, int *on_name)
{
	int i;

	for (i = v->count - 1; i >= 0; i--) {
		const Item *item = &v->items[i];
		int name = s8_rect_has(item->name_r, x, y);

		if (name || s8_rect_has(item->icon_r, x, y)) {
			if (on_name)
				*on_name = name;
			return i;
		}
	}
	return -1;
}

static void redraw_item(View *v, const Item *item)
{
	s8_invalidate(v->win, s8_rect_inset(to_window(v, item->icon_r), -1,
					    -1));
	s8_invalidate(v->win, s8_rect_inset(to_window(v, item->name_r), -1,
					    -1));
}

/* ---- drawing ---- */

static void draw_item(View *v, S8Surface *s, int n)
{
	const S8Theme *t = s8_theme();
	const S8Font *font = s8_font_small();
	const Item *item = &v->items[n];
	S8Rect icon = to_window(v, item->icon_r);
	S8Rect name = to_window(v, item->name_r);
	const S8Icon *picture = v->mode == VIEW_LIST && !v->desktop ?
				item->small : item->icon;
	int lit = item->selected || n == v->target;
	int style = item->alias ? S8_ITALIC : 0;
	int ink = t->window_text;

	if (t->mono)
		s8_icon_mono(s, icon.x, icon.y, picture, lit);
	else if (lit)
		s8_icon_remap(s, icon.x, icon.y, picture, dark_table);
	else
		s8_icon(s, icon.x, icon.y, picture);
	if (n == v->renaming)
		return;			/* the name is in a field just now */
	if (lit) {
		s8_fill(s, name, t->select);
		ink = t->select_text;
	} else if (v->desktop) {
		/* On the desktop a name needs a ground to be read on. */
		s8_fill(s, name, t->window);
	}
	s8_text_fit(s, name.x + 3, name.y + 9, name.w - 5, font, item->name,
		    ink, style);
}

static void draw_list_row(View *v, S8Surface *s, int n)
{
	const S8Theme *t = s8_theme();
	const S8Font *font = s8_font_small();
	const Item *item = &v->items[n];
	S8Rect row = to_window(v, s8_rect(0, n * ROW_H, LIST_W, ROW_H));
	char text[64];
	int x = row.x + NAME_W + 12, baseline = row.y + 11;

	if (item->kind == K_FOLDER)
		strcpy(text, "\xE2\x80\x93");
	else
		format_size(item->size, text, sizeof(text));
	s8_text(s, x + SIZE_W - 8 - s8_text_width(font, text, 0), baseline,
		font, text, t->window_text, 0);
	x += SIZE_W;
	s8_text_fit(s, x, baseline, KIND_W - 6, font, kind_name(item),
		    t->window_text, 0);
	x += KIND_W;
	format_date(item->mtime, text, sizeof(text));
	s8_text_fit(s, x, baseline, DATE_W - 6, font, text, t->window_text, 0);
}

static void draw_header(View *v, S8Surface *s)
{
	const S8Theme *t = s8_theme();
	const S8Font *font = s8_font_small();
	char left[48], mid[64], right[64], size[32];
	long long total, avail;
	int w = v->win->w, baseline = 12;

	s8_draw_placard(s, t, s8_rect(0, 0, w, HEADER_H));
	snprintf(left, sizeof(left), "%d item%s", v->count,
		 v->count == 1 ? "" : "s");
	disk_space(v->path, &total, &avail);
	format_size(total - avail, size, sizeof(size));
	snprintf(mid, sizeof(mid), "%s in disk", size);
	format_size(avail, size, sizeof(size));
	snprintf(right, sizeof(right), "%s available", size);
	s8_text(s, 8, baseline, font, left, t->text, 0);
	if (w > 300)
		s8_text_center(s, 0, baseline, w, font, mid, t->text, 0);
	s8_text(s, w - 8 - s8_text_width(font, right, 0), baseline, font,
		right, t->text, 0);
}

static void draw_heads(View *v, S8Surface *s)
{
	static const struct {
		const char *label;
		int width;
	} columns[] = {
		{ "Name", NAME_W + 12 }, { "Size", SIZE_W },
		{ "Kind", KIND_W }, { "Date Modified", DATE_W + 400 },
	};
	const S8Theme *t = s8_theme();
	int x = -v->scroll_x;
	unsigned i;

	for (i = 0; i < sizeof(columns) / sizeof(columns[0]); i++) {
		s8_draw_header(s, t, s8_rect(x, HEADER_H, columns[i].width,
					     HEADS_H),
			       columns[i].label, i == 0 ? S8_CHECKED : 0);
		x += columns[i].width;
	}
}

static void draw_marquee(View *v, S8Surface *s)
{
	S8Rect r = to_window(v, v->marquee);
	int ink = s8_theme()->frame;

	if (s8_rect_empty(v->marquee))
		return;
	s8_fill_dither(s, s8_rect(r.x, r.y, r.w, 1), ink);
	s8_fill_dither(s, s8_rect(r.x, r.y + r.h - 1, r.w, 1), ink);
	s8_fill_dither(s, s8_rect(r.x, r.y, 1, r.h), ink);
	s8_fill_dither(s, s8_rect(r.x + r.w - 1, r.y, 1, r.h), ink);
}

static void view_draw(S8Window *w, S8Surface *s, S8Rect dirty)
{
	const S8Theme *t = s8_theme();
	View *v = w->user;
	S8Rect vp = viewport(v);
	S8Rect part = s8_rect_intersect(dirty, vp);
	int i;

	if (v->desktop) {
		s8_draw_desk(s, t, dirty);
	} else {
		if (dirty.y < HEADER_H)
			draw_header(v, s);
		if (v->mode == VIEW_LIST && dirty.y < HEADER_H + HEADS_H) {
			s8_clip(s, s8_rect_intersect(
				dirty, s8_rect(0, HEADER_H, w->w - 15,
					       HEADS_H)));
			draw_heads(v, s);
			s8_clip(s, dirty);
		}
		/* The corner the size box sits in, under what the server
		 * draws there. */
		s8_fill(s, s8_rect(w->w - 15, w->h - 15, 15, 15), t->face);
		s8_fill(s, part, t->window);
	}
	s8_clip(s, part);
	for (i = 0; i < v->count; i++) {
		const Item *item = &v->items[i];
		S8Rect box = s8_rect_union(to_window(v, item->icon_r),
					   to_window(v, item->name_r));

		if (v->mode == VIEW_LIST && !v->desktop)
			box = to_window(v, s8_rect(0, i * ROW_H, LIST_W,
						   ROW_H));
		if (s8_rect_empty(s8_rect_intersect(box, part)))
			continue;
		draw_item(v, s, i);
		if (v->mode == VIEW_LIST && !v->desktop)
			draw_list_row(v, s, i);
	}
	draw_marquee(v, s);
	s8_clip(s, dirty);
}

/* ---- the selection ---- */

int view_selection(View *v, Item **first)
{
	int i, n = 0;

	if (first)
		*first = 0;
	for (i = 0; v && i < v->count; i++) {
		if (!v->items[i].selected)
			continue;
		if (!n && first)
			*first = &v->items[i];
		n++;
	}
	return n;
}

static void select_item(View *v, int n, int on)
{
	if (v->items[n].selected == on)
		return;
	v->items[n].selected = on;
	redraw_item(v, &v->items[n]);
}

static void deselect_all(View *v)
{
	int i;

	for (i = 0; i < v->count; i++)
		select_item(v, i, 0);
}

static void select_only(View *v, int n)
{
	int i;

	for (i = 0; i < v->count; i++)
		select_item(v, i, i == n);
}

void view_select_all(View *v)
{
	int i;

	for (i = 0; i < v->count; i++)
		select_item(v, i, 1);
	menus_update();
}

/* Scrolls so that item n can be seen. */
static void reveal(View *v, int n)
{
	S8Rect vp = viewport(v);
	S8Rect box = s8_rect_union(v->items[n].icon_r, v->items[n].name_r);
	int y = v->scroll_y;

	if (v->desktop)
		return;
	if (box.y < y)
		y = box.y - 2;
	else if (box.y + box.h > y + vp.h)
		y = box.y + box.h + 2 - vp.h;
	if (y < 0)
		y = 0;
	if (y != v->scroll_y) {
		v->scroll_y = y;
		place_bars(v);
		s8_invalidate_all(v->win);
	}
}

void view_select_name(View *v, const char *name)
{
	int i;

	for (i = 0; i < v->count; i++) {
		if (strcmp(v->items[i].name, name))
			continue;
		select_only(v, i);
		reveal(v, i);
	}
	menus_update();
}

/* ---- renaming ---- */

void view_rename_begin(View *v, int n)
{
	Item *item = &v->items[n];
	S8Rect r = to_window(v, item->name_r);
	int w = r.w + 24;

	view_rename_end(v, 1);
	if (item->kind == K_VOLUME || item->kind == K_TRASH) {
		s8_beep();
		return;
	}
	if (w < 72)
		w = 72;
	/* Over the name: centered on it under an icon, from its start in
	 * a list. */
	if (v->mode == VIEW_LIST && !v->desktop)
		r = s8_rect(r.x - 1, r.y - 1, w, 16);
	else
		r = s8_rect(r.x + (r.w - w) / 2, r.y - 2, w, 16);
	if (r.x < 1)
		r.x = 1;
	v->edit = s8_edit(v->win, r, item->name, 63);
	if (!v->edit)
		return;
	v->edit->font = s8_font_small();
	v->edit->state |= S8_PLAIN_BOX;
	v->renaming = n;
	select_only(v, n);
	s8_focus(v->edit);
	s8_edit_select(v->edit, 0, -1);
	redraw_item(v, item);
	menus_update();
}

void view_rename_end(View *v, int keep)
{
	char name[80], old_path[PATH_ROOM], new_path[PATH_ROOM], err[200];
	Item *item;
	View *other;
	char *slash;

	if (v->renaming < 0)
		return;
	item = &v->items[v->renaming];
	snprintf(name, sizeof(name), "%s", v->edit->text);
	snprintf(old_path, sizeof(old_path), "%s", item->path);
	s8_control_free(v->edit);
	v->edit = 0;
	v->renaming = -1;
	redraw_item(v, item);
	if (!keep || !strcmp(name, item->name)) {
		menus_update();
		return;
	}
	if (file_rename(old_path, name, err)) {
		complain("The name could not be changed.", err);
		return;
	}
	/* A window open on a folder follows it to its new name. */
	snprintf(new_path, sizeof(new_path), "%s", old_path);
	slash = strrchr(new_path, '/');
	snprintf(slash + 1, sizeof(new_path) - (slash + 1 - new_path), "%s",
		 name);
	other = view_for(old_path);
	if (other) {
		snprintf(other->path, sizeof(other->path), "%s", new_path);
		s8_window_title(other->win, name);
	}
	view_reload(v);
	view_select_name(v, name);
}

/* ---- reading the folder again ---- */

/* Whether two readings of a folder show the same things. */
static int same_items(const Item *a, int na, const Item *b, int nb)
{
	int i;

	if (na != nb)
		return 0;
	for (i = 0; i < na; i++)
		if (strcmp(a[i].name, b[i].name) || a[i].kind != b[i].kind ||
		    a[i].alias != b[i].alias || a[i].size != b[i].size ||
		    a[i].mtime != b[i].mtime || a[i].icon != b[i].icon)
			return 0;
	return 1;
}

void view_reload(View *v)
{
	Item *old = v->items, *found;
	int old_count = v->count, count, i, j;

	/* The folder is read again, beside what was read before. */
	v->items = 0;
	v->count = 0;
	items_load(v);
	found = v->items;
	count = v->count;
	v->items = old;
	v->count = old_count;
	if (same_items(old, old_count, found, count)) {
		/* Nothing in it is different, so nothing is drawn again:
		 * on a slow machine a window full of icons is a good part
		 * of a second. The room left on the disk may have changed,
		 * and that is in the strip at the top. */
		v->items = found;
		v->count = count;
		items_free(v);
		v->items = old;
		v->count = old_count;
		if (!v->desktop)
			s8_invalidate(v->win,
				      s8_rect(0, 0, v->win->w, HEADER_H));
		return;
	}
	view_rename_end(v, 0);
	/* What was selected stays selected, by name. */
	for (i = 0; i < count; i++)
		for (j = 0; j < old_count; j++)
			if (old[j].selected &&
			    !strcmp(old[j].name, found[i].name))
				found[i].selected = 1;
	items_free(v);
	v->items = found;
	v->count = count;
	v->target = -1;
	layout(v);
	menus_update();
}

/* The Trash on the desktop is drawn full or empty. The desktop is read
 * again if that is no longer the right way round: only then, for all of
 * the desktop is a great deal to draw. */
static void trash_icon_check(void)
{
	int full = trash_count() > 0;
	int i;

	for (i = 0; desktop && i < desktop->count; i++) {
		const Item *item = &desktop->items[i];

		if (item->kind == K_TRASH &&
		    (item->icon == &s8_icon_trash_full) != full) {
			view_reload(desktop);
			return;
		}
	}
}

void view_reload_path(const char *dir)
{
	View *v = view_for(dir);

	if (v)
		view_reload(v);
	if (!strcmp(dir, trash_path))
		trash_icon_check();
}

void views_check(void)
{
	View *v, *next;
	struct stat st;

	for (v = views; v; v = next) {
		next = v->next;
		if (v->desktop || v->renaming >= 0)
			continue;
		if (stat(v->path, &st)) {
			view_close(v);		/* its folder is no more */
			continue;
		}
		/* A folder that something is being copied into has changed,
		 * but in no way that shows until the copy is there; and
		 * then it is read again anyway (copy.c). */
		if (st.st_mtime != v->stamp && !copy_into(v->path))
			view_reload(v);
	}
	trash_icon_check();
}

void view_set_mode(View *v, int mode)
{
	if (v->desktop || v->mode == mode)
		return;
	view_rename_end(v, 1);
	v->mode = mode;
	v->scroll_x = v->scroll_y = 0;
	layout(v);
	menus_update();
}

View *view_for(const char *path)
{
	View *v;

	for (v = views; v; v = v->next)
		if (!v->desktop && !strcmp(v->path, path))
			return v;
	return 0;
}

View *view_of(S8Window *w)
{
	View *v;

	for (v = views; v; v = v->next)
		if (v->win == w)
			return v;
	return 0;
}

View *view_front(void)
{
	View *v;

	for (v = views; v; v = v->next)
		if (!v->desktop && v->win->active)
			return v;
	return desktop;
}

/* ---- scrolling ---- */

static void scrolled(S8Control *c, int part)
{
	View *v = c->win->user;
	S8Rect vp = viewport(v);
	int vertical = c == v->vbar;
	int line = v->mode == VIEW_LIST ? ROW_H : 20;
	int page = (vertical ? vp.h : vp.w) - line;
	long value = c->value;

	view_rename_end(v, 1);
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
	if (vertical)
		v->scroll_y = c->value;
	else
		v->scroll_x = c->value;
	s8_invalidate(v->win, s8_rect(0, HEADER_H, v->win->w - 15,
				      v->win->h - 15 - HEADER_H));
}

/* ---- the mouse ---- */

static int touches(S8Rect a, S8Rect b)
{
	return !s8_rect_empty(s8_rect_intersect(a, b));
}

/* Dragging from empty space: a rectangle that selects what it touches. */
static void marquee(View *v, const S8Event *ev, int cx, int cy)
{
	S8Rect vp = viewport(v);
	int x = ev->x, y = ev->y, i;

	while (s8_track(v->win, &x, &y, -1)) {
		int px = x - vp.x + v->scroll_x, py = y - vp.y + v->scroll_y;
		S8Rect r = s8_rect(px < cx ? px : cx, py < cy ? py : cy,
				   (px < cx ? cx - px : px - cx) + 1,
				   (py < cy ? cy - py : py - cy) + 1);

		s8_invalidate(v->win, s8_rect_inset(to_window(v, v->marquee),
						    -1, -1));
		v->marquee = r;
		s8_invalidate(v->win, s8_rect_inset(to_window(v, r), -1, -1));
		for (i = 0; i < v->count; i++)
			select_item(v, i, touches(v->items[i].icon_r, r) ||
					  touches(v->items[i].name_r, r));
	}
	s8_invalidate(v->win, s8_rect_inset(to_window(v, v->marquee), -1, -1));
	v->marquee = s8_rect(0, 0, 0, 0);
}

/* Lights the folder under the pointer that a drag would go into. */
static void set_target(View *v, int n)
{
	View *other;

	for (other = views; other; other = other->next) {
		int want = other == v ? n : -1;

		if (other->target == want)
			continue;
		if (other->target >= 0)
			redraw_item(other, &other->items[other->target]);
		other->target = want;
		if (want >= 0)
			redraw_item(other, &other->items[want]);
	}
}

/* The item of v at a point in its window that things can be put into. */
static int container_at(View *v, int x, int y)
{
	S8Rect vp;
	int n;

	if (!v)
		return -1;
	vp = viewport(v);
	if (!s8_rect_has(vp, x, y))
		return -1;
	n = item_at(v, x - vp.x + v->scroll_x, y - vp.y + v->scroll_y, 0);
	if (n < 0 || !is_container(&v->items[n]) || v->items[n].selected)
		return -1;
	return n;
}

/* What was dragged out of from has been let go over to, at (x, y). */
static void drop(View *from, View *to, int x, int y, int mods)
{
	char dest[PATH_ROOM] = "", err[200] = "";
	char **paths;
	int n = container_at(to, x, y);
	int count = 0, failed = 0, into_trash = 0, i;

	if (!to)
		return;			/* let go over nothing of ours */
	if (n >= 0) {
		into_trash = to->items[n].kind == K_TRASH;
		snprintf(dest, sizeof(dest), "%s", to->items[n].path);
	} else if (!to->desktop) {
		snprintf(dest, sizeof(dest), "%s", to->path);
		into_trash = !strcmp(dest, trash_path);
	} else {
		return;			/* onto the bare desktop */
	}
	/* The list of what to move, before any window is read again. */
	paths = calloc(from->count + 1, sizeof(*paths));
	for (i = 0; paths && i < from->count; i++)
		if (from->items[i].selected &&
		    from->items[i].kind != K_VOLUME &&
		    from->items[i].kind != K_TRASH)
			paths[count++] = strdup(from->items[i].path);
	for (i = 0; i < count; i++) {
		int status = into_trash ?
			file_trash(paths[i], err) :
			file_move(paths[i], dest, mods & S8_MOD_OPTION, err);

		if (status && !failed++)
			complain("That could not be moved.", err);
		free(paths[i]);
	}
	free(paths);
	view_reload(from);
	if (to != from)
		view_reload(to);
	view_reload_path(dest);
}

/* Follows a drag of the selection until it is let go. */
static void drag_selection(View *v, int x, int y)
{
	S8Rect ghosts[2 * MAX_GHOSTS];
	S8Event ev;
	int n = 0, i;

	for (i = 0; i < v->count && n < 2 * MAX_GHOSTS; i++) {
		if (!v->items[i].selected)
			continue;
		ghosts[n++] = s8_rect_offset(to_window(v, v->items[i].icon_r),
					     -x, -y);
		ghosts[n++] = s8_rect_offset(to_window(v, v->items[i].name_r),
					     -x, -y);
	}
	s8_drag(v->win, ghosts, n);
	while (!s8_quitting()) {
		View *over;

		if (!s8_next_event(&ev, -1))
			continue;
		if (ev.type == S8_EV_MOUSE_UP)
			break;
		over = ev.window ? view_of(ev.window) : 0;
		if (ev.type == S8_EV_DRAG_OVER)
			set_target(over, container_at(over, ev.x, ev.y));
		else if (ev.type == S8_EV_DROP)
			drop(v, over, ev.x, ev.y, ev.mods);
		else
			s8_dispatch(&ev);
	}
	set_target(0, -1);
}

static void context_menu(View *v, const S8Event *ev)
{
	enum { OPEN = 1, INFO, DUPLICATE, TRASH, RENAME, NEW_FOLDER };
	S8Item with[] = {
		{ OPEN, "Open" },
		{ 0, "" },
		{ INFO, "Get Info" },
		{ DUPLICATE, "Duplicate" },
		{ RENAME, "Rename" },
		{ 0, "" },
		{ TRASH, "Move To Trash" },
	};
	S8Item without[] = {
		{ NEW_FOLDER, "New Folder" },
	};
	Item *first;
	int count = view_selection(v, &first);
	int choice, i;

	if (count)
		choice = s8_popup(v->win, ev->gx, ev->gy, with,
				  sizeof(with) / sizeof(with[0]));
	else if (!v->desktop)
		choice = s8_popup(v->win, ev->gx, ev->gy, without, 1);
	else
		return;
	switch (choice) {
	case OPEN:
		do_open(v);
		break;
	case INFO:
		view_selection(v, &first);
		if (first)
			info_open(first);
		break;
	case DUPLICATE:
		do_duplicate(v);
		break;
	case TRASH:
		do_trash(v);
		break;
	case RENAME:
		for (i = 0; i < v->count; i++) {
			if (v->items[i].selected) {
				view_rename_begin(v, i);
				break;
			}
		}
		break;
	case NEW_FOLDER:
		do_new_folder(v);
		break;
	}
}

static void click(View *v, S8Event *ev)
{
	S8Rect vp = viewport(v);
	int cx = ev->x - vp.x + v->scroll_x;
	int cy = ev->y - vp.y + v->scroll_y;
	int on_name = 0, was, n, x = ev->x, y = ev->y, moved = 0;

	if (!s8_rect_has(vp, ev->x, ev->y))
		return;
	view_rename_end(v, 1);
	n = item_at(v, cx, cy, &on_name);
	if (n < 0) {
		if (!(ev->mods & S8_MOD_SHIFT))
			deselect_all(v);
		menus_update();
		if (ev->mods & S8_MOD_CTRL)
			context_menu(v, ev);
		else
			marquee(v, ev, cx, cy);
		menus_update();
		return;
	}
	if (ev->clicks >= 2) {
		select_only(v, n);
		menus_update();
		open_item(v, &v->items[n]);
		return;
	}
	was = v->items[n].selected;
	if (ev->mods & S8_MOD_SHIFT)
		select_item(v, n, !was);
	else if (!was)
		select_only(v, n);
	menus_update();
	if (ev->mods & S8_MOD_CTRL) {
		context_menu(v, ev);
		return;
	}
	/* Held and moved, it is a drag; let go where it was, a click. */
	while (s8_track(v->win, &x, &y, -1)) {
		int dx = x - ev->x, dy = y - ev->y;

		if (dx > 3 || dx < -3 || dy > 3 || dy < -3) {
			moved = 1;
			break;
		}
	}
	if (moved) {
		if (view_selection(v, 0))
			drag_selection(v, x, y);
		return;
	}
	if (ev->mods & S8_MOD_SHIFT)
		return;
	/* A click on the name of the one thing selected is a wish to
	 * change the name. */
	if (was && on_name && view_selection(v, 0) == 1)
		view_rename_begin(v, n);
	else
		select_only(v, n);
	menus_update();
}

/* ---- the keyboard ---- */

static int selected_index(const View *v)
{
	int i;

	for (i = 0; i < v->count; i++)
		if (v->items[i].selected)
			return i;
	return -1;
}

static void move_selection(View *v, int key)
{
	S8Rect vp = viewport(v);
	int cols = v->mode == VIEW_LIST || v->desktop ? 1
						       : (vp.w - 8) / CELL_W;
	int at = selected_index(v), to;

	if (!v->count)
		return;
	if (cols < 1)
		cols = 1;
	if (at < 0) {
		to = 0;
	} else {
		to = at + (key == S8_KEY_LEFT ? -1 : key == S8_KEY_RIGHT ? 1 :
			   key == S8_KEY_UP ? -cols : cols);
		if (to < 0 || to >= v->count)
			return;
	}
	select_only(v, to);
	reveal(v, to);
	menus_update();
}

/* Typing the start of a name selects the first that begins with it, or
 * failing that the first that comes after it. */
static void type_select(View *v, unsigned ch)
{
	uint32_t now = ticks();
	int len = strlen(typed);
	int i, best = -1;

	if (now - typed_when > 1000 || len >= (int)sizeof(typed) - 2)
		len = 0;
	typed[len++] = ch;
	typed[len] = 0;
	typed_when = now;
	for (i = 0; i < v->count; i++) {
		if (strncasecmp(v->items[i].name, typed, len) >= 0) {
			best = i;
			break;
		}
	}
	if (best < 0)
		best = v->count - 1;
	if (best >= 0) {
		select_only(v, best);
		reveal(v, best);
		menus_update();
	}
}

static int key(View *v, const S8Event *ev)
{
	char parent[PATH_ROOM];
	char *slash;
	int at;

	if (v->renaming >= 0) {
		if (ev->key == S8_KEY_RETURN || ev->key == S8_KEY_ENTER ||
		    ev->key == S8_KEY_TAB)
			view_rename_end(v, 1);
		else if (ev->key == S8_KEY_ESCAPE)
			view_rename_end(v, 0);
		return 1;
	}
	switch (ev->key) {
	case S8_KEY_RETURN:
	case S8_KEY_ENTER:
		at = selected_index(v);
		if (at >= 0 && view_selection(v, 0) == 1)
			view_rename_begin(v, at);
		return 1;
	case S8_KEY_DOWN:
		if (ev->mods & S8_MOD_CMD) {
			do_open(v);
			return 1;
		}
		/* fall through */
	case S8_KEY_LEFT:
	case S8_KEY_RIGHT:
	case S8_KEY_UP:
		if (ev->key == S8_KEY_UP && (ev->mods & S8_MOD_CMD)) {
			/* Up a level: the folder this one is in. */
			if (v->desktop || !strcmp(v->path, s8_root()))
				return 1;
			snprintf(parent, sizeof(parent), "%s", v->path);
			slash = strrchr(parent, '/');
			if (slash) {
				/* What is in "/x" is in "/". */
				slash[slash == parent ? 1 : 0] = 0;
				view_open(parent, s8_rect(0, 0, 0, 0));
			}
			return 1;
		}
		move_selection(v, ev->key);
		return 1;
	case S8_KEY_TAB:
		at = selected_index(v);
		if (v->count) {
			at = (at + 1) % v->count;
			select_only(v, at);
			reveal(v, at);
			menus_update();
		}
		return 1;
	case S8_KEY_NONE:
		if (ev->ch >= ' ' && ev->ch < 0x7F &&
		    !(ev->mods & S8_MOD_CMD)) {
			type_select(v, ev->ch);
			return 1;
		}
		break;
	}
	return 0;
}

static int view_event(S8Window *w, S8Event *ev)
{
	View *v = w->user;

	switch (ev->type) {
	case S8_EV_MOUSE_DOWN:
		click(v, ev);
		return 1;
	case S8_EV_KEY:
		return key(v, ev);
	case S8_EV_CLOSE:
		view_close(v);
		return 1;
	case S8_EV_SIZED:
		view_rename_end(v, 1);
		layout(v);
		return 1;
	case S8_EV_IDLE:
		view_rename_end(v, 1);
		menus_update();
		return 1;
	case S8_EV_ACTIVE:
		menus_update();
		return 1;
	}
	return 0;
}

/* ---- opening and closing ---- */

static View *view_new(void)
{
	View *v = calloc(1, sizeof(*v));

	if (!v)
		return 0;
	v->renaming = -1;
	v->target = -1;
	v->next = views;
	views = v;
	return v;
}

void desktop_open(void)
{
	View *v = view_new();

	if (!v)
		return;
	v->desktop = 1;
	v->win = s8_window_new(S8_WIN_DESKTOP, 0, 0, 0, s8_screen_w(),
			       s8_screen_h(), "Desktop");
	if (!v->win)
		return;
	v->win->user = v;
	v->win->draw = view_draw;
	v->win->event = view_event;
	desktop = v;
	items_load(v);
	layout(v);
	s8_window_show(v->win, 1);
}

View *view_open(const char *path, S8Rect from)
{
	static int opened;
	char title[80];
	View *v = view_for(path);
	int small = s8_screen_w() < 600;
	int w = small ? 336 : 420, h = small ? 196 : 250;
	int x = (small ? 14 : 36) + 20 * (opened % 6);
	int y = S8_MENUBAR_H + S8_TITLE_H + (small ? 10 : 26) +
		20 * (opened % 6);

	if (v) {
		s8_window_front(v->win);
		return v;
	}
	v = view_new();
	if (!v)
		return 0;
	opened++;
	snprintf(v->path, sizeof(v->path), "%s", path);
	if (!strcmp(path, trash_path))
		strcpy(title, "Trash");
	else if (!strcmp(path, s8_root()))
		volume_name(path, title, sizeof(title));
	else
		snprintf(title, sizeof(title), "%s",
			 strrchr(path, '/') ? strrchr(path, '/') + 1 : path);
	v->win = s8_window_new(S8_WIN_DOCUMENT,
			       S8_WF_CLOSE | S8_WF_ZOOM | S8_WF_COLLAPSE |
			       S8_WF_GROW | S8_WF_CLICK_THROUGH,
			       x, y, w, h, title);
	if (!v->win) {
		views = v->next;
		free(v);
		return 0;
	}
	v->win->user = v;
	v->win->draw = view_draw;
	v->win->event = view_event;
	v->vbar = s8_scrollbar(v->win, s8_rect(0, 0, 16, 16), 1, scrolled);
	v->hbar = s8_scrollbar(v->win, s8_rect(0, 0, 16, 16), 0, scrolled);
	s8_window_limits(v->win, 220, 120, 0, 0);
	items_load(v);
	layout(v);
	if (!s8_rect_empty(from))
		s8_zoom(from, s8_rect(x - 1, y - S8_TITLE_H - 2, w + 2,
				      h + S8_TITLE_H + 3));
	s8_window_show(v->win, 1);
	return v;
}

void view_close(View *v)
{
	View **link;

	if (v->desktop)
		return;
	view_rename_end(v, 1);
	for (link = &views; *link; link = &(*link)->next) {
		if (*link == v) {
			*link = v->next;
			break;
		}
	}
	items_free(v);
	s8_window_free(v->win);
	free(v);
	menus_update();
}
