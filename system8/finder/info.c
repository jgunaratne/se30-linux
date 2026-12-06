/* SPDX-License-Identifier: GPL-2.0 */
/* About This Computer, and the Get Info window. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/utsname.h>

#include "finder.h"
#include "s8/macbin.h"

#define ABOUT_W		368
#define ROWS_Y		84
#define ROW_H		18
#define MAX_ROWS	(S8_APPS_MAX + 1)

static S8Window *about;
static struct {
	char name[S8_NAME_MAX];
	const S8Icon *icon;
	long kb;
} rows[MAX_ROWS];
static int nrows;
static long total_kb, free_kb;
static char machine[96];

/* 1234567 as "1,234,567K". */
static void with_commas(long value, char *out, int room)
{
	char digits[24];
	int len = snprintf(digits, sizeof(digits), "%ld", value);
	int i, n = 0;

	for (i = 0; i < len && n < room - 3; i++) {
		out[n++] = digits[i];
		if ((len - i - 1) % 3 == 0 && i < len - 1)
			out[n++] = ',';
	}
	out[n++] = 'K';
	out[n] = 0;
}

static long meminfo(const char *key)
{
	char line[128];
	FILE *f = fopen("/proc/meminfo", "r");
	long value = 0;
	int len = strlen(key);

	while (f && fgets(line, sizeof(line), f)) {
		if (!strncmp(line, key, len) && line[len] == ':') {
			value = atol(line + len + 1);
			break;
		}
	}
	if (f)
		fclose(f);
	return value;
}

/* The memory a program has in use, in K. */
static long resident_kb(int pid)
{
	char path[40];
	long size = 0, resident = 0;
	FILE *f;

	snprintf(path, sizeof(path), "/proc/%d/statm", pid);
	f = fopen(path, "r");
	if (!f)
		return 0;
	if (fscanf(f, "%ld %ld", &size, &resident) != 2)
		resident = 0;
	fclose(f);
	return resident * (sysconf(_SC_PAGESIZE) / 1024);
}

static void measure(void)
{
	char small[S8_NAME_MAX + 8];
	S8Apps apps;
	long used, sum = 0;
	int i;

	total_kb = meminfo("MemTotal");
	free_kb = meminfo("MemAvailable");
	if (!free_kb)
		free_kb = meminfo("MemFree");
	s8_apps(&apps);
	nrows = 1;
	for (i = 0; i < apps.count && nrows < MAX_ROWS; i++) {
		const S8Icon *icon;

		apps.apps[i].name[S8_NAME_MAX - 1] = 0;
		apps.apps[i].icon[S8_NAME_MAX - 1] = 0;
		snprintf(small, sizeof(small), "%s_small", apps.apps[i].icon);
		icon = s8_icon_named(small);
		strcpy(rows[nrows].name, apps.apps[i].name);
		rows[nrows].icon = icon ? icon : &s8_icon_app_small;
		rows[nrows].kb = resident_kb(apps.apps[i].pid);
		sum += rows[nrows].kb;
		nrows++;
	}
	/* Everything else that is in use is the system's. */
	used = total_kb - free_kb - sum;
	strcpy(rows[0].name, "System Software");
	rows[0].icon = &s8_icon_finder_small;
	rows[0].kb = used > 0 ? used : 0;
}

static void about_draw(S8Window *w, S8Surface *s, S8Rect dirty)
{
	const S8Theme *t = s8_theme();
	const S8Font *font = s8_font_system(), *small = s8_font_small();
	char text[64];
	long most = 1;
	int i, x = 196, half = w->w / 2;

	s8_fill(s, dirty, t->face);
	if (t->mono)
		s8_icon_mono(s, 16, 10, &s8_icon_mac_se30, 0);
	else
		s8_icon(s, 16, 10, &s8_icon_mac_se30);
	s8_text(s, 68, 22, font, "System 8 (Copland)", t->text, 0);
	s8_text(s, 68, 36, small, "Mackerel Linux for 68k Macintosh", t->text,
		0);
	s8_text_fit(s, 68, 48, w->w - 78, small, machine, t->text, 0);
	/* How much memory there is, and how much of it is free. */
	with_commas(total_kb, text, sizeof(text));
	s8_text(s, 12, 68, small, "Built-in Memory:", t->text, S8_BOLD);
	s8_text(s, half - 10 - s8_text_width(small, text, 0), 68, small, text,
		t->text, 0);
	with_commas(free_kb, text, sizeof(text));
	s8_text(s, half + 6, 68, small, "Largest Unused Block:", t->text,
		S8_BOLD);
	s8_text(s, w->w - 12 - s8_text_width(small, text, 0), 68, small, text,
		t->text, 0);
	s8_draw_separator(s, t, 8, ROWS_Y - 8, w->w - 16);
	for (i = 0; i < nrows; i++)
		if (rows[i].kb > most)
			most = rows[i].kb;
	for (i = 0; i < nrows; i++) {
		int y = ROWS_Y + i * ROW_H;

		if (t->mono)
			s8_icon_mono(s, 12, y, rows[i].icon, 0);
		else
			s8_icon(s, 12, y, rows[i].icon);
		s8_text_fit(s, 34, y + 11, 108, small, rows[i].name, t->text,
			    0);
		with_commas(rows[i].kb, text, sizeof(text));
		s8_text(s, 186 - s8_text_width(small, text, 0), y + 11, small,
			text, t->text, 0);
		s8_draw_progress(s, t, s8_rect(x, y + 2, w->w - x - 12, 11),
				 rows[i].kb, most);
	}
}

static int about_event(S8Window *w, S8Event *ev)
{
	if (ev->type == S8_EV_ACTIVE || ev->type == S8_EV_IDLE)
		menus_update();		/* Close Window applies, or does not */
	if (ev->type != S8_EV_CLOSE)
		return 0;
	s8_window_free(w);
	about = 0;
	menus_update();
	return 1;
}

void about_open(void)
{
	struct utsname u;

	if (about) {
		s8_window_front(about);
		return;
	}
	if (!uname(&u))
		snprintf(machine, sizeof(machine), "%s %s (%s)", u.sysname,
			 u.release, u.machine);
	measure();
	about = s8_window_new(S8_WIN_DOCUMENT, S8_WF_CLOSE | S8_WF_COLLAPSE,
			      S8_POS_AUTO, S8_POS_AUTO, ABOUT_W,
			      ROWS_Y + nrows * ROW_H + 8,
			      "About This Computer");
	if (!about)
		return;
	about->draw = about_draw;
	about->event = about_event;
	s8_window_show(about, 1);
}

void info_tick(void)
{
	if (!about)
		return;
	measure();
	s8_window_resize(about, ABOUT_W, ROWS_Y + nrows * ROW_H + 8);
	s8_invalidate_all(about);
}

/* ---- Get Info ---- */

typedef struct {
	const S8Icon *icon;
	S8MacIcon custom_icon;
	char name[80];
	char label[6][16];
	char value[6][200];
	int lines;
} Info;

/* A path the way a Macintosh says it: "Macintosh HD:Documents:". */
static void mac_path(const char *path, char *out, int room)
{
	const char *root = s8_root();
	int root_len = strcmp(root, "/") ? strlen(root) : 0;
	int n;
	char *p;

	volume_name(root, out, room);
	n = strlen(out);
	if (strncmp(path, root, root_len))
		root_len = 0;
	snprintf(out + n, room - n, ":%s", path + root_len +
		 (path[root_len] == '/' ? 1 : 0));
	for (p = out + n; *p; p++)
		if (*p == '/')
			*p = ':';
	/* Up to the folder it is in, not the thing itself. */
	p = strrchr(out, ':');
	if (p)
		p[1] = 0;
}

static void add_line(Info *info, const char *label, const char *value)
{
	snprintf(info->label[info->lines], sizeof(info->label[0]), "%s", label);
	snprintf(info->value[info->lines], sizeof(info->value[0]), "%s", value);
	info->lines++;
}

static void info_draw(S8Window *w, S8Surface *s, S8Rect dirty)
{
	const S8Theme *t = s8_theme();
	const S8Font *small = s8_font_small();
	Info *info = w->user;
	int i;

	s8_fill(s, dirty, t->face);
	if (t->mono)
		s8_icon_mono(s, 14, 12, info->icon, 0);
	else
		s8_icon(s, 14, 12, info->icon);
	s8_text_fit(s, 58, 30, w->w - 70, s8_font_system(), info->name,
		    t->text, 0);
	s8_draw_separator(s, t, 8, 52, w->w - 16);
	for (i = 0; i < info->lines; i++) {
		int y = 72 + i * 16;
		int lw = s8_text_width(small, info->label[i], S8_BOLD);

		s8_text(s, 76 - lw, y, small, info->label[i], t->text, S8_BOLD);
		s8_text_fit(s, 82, y, w->w - 92, small, info->value[i],
			    t->text, 0);
	}
}

static int info_event(S8Window *w, S8Event *ev)
{
	if (ev->type == S8_EV_ACTIVE || ev->type == S8_EV_IDLE)
		menus_update();
	if (ev->type != S8_EV_CLOSE)
		return 0;
	free(w->user);
	s8_window_free(w);
	menus_update();
	return 1;
}

void info_open(const Item *item)
{
	char title[S8_TITLE_MAX], text[200], size[40], more[40];
	Info *info = calloc(1, sizeof(*info));
	long long bytes, total, avail;
	S8Window *w;
	int count = 0;

	if (!info)
		return;
	if (item->mac_icon) {
		info->custom_icon = *item->mac_icon;
		s8_mac_icon_rebind(&info->custom_icon);
		info->icon = &info->custom_icon.large;
	} else {
		info->icon = item->icon;
	}
	snprintf(info->name, sizeof(info->name), "%s", item->name);
	add_line(info, "Kind:", kind_name(item));
	if (item->kind == K_VOLUME) {
		disk_space(item->path, &total, &avail);
		format_size(total, size, sizeof(size));
		format_size(avail, more, sizeof(more));
		snprintf(text, sizeof(text), "%s, %s available", size, more);
		add_line(info, "Capacity:", text);
		add_line(info, "Where:", item->path);
	} else {
		bytes = tree_size(item->path, &count);
		format_size(bytes, size, sizeof(size));
		if (is_container(item))
			snprintf(text, sizeof(text), "%s on disk, for %d "
				 "item%s", size, count, count == 1 ? "" : "s");
		else
			snprintf(text, sizeof(text), "%s on disk (%lld bytes)",
				 size, bytes);
		add_line(info, "Size:", text);
		mac_path(item->path, text, sizeof(text));
		add_line(info, "Where:", text);
		format_date(item->mtime, text, sizeof(text));
		if (item->kind != K_TRASH)
			add_line(info, "Modified:", text);
		if (item->kind == K_MAC_APP) {
			S8MacInfo mi;

			if (s8_mac_probe(item->path, &mi)) {
				char tc[5], cc[5];

				s8_fourcc_str(mi.type, tc);
				s8_fourcc_str(mi.creator, cc);
				if (mi.version[0])
					snprintf(text, sizeof(text),
						 "%s / %s  (%s)", tc, cc,
						 mi.version);
				else
					snprintf(text, sizeof(text),
						 "%s / %s", tc, cc);
				add_line(info, "Type:", text);
			}
		}
	}
	snprintf(title, sizeof(title), "%.50s Info", item->name);
	w = s8_window_new(S8_WIN_DOCUMENT, S8_WF_CLOSE | S8_WF_COLLAPSE,
			  S8_POS_AUTO, S8_POS_AUTO, 310, 70 + info->lines * 16,
			  title);
	if (!w) {
		free(info);
		return;
	}
	w->user = info;
	w->draw = info_draw;
	w->event = info_event;
	s8_window_show(w, 1);
}
