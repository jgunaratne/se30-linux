/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Classic: the control panel for Mac OS binary and API compatibility.
 *
 * Lets the user turn Classic 68k Mac OS compatibility on or off at any time,
 * choose how much memory each Classic application gets and which Mac OS
 * version Gestalt reports to it, inspect running Classic applications, and
 * quit them. Turning compatibility off stops running Classic applications
 * immediately and prevents new ones from opening until turned back on.
 */
#include <stdio.h>
#include <string.h>

#include "s8/app.h"
#include "assets.h"

#define WIDTH		340
#define HEIGHT		280
#define LEFT		16

enum { M_FILE = 1, M_EDIT };
enum { F_CLOSE = 1, F_QUIT };

static const uint16_t mem_choices[3] = { 512, 1024, 2048 };
static const char *const mem_labels[3] = { "512K", "1 MB", "2 MB" };

static const uint16_t ver_choices[3] = {
	S8_CLASSIC_SYS_71, S8_CLASSIC_SYS_755, S8_CLASSIC_SYS_80
};
static const char *const ver_labels[3] = {
	"System 7.1", "System 7.5.5", "Mac OS 8.0"
};

static S8Window *win;
static S8Control *chk_enable;
static S8Control *rad_mem[3];
static S8Control *rad_ver[3];
static S8Control *btn_stop;

static char running_names[8][S8_NAME_MAX];
static int nrunning;

static S8Item file_items[] = {
	{ F_CLOSE, "Close Window", 'W' },
	{ 0, "" },
	{ F_QUIT, "Quit", 'Q' },
};

static S8Item edit_items[] = {
	{ 1, "Undo", 'Z', S8_MI_DISABLED },
	{ 0, "" },
	{ 2, "Cut", 'X', S8_MI_DISABLED },
	{ 3, "Copy", 'C', S8_MI_DISABLED },
	{ 4, "Paste", 'V', S8_MI_DISABLED },
	{ 5, "Clear", 0, S8_MI_DISABLED },
};

static S8Menu menus[] = {
	{ M_FILE, "File", file_items, 3 },
	{ M_EDIT, "Edit", edit_items, 6 },
};

static void refresh_running(void)
{
	S8Apps apps;
	int i;

	nrunning = 0;
	s8_apps(&apps);
	for (i = 0; i < apps.count && nrunning < 8; i++) {
		if (!(apps.apps[i].flags & S8_APP_CLASSIC))
			continue;
		apps.apps[i].name[S8_NAME_MAX - 1] = 0;
		snprintf(running_names[nrunning++], S8_NAME_MAX, "%s",
			 apps.apps[i].name);
	}
}

static void sync_controls(void)
{
	const S8ClassicCfg *cfg = s8_classic();
	int i, dis = !cfg->enabled;

	refresh_running();
	s8_control_state(chk_enable, S8_CHECKED, cfg->enabled);
	for (i = 0; i < 3; i++) {
		s8_control_state(rad_mem[i], S8_CHECKED,
				 cfg->mem_kb == mem_choices[i]);
		s8_control_state(rad_mem[i], S8_DISABLED, dis);
		s8_control_state(rad_ver[i], S8_CHECKED,
				 cfg->sys_ver == ver_choices[i]);
		s8_control_state(rad_ver[i], S8_DISABLED, dis);
	}
	s8_control_state(btn_stop, S8_DISABLED, nrunning == 0);
	s8_invalidate_all(win);
}

static void draw(S8Window *w, S8Surface *s, S8Rect dirty)
{
	const S8Theme *t = s8_theme();
	const S8Font *font = s8_font_system();
	const S8Font *small = s8_font_small();
	const S8ClassicCfg *cfg = s8_classic();
	S8Rect well = s8_rect(LEFT, 198, w->w - 2 * LEFT, 46);
	char status[80];
	int i;

	s8_fill(s, dirty, t->face);
	if (t->mono)
		s8_icon_mono(s, LEFT, 12, &s8_icon_classic, 0);
	else
		s8_icon(s, LEFT, 12, &s8_icon_classic);
	s8_text(s, LEFT + 42, 24, font, "Mac OS Compatibility", t->text, 0);
	if (!cfg->enabled)
		snprintf(status, sizeof(status),
			 "Off \xE2\x80\x94 Classic applications cannot open");
	else if (nrunning == 0)
		snprintf(status, sizeof(status),
			 "On \xE2\x80\x94 Ready for 68k Mac OS applications");
	else
		snprintf(status, sizeof(status),
			 "On \xE2\x80\x94 %d Classic application%s running",
			 nrunning, nrunning == 1 ? "" : "s");
	s8_text_fit(s, LEFT + 42, 40, w->w - LEFT - 50, small, status,
		    t->text, 0);

	s8_draw_separator(s, t, 8, 78, w->w - 16);
	s8_text(s, LEFT, 98, font, "Memory per Classic application",
		cfg->enabled ? t->text : t->text_dim, 0);
	s8_text(s, LEFT, 144, font, "System version reported",
		cfg->enabled ? t->text : t->text_dim, 0);
	s8_draw_separator(s, t, 8, 178, w->w - 16);
	s8_text(s, LEFT, 193, small, "Running Classic applications:",
		t->text, S8_BOLD);

	s8_draw_well(s, t, well, 0);
	s8_fill(s, s8_rect_inset(well, 2, 2), t->window);
	if (nrunning == 0) {
		s8_text(s, well.x + 8, well.y + 26, small,
			"No Classic applications running.",
			t->text_dim, 0);
	} else {
		for (i = 0; i < nrunning && i < 2; i++) {
			int y = well.y + 5 + i * 19;

			if (t->mono)
				s8_icon_mono(s, well.x + 6, y,
					     &s8_icon_classic_app_small, 0);
			else
				s8_icon(s, well.x + 6, y,
					&s8_icon_classic_app_small);
			s8_text_fit(s, well.x + 26, y + 12, well.w - 34, small,
				    running_names[i], t->window_text, 0);
		}
	}
}

static void toggle_clicked(S8Control *c, int part)
{
	S8ClassicCfg cfg = *s8_classic();

	(void)part;
	cfg.enabled = (c->state & S8_CHECKED) ? 1 : 0;
	s8_classic_set(&cfg, S8_CLASSIC_APPLY);
}

static void mem_clicked(S8Control *c, int part)
{
	S8ClassicCfg cfg = *s8_classic();

	(void)part;
	if (!cfg.enabled)
		return;
	cfg.mem_kb = (uint16_t)c->value;
	s8_classic_set(&cfg, S8_CLASSIC_APPLY);
}

static void ver_clicked(S8Control *c, int part)
{
	S8ClassicCfg cfg = *s8_classic();

	(void)part;
	if (!cfg.enabled)
		return;
	cfg.sys_ver = (uint16_t)c->value;
	s8_classic_set(&cfg, S8_CLASSIC_APPLY);
}

static void stop_clicked(S8Control *c, int part)
{
	(void)c;
	(void)part;
	s8_classic_set(s8_classic(), S8_CLASSIC_STOP);
}

static int window_event(S8Window *w, S8Event *ev)
{
	(void)w;
	if (ev->type == S8_EV_CLOSE) {
		s8_quit();
		return 1;
	}
	return 0;
}

static int app_event(S8Event *ev)
{
	switch (ev->type) {
	case S8_EV_MENU:
		if (ev->menu == M_FILE)
			s8_quit();
		return 1;
	case S8_EV_CLASSIC:
	case S8_EV_LOOK:
		sync_controls();
		return 1;
	case S8_EV_APP:
		if (ev->what == S8_AE_FRONT || ev->what == S8_AE_OPEN) {
			sync_controls();
			s8_window_front(win);
		}
		break;
	}
	return 0;
}

static void idle(void)
{
	int before = nrunning;

	refresh_running();
	if (nrunning != before)
		sync_controls();
}

int main(void)
{
	int i;

	if (s8_init("Classic", "classic", 0)) {
		fprintf(stderr, "Classic: the window server is not running\n");
		return 1;
	}
	s8_on_event(app_event);
	s8_on_idle(idle, 1500);
	s8_menus(menus, 2);
	win = s8_window_new(S8_WIN_DOCUMENT, S8_WF_CLOSE | S8_WF_COLLAPSE,
			    S8_POS_AUTO, S8_POS_AUTO, WIDTH, HEIGHT,
			    "Classic");
	if (!win)
		return 1;
	win->draw = draw;
	win->event = window_event;

	chk_enable = s8_checkbox(win, s8_rect(LEFT, 54, WIDTH - 2 * LEFT, 18),
				 "Enable Mac OS binary and API compatibility",
				 toggle_clicked);
	for (i = 0; i < 3; i++) {
		rad_mem[i] = s8_radio(win, s8_rect(LEFT + i * 96, 106, 92, 18),
				      mem_labels[i], mem_clicked);
		rad_mem[i]->id = 2;
		rad_mem[i]->value = mem_choices[i];

		rad_ver[i] = s8_radio(win, s8_rect(LEFT + i * 104, 152, 102, 18),
				      ver_labels[i], ver_clicked);
		rad_ver[i]->id = 3;
		rad_ver[i]->value = ver_choices[i];
	}
	btn_stop = s8_button(win, s8_rect(WIDTH - LEFT - 132, 252, 132, 20),
			     "Quit Classic Apps", stop_clicked);

	sync_controls();
	s8_window_show(win, 1);
	s8_run();
	return 0;
}
