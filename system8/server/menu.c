/* SPDX-License-Identifier: GPL-2.0 */
/*
 * The menu bar and its menus.
 *
 * The bar belongs to the server. At its left end is the system's own menu,
 * under the Apple icon; then come the menus of whichever program is in front,
 * which it has described to us; at the right are the clock and the list of
 * programs that are running. We draw the menus, follow the mouse through
 * them, and tell the program which item was chosen.
 *
 * A menu opens while the button is held on its title and an item is chosen
 * by letting go over it, as on any Macintosh. A quick click on a title
 * instead leaves the menu open until the next click, as Copland promised.
 */
#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "server.h"

#define CHECK	"\xE2\x9C\x93"
#define CMD	"\xE2\x8C\x98"
#define DOTS	"\xE2\x80\xA6"
#define STICKY_MS	400	/* a press shorter than this is a click */
#define MAX_APPLE	24

enum { BAR_APPLE, BAR_MENU, BAR_CLOCK, BAR_APPS };
enum { NOTHING = -1, POPUP = -2 };

typedef struct {
	int kind;
	int index;		/* BAR_MENU: which of the program's menus */
	int x, w;
} BarEntry;

static BarEntry bar[32];
static int nbar;
static int show_date;
static int last_minute = -1;
static uint32_t flash_until;

static struct {
	int open;		/* a bar entry, POPUP, or NOTHING */
	S8Rect r;
	MenuItem *items;
	int nitems;
	int owned;		/* the items are ours to free */
	int hot;		/* the item under the pointer, or -1 */
	int sticky;		/* staying open with the button up */
	uint32_t opened;
	Client *client;		/* POPUP: who asked */
	int answered;
} cur = { .open = NOTHING, .hot = -1 };

static char apple_paths[MAX_APPLE][S8_PATH_MAX];
static Client *apps_listed[S8_APPS_MAX];

/* ---- what a program's menus are ---- */

static void free_items(MenuItem *items, int n)
{
	int i;

	for (i = 0; i < n; i++)
		free(items[i].text);
	free(items);
}

static void free_menus(Client *c)
{
	int i;

	for (i = 0; i < c->nmenus; i++) {
		free(c->menus[i].title);
		free_items(c->menus[i].items, c->menus[i].nitems);
	}
	free(c->menus);
	c->menus = 0;
	c->nmenus = 0;
}

void menu_client_free(Client *c)
{
	if (cur.open >= 0 && bar[cur.open].kind == BAR_MENU &&
	    c == active_client)
		menu_close();
	if (cur.open == POPUP && cur.client == c) {
		cur.answered = 1;
		menu_close();
	}
	free_menus(c);
}

static int get16(const char **p, const char *end, uint16_t *value)
{
	if (end - *p < 2)
		return -1;
	memcpy(value, *p, 2);
	*p += 2;
	return 0;
}

static char *get_text(const char **p, const char *end)
{
	const char *zero = memchr(*p, 0, end - *p);
	char *text;

	if (!zero)
		return 0;
	text = strdup(*p);
	*p = zero + 1;
	return text;
}

/* Reads count items from *p. Returns them, or 0 if they make no sense. */
static MenuItem *parse_items(const char **p, const char *end, int count)
{
	MenuItem *items = calloc(count ? count : 1, sizeof(*items));
	int i;

	if (!items)
		return 0;
	for (i = 0; i < count; i++) {
		if (get16(p, end, &items[i].id) ||
		    get16(p, end, &items[i].flags) ||
		    get16(p, end, &items[i].shortcut) ||
		    !(items[i].text = get_text(p, end))) {
			free_items(items, i);
			return 0;
		}
	}
	return items;
}

static void open_entry(int n);
static void damage_open(void);

void menu_client_set(Client *c, const char *data, int len, int count)
{
	const char *p = data, *end = data + len;
	int again = -1, hot = -1, sticky = 0, nfresh = 0, same, i;
	uint32_t opened = 0;
	Menu *fresh;

	if (count > 16)
		count = 16;
	fresh = calloc(count ? count : 1, sizeof(*fresh));
	if (!fresh)
		return;
	for (i = 0; i < count; i++) {
		Menu *m = &fresh[i];
		uint16_t n;

		if (get16(&p, end, &m->id) || get16(&p, end, &n) || n > 64 ||
		    !(m->title = get_text(&p, end)))
			break;
		m->items = parse_items(&p, end, n);
		if (!m->items) {
			free(m->title);
			break;
		}
		m->nitems = n;
		nfresh++;
	}
	/* With the titles they had, the bar is as it was, and need not be
	 * drawn again: mostly it is an item going gray that is new. */
	same = nfresh == c->nmenus;
	for (i = 0; same && i < nfresh; i++)
		same = !strcmp(fresh[i].title, c->menus[i].title);

	/* A program changes its menus whenever what they can do changes,
	 * which may be while one of them is open under the mouse. That
	 * menu is then shown again as it has become, not snatched away. */
	if (c == active_client && cur.open >= 0 &&
	    bar[cur.open].kind == BAR_MENU) {
		again = c->menus[bar[cur.open].index].id;
		hot = cur.hot;
		sticky = cur.sticky;
		opened = cur.opened;
		damage_open();
		cur.open = NOTHING;
		cur.items = 0;
		cur.nitems = 0;
		cur.hot = -1;
	}
	free_menus(c);
	c->menus = fresh;
	c->nmenus = nfresh;
	if (c != active_client)
		return;
	if (!same)
		menu_layout();
	for (i = 0; again >= 0 && i < nbar; i++) {
		if (bar[i].kind != BAR_MENU ||
		    c->menus[bar[i].index].id != again)
			continue;
		cur.sticky = sticky;
		open_entry(i);
		cur.opened = opened;
		if (hot >= 0 && hot < cur.nitems &&
		    !(cur.items[hot].flags &
		      (S8_MI_SEPARATOR | S8_MI_DISABLED)))
			cur.hot = hot;
		break;
	}
}

/* ---- the bar ---- */

static const char *front_name(void)
{
	return active_client && active_client->name[0] ? active_client->name
						       : "System 8";
}

static const char *clock_text(void)
{
	static char text[32];
	static const char *const days[] = { "Sun", "Mon", "Tue", "Wed",
					    "Thu", "Fri", "Sat" };
	static const char *const months[] = {
		"Jan", "Feb", "Mar", "Apr", "May", "Jun",
		"Jul", "Aug", "Sep", "Oct", "Nov", "Dec",
	};
	time_t now = time(0);
	struct tm *tm = localtime(&now);

	if (!tm)
		return "";
	last_minute = tm->tm_min;
	if (show_date)
		snprintf(text, sizeof(text), "%s, %s %d", days[tm->tm_wday],
			 months[tm->tm_mon], tm->tm_mday);
	else
		snprintf(text, sizeof(text), "%d:%02d %s",
			 tm->tm_hour % 12 ? tm->tm_hour % 12 : 12, tm->tm_min,
			 tm->tm_hour < 12 ? "AM" : "PM");
	return text;
}

void menu_layout(void)
{
	const S8Font *font = s8_font_system();
	int x = 8, i, apps_w, clock_w, left_end;

	/* A menu whose title is about to move is better closed. */
	if (cur.open >= 0)
		menu_close();
	nbar = 0;
	bar[nbar++] = (BarEntry){ BAR_APPLE, 0, x, 16 + 14 };
	x += 16 + 14;
	if (active_client) {
		for (i = 0; i < active_client->nmenus && nbar < 28; i++) {
			int w = s8_text_width(font,
					      active_client->menus[i].title,
					      0) + 16;

			bar[nbar++] = (BarEntry){ BAR_MENU, i, x, w };
			x += w;
		}
	}
	left_end = x;
	/* From the right: the programs, then the clock; with their names
	 * only where there is room for them. */
	apps_w = 16 + 5 + s8_text_width(font, front_name(), 0) + 14;
	if (screen.w - 6 - apps_w < left_end + 70)
		apps_w = 16 + 14;
	x = screen.w - 6 - apps_w;
	if (x >= left_end)
		bar[nbar++] = (BarEntry){ BAR_APPS, 0, x, apps_w };
	clock_w = s8_text_width(font, "00:00 PM", 0) + 14;
	if (x - clock_w >= left_end + 4)
		bar[nbar++] = (BarEntry){ BAR_CLOCK, 0, x - clock_w, clock_w };
	wm_damage(s8_rect(0, 0, screen.w, S8_MENUBAR_H));
}

static int entry_at(int x)
{
	int i;

	for (i = 0; i < nbar; i++)
		if (x >= bar[i].x && x < bar[i].x + bar[i].w)
			return i;
	return NOTHING;
}

static const S8Icon *front_icon(void)
{
	char name[S8_NAME_MAX + 8];
	const S8Icon *icon = 0;

	if (active_client && active_client->icon[0]) {
		snprintf(name, sizeof(name), "%s_small", active_client->icon);
		icon = s8_icon_named(name);
	}
	return icon ? icon : &s8_icon_app_small;
}

static void draw_bar(void)
{
	const S8Theme *t = &theme;
	const S8Font *font = s8_font_system();
	S8Rect r = s8_rect(0, 0, screen.w, S8_MENUBAR_H);
	int baseline = 13, i;

	s8_fill(&screen, r, t->menu);
	if (!t->mono) {
		s8_hline(&screen, 0, 0, screen.w, t->light);
		s8_hline(&screen, 0, S8_MENUBAR_H - 2, screen.w, t->shadow);
	}
	s8_hline(&screen, 0, S8_MENUBAR_H - 1, screen.w, t->frame);
	if (flash_until) {
		s8_fill(&screen, s8_rect(0, 0, screen.w, S8_MENUBAR_H - 1),
			t->menu_sel);
		return;
	}
	for (i = 0; i < nbar; i++) {
		const BarEntry *e = &bar[i];
		int hot = cur.open == i;
		int ink = hot ? t->menu_sel_text : t->menu_text;
		const S8Icon *icon;

		if (hot)
			s8_fill(&screen, s8_rect(e->x, 1, e->w,
						 S8_MENUBAR_H - 2),
				t->menu_sel);
		switch (e->kind) {
		case BAR_APPLE: {
			int ix, iy;

			icon = &s8_icon_apple_menu;
			ix = e->x + (e->w - icon->w) / 2;
			iy = (S8_MENUBAR_H - 1 - icon->h) / 2;
			if (t->mono)
				s8_icon_shape(&screen, ix, iy, icon, ink);
			else
				s8_icon(&screen, ix, iy, icon);
			break;
		}
		case BAR_MENU:
			s8_text(&screen, e->x + 8, baseline, font,
				active_client->menus[e->index].title, ink, 0);
			break;
		case BAR_CLOCK:
			s8_text(&screen, e->x + 7, baseline, font, clock_text(),
				ink, 0);
			break;
		case BAR_APPS:
			icon = front_icon();
			if (hot && t->mono) {
				/*
				 * In black and white the icon turns inside
				 * out along with its title.
				 */
				S8Rect box = s8_rect(e->x + 7, 2, icon->w,
						     icon->h);

				s8_fill(&screen, box, t->menu);
				s8_icon(&screen, box.x, box.y, icon);
				s8_swap_colors(&screen, box, t->menu,
					       t->menu_sel);
			} else {
				s8_icon(&screen, e->x + 7, 2, icon);
			}
			if (e->w > 16 + 14)
				s8_text(&screen, e->x + 7 + 16 + 5, baseline,
					font, front_name(), ink, 0);
			break;
		}
	}
}

/* ---- an open menu ---- */

static int item_height(const MenuItem *item)
{
	return (item->flags & S8_MI_SEPARATOR) ? S8_SEP_H : S8_ITEM_H;
}

static S8Rect item_rect(int n)
{
	int y = cur.r.y + 2, i;

	for (i = 0; i < n; i++)
		y += item_height(&cur.items[i]);
	return s8_rect(cur.r.x + 1, y, cur.r.w - 2, item_height(&cur.items[n]));
}

static int item_at(int x, int y)
{
	int i;

	if (!s8_rect_has(cur.r, x, y))
		return -1;
	for (i = 0; i < cur.nitems; i++) {
		if (!s8_rect_has(item_rect(i), x, y))
			continue;
		if (cur.items[i].flags & (S8_MI_SEPARATOR | S8_MI_DISABLED))
			return -1;
		return i;
	}
	return -1;
}

static void draw_item(int n)
{
	const S8Theme *t = &theme;
	const S8Font *font = s8_font_system();
	const MenuItem *item = &cur.items[n];
	S8Rect r = item_rect(n);
	int hot = n == cur.hot;
	int ink = hot ? t->menu_sel_text :
		  (item->flags & S8_MI_DISABLED) ? t->menu_dim : t->menu_text;
	int style = (item->flags & S8_MI_BOLD) ? S8_BOLD : 0;
	int baseline = r.y + 12;

	if (item->flags & S8_MI_SEPARATOR) {
		s8_draw_separator(&screen, t, r.x, r.y + S8_SEP_H / 2 - 1, r.w);
		return;
	}
	if (hot)
		s8_fill(&screen, r, t->menu_sel);
	if (item->flags & S8_MI_CHECKED)
		s8_text(&screen, r.x + 4, baseline, font, CHECK, ink, 0);
	s8_text(&screen, r.x + 17, baseline, font, item->text, ink, style);
	if (item->shortcut) {
		char key[12] = CMD;
		int w;

		/* The Delete key has no letter: it gets its sign. */
		if (item->shortcut == 8) {
			strcpy(key + 3, "\xE2\x8C\xAB");
		} else {
			key[3] = (char)item->shortcut;
			key[4] = 0;
		}
		w = s8_text_width(font, key, 0);
		s8_text(&screen, r.x + r.w - 9 - w, baseline, font, key, ink, 0);
	}
}

static void draw_open(void)
{
	const S8Theme *t = &theme;
	S8Rect r = cur.r;
	int i;

	s8_fill(&screen, r, t->menu);
	s8_frame(&screen, r, t->frame);
	s8_vline(&screen, r.x + r.w, r.y + 2, r.h - 1, t->drop);
	s8_hline(&screen, r.x + 2, r.y + r.h, r.w - 1, t->drop);
	if (!t->mono)
		s8_bevel(&screen, s8_rect_inset(r, 1, 1), t->light, t->shadow);
	for (i = 0; i < cur.nitems; i++)
		draw_item(i);
}

void menu_draw(S8Rect clip)
{
	if (clip.y < S8_MENUBAR_H)
		draw_bar();
	if (cur.open != NOTHING)
		draw_open();
}

int menu_is_open(void)
{
	return cur.open != NOTHING;
}

S8Rect menu_open_rect(void)
{
	return cur.open == NOTHING ? s8_rect(0, 0, 0, 0) : cur.r;
}

static void damage_open(void)
{
	wm_damage(s8_rect(cur.r.x, cur.r.y, cur.r.w + 1, cur.r.h + 1));
	if (cur.open >= 0)
		wm_damage(s8_rect(bar[cur.open].x, 0, bar[cur.open].w,
				  S8_MENUBAR_H));
}

void menu_close(void)
{
	if (cur.open == NOTHING)
		return;
	damage_open();
	if (cur.open == POPUP && !cur.answered && cur.client) {
		S8MenuPick m = { { S8_S_MENU, sizeof(m) }, S8_MENU_POPUP, 0 };

		client_send(cur.client, &m);
	}
	if (cur.owned)
		free_items(cur.items, cur.nitems);
	cur.items = 0;
	cur.nitems = 0;
	cur.owned = 0;
	cur.open = NOTHING;
	cur.hot = -1;
	cur.sticky = 0;
	cur.client = 0;
}

/* Sizes the menu for its items and puts its corner at (x, y), or as near
 * as leaves all of it on the screen. */
static void place_open(int x, int y, int min_w)
{
	const S8Font *font = s8_font_system();
	int w = min_w, h = 4, i;

	for (i = 0; i < cur.nitems; i++) {
		const MenuItem *item = &cur.items[i];
		int style = (item->flags & S8_MI_BOLD) ? S8_BOLD : 0;
		int need = 17 + s8_text_width(font, item->text, style) + 14;

		if (item->shortcut)
			need += 34;
		if (need > w)
			w = need;
		h += item_height(item);
	}
	if (x + w + 2 > screen.w)
		x = screen.w - w - 2;
	if (x < 0)
		x = 0;
	if (y + h + 2 > screen.h)
		y = screen.h - h - 2;
	if (y < S8_MENUBAR_H - 1)
		y = S8_MENUBAR_H - 1;
	cur.r = s8_rect(x, y, w, h);
	cur.hot = -1;
	cur.opened = now_ms();
	cur.answered = 0;
	damage_open();
}

static MenuItem make_item(int id, const char *text, int flags)
{
	MenuItem item = { id, flags, 0, strdup(text ? text : "") };

	return item;
}

static int by_name(const void *a, const void *b)
{
	return strcasecmp((const char *)a, (const char *)b);
}

/* The system's own menu: about the computer, then whatever is in the
 * System Folder's "Apple Menu Items". */
static void build_apple(void)
{
	char dir[S8_PATH_MAX];
	char names[MAX_APPLE][S8_NAME_MAX * 2];
	struct dirent *entry;
	DIR *d;
	int n = 0, i;

	snprintf(dir, sizeof(dir), "%s/System Folder/Apple Menu Items",
		 root_prefix());
	d = opendir(dir);
	while (d && (entry = readdir(d)) && n < MAX_APPLE) {
		if (entry->d_name[0] == '.' ||
		    strlen(entry->d_name) >= sizeof(names[0]))
			continue;
		strcpy(names[n++], entry->d_name);
	}
	if (d)
		closedir(d);
	qsort(names, n, sizeof(names[0]), by_name);
	cur.items = calloc(n + 2, sizeof(*cur.items));
	cur.owned = 1;
	cur.items[0] = make_item(1, "About This Computer" DOTS, 0);
	cur.nitems = 1;
	if (n)
		cur.items[cur.nitems++] = make_item(0, "", S8_MI_SEPARATOR);
	for (i = 0; i < n; i++) {
		snprintf(apple_paths[i], sizeof(apple_paths[i]), "%s/%s", dir,
			 names[i]);
		cur.items[cur.nitems++] = make_item(100 + i, names[i], 0);
	}
}

static void build_apps(void)
{
	Client *c;
	int n = 0;

	cur.items = calloc(S8_APPS_MAX, sizeof(*cur.items));
	cur.owned = 1;
	cur.nitems = 0;
	for (c = clients; c && n < S8_APPS_MAX; c = c->next) {
		if (!c->said_hello || (c->flags & S8_APP_HIDDEN))
			continue;
		apps_listed[n] = c;
		cur.items[cur.nitems++] = make_item(
			1 + n, c->name, c == active_client ? S8_MI_CHECKED : 0);
		n++;
	}
}

static void open_entry(int n)
{
	const BarEntry *e = &bar[n];
	int sticky = cur.sticky;

	menu_close();
	cur.open = n;
	cur.sticky = sticky;
	switch (e->kind) {
	case BAR_APPLE:
		build_apple();
		break;
	case BAR_APPS:
		build_apps();
		break;
	case BAR_MENU:
		cur.items = active_client->menus[e->index].items;
		cur.nitems = active_client->menus[e->index].nitems;
		cur.owned = 0;
		break;
	}
	place_open(e->kind == BAR_APPS ? screen.w : e->x, S8_MENUBAR_H - 1,
		   e->w + 24);
}

/* Shows the choice by blinking it, as menus do, then acts on it. */
static void pick(int n)
{
	int open = cur.open, kind = open >= 0 ? bar[open].kind : -1;
	int index = open >= 0 ? bar[open].index : 0;
	int id = cur.items[n].id;
	Client *who = cur.client;
	int i;

	for (i = 0; i < 4; i++) {
		cur.hot = (i & 1) ? n : -1;
		wm_damage(item_rect(n));
		wm_paint();
		screen_flush();
		usleep(45000);
	}
	cur.answered = 1;
	menu_close();
	if (open == POPUP) {
		S8MenuPick m = { { S8_S_MENU, sizeof(m) }, S8_MENU_POPUP, id };

		if (who)
			client_send(who, &m);
	} else if (kind == BAR_MENU && active_client) {
		S8MenuPick m = { { S8_S_MENU, sizeof(m) },
				 active_client->menus[index].id, id };

		client_send(active_client, &m);
	} else if (kind == BAR_APPLE) {
		if (id == 1) {
			S8AppEvent m = { { S8_S_APP, sizeof(m) }, S8_AE_ABOUT };
			Client *finder = client_finder();

			if (finder) {
				wm_client_front(finder);
				client_send(finder, &m);
			}
		} else if (id >= 100 && id < 100 + MAX_APPLE) {
			launch(apple_paths[id - 100], "");
		}
	} else if (kind == BAR_APPS) {
		Client *c;

		/* It may have quit while the menu was open. */
		for (c = clients; c; c = c->next)
			if (c == apps_listed[id - 1])
				wm_client_front(c);
	}
}

static void set_hot(int n)
{
	if (n == cur.hot)
		return;
	if (cur.hot >= 0)
		wm_damage(item_rect(cur.hot));
	cur.hot = n;
	if (n >= 0)
		wm_damage(item_rect(n));
}

int menu_mouse_down(int x, int y)
{
	int e;

	if (cur.open != NOTHING) {
		/* A menu left open by a click: this click answers it. */
		if (s8_rect_has(cur.r, x, y)) {
			set_hot(item_at(x, y));
			return 1;
		}
		e = y < S8_MENUBAR_H ? entry_at(x) : NOTHING;
		if (e >= 0 && e != cur.open && bar[e].kind != BAR_CLOCK &&
		    cur.open != POPUP) {
			open_entry(e);
			cur.sticky = 0;
			return 1;
		}
		menu_close();
		return 1;
	}
	if (y >= S8_MENUBAR_H)
		return 0;
	e = entry_at(x);
	if (e < 0)
		return 1;
	if (bar[e].kind == BAR_CLOCK) {
		show_date = !show_date;
		wm_damage(s8_rect(bar[e].x, 0, bar[e].w, S8_MENUBAR_H));
		return 1;
	}
	cur.sticky = 0;
	open_entry(e);
	return 1;
}

void menu_mouse_moved(int x, int y)
{
	if (cur.open == NOTHING)
		return;
	if (y < S8_MENUBAR_H && cur.open != POPUP) {
		int e = entry_at(x);

		if (e >= 0 && e != cur.open && bar[e].kind != BAR_CLOCK)
			open_entry(e);
		set_hot(-1);
		return;
	}
	set_hot(item_at(x, y));
}

void menu_mouse_up(int x, int y)
{
	if (cur.open == NOTHING)
		return;
	if (cur.hot >= 0) {
		pick(cur.hot);
		return;
	}
	/* Let go without choosing. If that was a quick click on the title,
	 * the menu stays; otherwise it was a change of mind. */
	if (!cur.sticky && now_ms() - cur.opened < STICKY_MS &&
	    !s8_rect_has(cur.r, x, y)) {
		cur.sticky = 1;
		return;
	}
	if (cur.sticky && s8_rect_has(cur.r, x, y))
		return;		/* on a dividing line or a dimmed item */
	menu_close();
}

int menu_shortcut(unsigned ch, int mods)
{
	Client *c = active_client;
	int i, j;

	if (!c || ch > 0x7E)
		return 0;
	ch = toupper((int)ch);
	for (i = 0; i < c->nmenus; i++) {
		const Menu *m = &c->menus[i];

		for (j = 0; j < m->nitems; j++) {
			S8MenuPick pick_msg = { { S8_S_MENU, sizeof(pick_msg) },
						m->id, m->items[j].id };
			int e;

			if (m->items[j].shortcut != ch ||
			    (m->items[j].flags & S8_MI_SEPARATOR))
				continue;
			if (m->items[j].flags & S8_MI_DISABLED) {
				wm_beep();
				return 1;
			}
			/* The menu's title lights up for a moment. */
			for (e = 0; e < nbar; e++) {
				if (bar[e].kind != BAR_MENU ||
				    bar[e].index != i)
					continue;
				s8_fill(&screen, s8_rect(bar[e].x, 1, bar[e].w,
							 S8_MENUBAR_H - 2),
					theme.menu_sel);
				s8_text(&screen, bar[e].x + 8, 13,
					s8_font_system(), m->title,
					theme.menu_sel_text, 0);
				screen_dirty(s8_rect(bar[e].x, 0, bar[e].w,
						     S8_MENUBAR_H));
				screen_flush();
				usleep(60000);
				wm_damage(s8_rect(bar[e].x, 0, bar[e].w,
						  S8_MENUBAR_H));
			}
			client_send(c, &pick_msg);
			return 1;
		}
	}
	return 0;
}

void menu_popup(Client *c, const S8Popup *m, const char *data, int len)
{
	const char *p = data;
	MenuItem *items;

	if (m->count < 1 || m->count > 64)
		return;
	items = parse_items(&p, data + len, m->count);
	if (!items)
		return;
	menu_close();
	cur.open = POPUP;
	cur.items = items;
	cur.nitems = m->count;
	cur.owned = 1;
	cur.client = c;
	cur.sticky = !mouse_down;
	place_open(m->x, m->y, 60);
}

/* ---- the clock, and the flash that stands in for a beep ---- */

void menu_flash_bar(void)
{
	flash_until = now_ms() + 90;
	if (!flash_until)
		flash_until = 1;
	wm_damage(s8_rect(0, 0, screen.w, S8_MENUBAR_H));
}

void menu_tick(uint32_t now)
{
	time_t t = time(0);
	struct tm *tm = localtime(&t);

	if (flash_until && (int32_t)(now - flash_until) >= 0) {
		flash_until = 0;
		wm_damage(s8_rect(0, 0, screen.w, S8_MENUBAR_H));
	}
	if (tm && tm->tm_min != last_minute) {
		int i;

		last_minute = tm->tm_min;
		for (i = 0; i < nbar; i++)
			if (bar[i].kind == BAR_CLOCK)
				wm_damage(s8_rect(bar[i].x, 0, bar[i].w,
						  S8_MENUBAR_H));
	}
}

int menu_next_tick(uint32_t now)
{
	time_t t = time(0);
	int wait = (60 - (int)(t % 60)) * 1000;

	if (flash_until) {
		int left = (int32_t)(flash_until - now);

		return left > 0 ? left : 0;
	}
	return wait;
}

int menu_list(char *out, int room)
{
	int used = 0, i;

	for (i = 0; i < nbar && used < room - 120; i++) {
		const BarEntry *e = &bar[i];
		const char *name = e->kind == BAR_APPLE ? "(system)" :
				   e->kind == BAR_CLOCK ? "(clock)" :
				   e->kind == BAR_APPS ? "(programs)" :
				   active_client->menus[e->index].title;

		used += snprintf(out + used, room - used,
				 "menu\tat=%d,%d\tsize=%dx%d\topen=%d\t"
				 "title=%s\n",
				 e->x, 0, e->w, S8_MENUBAR_H, cur.open == i,
				 name);
	}
	for (i = 0; cur.open != NOTHING && i < cur.nitems &&
	     used < room - 120; i++) {
		S8Rect r = item_rect(i);

		used += snprintf(out + used, room - used,
				 "item\tat=%d,%d\tsize=%dx%d\tdim=%d\t"
				 "checked=%d\ttext=%s\n", r.x, r.y, r.w, r.h,
				 !!(cur.items[i].flags & S8_MI_DISABLED),
				 !!(cur.items[i].flags & S8_MI_CHECKED),
				 (cur.items[i].flags & S8_MI_SEPARATOR) ?
				 "-" : cur.items[i].text);
	}
	return used;
}
