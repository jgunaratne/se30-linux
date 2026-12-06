/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Sound: the control panel for alert sounds and system speaker volume.
 *
 * Lets the user adjust the classic Macintosh 0-to-7 speaker volume with a
 * vertical slider (or mute audio so alerts flash the menu bar instead), and
 * choose the system alert sound from the WAV files in System Folder/Sounds.
 * Choosing a sound or releasing the volume slider plays a live preview.
 */
#include <stdio.h>
#include <string.h>

#include "s8/app.h"
#include "assets.h"

#define WIDTH		352
#define HEIGHT		282
#define LEFT		16

#define DIVIDER_X	132

/* Vertical speaker volume slider (levels 7 at top down to 0 at bottom). */
#define SLIDER_X	20
#define SLIDER_Y	92
#define SLIDER_W	96
#define SLIDER_H	146
#define TRACK_X		48
#define TRACK_Y		98
#define TRACK_W		10
#define TRACK_H		132
#define LEVEL_TOP_Y	104
#define LEVEL_STEP	17
#define THUMB_W		28
#define THUMB_H		13

/* Alert sound list well. */
#define LIST_X		146
#define LIST_Y		92
#define LIST_W		190
#define LIST_H		140
#define ROW_H		17
#define VISIBLE_ROWS	8

enum { M_FILE = 1, M_EDIT };
enum { F_CLOSE = 1, F_QUIT };

static S8Window *win;
static S8Control *chk_mute;
static S8Control *btn_test;
static S8Control *sb_list;

static S8SoundList sounds;
static int list_scroll;
static int dragging_vol;
static int drag_vol;
static int last_nonzero_vol = S8_SOUND_VOL_DEFAULT;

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

static int level_y(int vol)
{
	if (vol < S8_SOUND_VOL_MIN)
		vol = S8_SOUND_VOL_MIN;
	if (vol > S8_SOUND_VOL_MAX)
		vol = S8_SOUND_VOL_MAX;
	return LEVEL_TOP_Y + (S8_SOUND_VOL_MAX - vol) * LEVEL_STEP;
}

static int y_to_level(int y)
{
	int rel = y - LEVEL_TOP_Y;
	int step;

	if (rel <= 0)
		return S8_SOUND_VOL_MAX;
	step = (rel + LEVEL_STEP / 2) / LEVEL_STEP;
	if (step > S8_SOUND_VOL_MAX)
		step = S8_SOUND_VOL_MAX;
	return S8_SOUND_VOL_MAX - step;
}

static S8Rect slider_hit_rect(void)
{
	return s8_rect(SLIDER_X, SLIDER_Y, SLIDER_W, SLIDER_H);
}

static S8Rect thumb_rect(int vol)
{
	int cy = level_y(vol);

	return s8_rect(TRACK_X + (TRACK_W - THUMB_W) / 2, cy - THUMB_H / 2,
		       THUMB_W, THUMB_H);
}

static S8Rect list_rect(void)
{
	return s8_rect(LIST_X, LIST_Y, LIST_W, LIST_H);
}

static S8Rect list_inner_rect(void)
{
	int w = LIST_W - 4;

	if (sounds.count > VISIBLE_ROWS)
		w -= S8_SCROLL_W - 1;
	return s8_rect(LIST_X + 2, LIST_Y + 2, w, LIST_H - 4);
}

static int selected_index(void)
{
	const S8SoundCfg *cfg = s8_sound();
	int i;

	for (i = 0; i < sounds.count; i++)
		if (!strcmp(sounds.names[i], cfg->alert))
			return i;
	return sounds.count > 0 ? 0 : -1;
}

static void clamp_scroll(void)
{
	int max = sounds.count > VISIBLE_ROWS ? sounds.count - VISIBLE_ROWS : 0;

	if (list_scroll < 0)
		list_scroll = 0;
	if (list_scroll > max)
		list_scroll = max;
}

static void ensure_selected_visible(void)
{
	int idx = selected_index();

	if (idx < 0)
		return;
	if (idx < list_scroll)
		list_scroll = idx;
	else if (idx >= list_scroll + VISIBLE_ROWS)
		list_scroll = idx - VISIBLE_ROWS + 1;
	clamp_scroll();
}

static void sync_controls(void)
{
	const S8SoundCfg *cfg = s8_sound();
	int max = sounds.count > VISIBLE_ROWS ? sounds.count - VISIBLE_ROWS : 0;

	if (cfg->volume > 0 && !cfg->muted)
		last_nonzero_vol = cfg->volume;
	s8_control_state(chk_mute, S8_CHECKED, cfg->muted || cfg->volume == 0);
	clamp_scroll();
	s8_control_state(sb_list, S8_HIDDEN, max == 0);
	s8_control_range(sb_list, max, VISIBLE_ROWS);
	s8_control_value(sb_list, list_scroll);
	s8_invalidate_all(win);
}

static void refresh_sounds(void)
{
	s8_sound_list(&sounds);
	ensure_selected_visible();
	sync_controls();
}

static void draw_slider(S8Surface *s, const S8Theme *t)
{
	const S8SoundCfg *cfg = s8_sound();
	const S8Font *small = s8_font_small();
	int shown_vol = dragging_vol ? drag_vol :
			(cfg->muted ? 0 : (int)cfg->volume);
	S8Rect track = s8_rect(TRACK_X, TRACK_Y, TRACK_W, TRACK_H);
	S8Rect thumb = thumb_rect(shown_vol);
	int v, y;

	/* Recessed vertical track with crisp frame (for Platinum and 1-bit). */
	s8_fill(s, track, t->track);
	if (t->mono) {
		s8_frame(s, track, t->frame);
	} else {
		s8_draw_sunken(s, t, track);
		s8_frame(s, track, t->dark);
	}
	if (shown_vol > 0) {
		int top = level_y(shown_vol);
		int bot = track.y + track.h - 2;

		if (bot > top) {
			S8Rect fill = s8_rect(track.x + 2, top,
					      track.w - 4, bot - top);

			s8_fill(s, fill, t->mono ? t->frame : t->accent);
		}
	}

	/* Tick marks and 7..0 labels along the scale. */
	for (v = S8_SOUND_VOL_MIN; v <= S8_SOUND_VOL_MAX; v++) {
		char num[4];
		int active = (v == shown_vol);

		y = level_y(v);
		if (t->mono) {
			s8_hline(s, TRACK_X - 6, y, 4, t->frame);
			s8_hline(s, TRACK_X + TRACK_W + 2, y, 4, t->frame);
		} else {
			s8_hline(s, TRACK_X - 7, y, 5, t->shadow);
			s8_hline(s, TRACK_X - 7, y + 1, 5, t->light);
			s8_hline(s, TRACK_X + TRACK_W + 2, y, 5, t->shadow);
			s8_hline(s, TRACK_X + TRACK_W + 2, y + 1, 5, t->light);
		}
		snprintf(num, sizeof(num), "%d", v);
		s8_text(s, TRACK_X + TRACK_W + 12, y + 4, small, num,
			(active || t->mono) ? t->text : t->text_dim,
			active ? S8_BOLD : 0);
	}

	/* Classic Platinum beveled thumb with 1px frame and 3 grip ridges. */
	if (t->mono) {
		s8_fill(s, thumb, dragging_vol ? t->frame : t->window);
		s8_frame(s, thumb, t->frame);
		{
			int gx = thumb.x + 5;
			int gw = thumb.w - 10;
			int gy = thumb.y + 4;
			uint8_t col = dragging_vol ? t->window : t->frame;

			s8_hline(s, gx, gy, gw, col);
			s8_hline(s, gx, gy + 2, gw, col);
			s8_hline(s, gx, gy + 4, gw, col);
		}
	} else {
		s8_draw_raised(s, t, s8_rect_inset(thumb, 1, 1),
			       dragging_vol ? S8_PRESSED : 0);
		s8_frame(s, thumb, t->frame);
		{
			int gx = thumb.x + 6;
			int gw = thumb.w - 12;
			int gy = thumb.y + 4;
			int r;

			for (r = 0; r < 3; r++) {
				s8_hline(s, gx, gy + r * 2, gw,
					 dragging_vol ? t->light : t->shadow);
				s8_hline(s, gx, gy + r * 2 + 1, gw,
					 dragging_vol ? t->shadow : t->light);
			}
		}
	}
}

static void draw_sound_list(S8Surface *s, const S8Theme *t)
{
	const S8Font *small = s8_font_small();
	S8Rect well = list_rect();
	S8Rect inner = list_inner_rect();
	S8Rect old_clip = s->clip;
	int sel = selected_index();
	int i;

	s8_draw_well(s, t, well, 0);
	s8_fill(s, inner, t->window);
	s8_clip(s, s8_rect_intersect(old_clip, inner));

	for (i = 0; i < VISIBLE_ROWS; i++) {
		int idx = list_scroll + i;
		S8Rect row;
		int chosen;

		if (idx >= sounds.count)
			break;
		row = s8_rect(inner.x, inner.y + i * ROW_H, inner.w, ROW_H);
		chosen = (idx == sel);
		if (chosen)
			s8_fill(s, row, t->select);
		s8_text_fit(s, row.x + 8, row.y + 12, row.w - 14, small,
			    sounds.names[idx],
			    chosen ? t->select_text : t->window_text,
			    chosen ? S8_BOLD : 0);
	}

	s8_clip(s, old_clip);
}

static void draw(S8Window *w, S8Surface *s, S8Rect dirty)
{
	const S8Theme *t = s8_theme();
	const S8Font *font = s8_font_system();
	const S8Font *small = s8_font_small();
	const S8SoundCfg *cfg = s8_sound();
	int shown_vol = dragging_vol ? drag_vol :
			(cfg->muted ? 0 : (int)cfg->volume);
	char status[96];

	s8_fill(s, dirty, t->face);

	/* Header: icon, title, and live summary. */
	if (t->mono)
		s8_icon_mono(s, LEFT, 12, &s8_icon_sound, 0);
	else
		s8_icon(s, LEFT, 12, &s8_icon_sound);
	s8_text(s, LEFT + 42, 24, font, "Sound", t->text, 0);
	if (shown_vol == 0)
		snprintf(status, sizeof(status),
			 "Muted \xE2\x80\x94 Menu bar flashes on alert");
	else
		snprintf(status, sizeof(status),
			 "Volume %d \xE2\x80\x94 Alert: %s",
			 shown_vol, cfg->alert);
	s8_text_fit(s, LEFT + 42, 40, w->w - LEFT - 50, small, status,
		    t->text, 0);

	s8_draw_separator(s, t, 8, 56, w->w - 16);

	/* Vertical divider between Speaker Volume and Alert Sound columns. */
	s8_vline(s, DIVIDER_X, 64, HEIGHT - 74, t->shadow);
	s8_vline(s, DIVIDER_X + 1, 64, HEIGHT - 74, t->light);

	/* Left column: Speaker Volume slider. */
	s8_text(s, LEFT, 78, font, "Speaker Volume", t->text, 0);
	draw_slider(s, t);

	/* Right column: Alert Sound list. */
	s8_text(s, LIST_X, 78, font, "Alert Sound", t->text, 0);
	draw_sound_list(s, t);
}

static void apply_volume(int vol, int preview)
{
	S8SoundCfg cfg = *s8_sound();

	if (vol < S8_SOUND_VOL_MIN)
		vol = S8_SOUND_VOL_MIN;
	if (vol > S8_SOUND_VOL_MAX)
		vol = S8_SOUND_VOL_MAX;
	cfg.volume = (uint8_t)vol;
	cfg.muted = (vol == 0) ? 1 : 0;
	if (vol > 0)
		last_nonzero_vol = vol;
	s8_sound_set(&cfg, preview ? S8_SOUND_PREVIEW : S8_SOUND_APPLY);
}

static void select_alert(int idx, int preview)
{
	S8SoundCfg cfg = *s8_sound();

	if (idx < 0 || idx >= sounds.count)
		return;
	snprintf(cfg.alert, sizeof(cfg.alert), "%s", sounds.names[idx]);
	ensure_selected_visible();
	s8_sound_set(&cfg, preview ? S8_SOUND_PREVIEW : S8_SOUND_APPLY);
}

static void mute_clicked(S8Control *c, int part)
{
	S8SoundCfg cfg = *s8_sound();
	int mute = (c->state & S8_CHECKED) ? 1 : 0;

	(void)part;
	if (mute) {
		if (cfg.volume > 0)
			last_nonzero_vol = cfg.volume;
		cfg.muted = 1;
		s8_sound_set(&cfg, S8_SOUND_APPLY);
	} else {
		cfg.muted = 0;
		if (cfg.volume == 0)
			cfg.volume = (uint8_t)(last_nonzero_vol > 0
						       ? last_nonzero_vol
						       : S8_SOUND_VOL_DEFAULT);
		s8_sound_set(&cfg, S8_SOUND_PREVIEW);
	}
}

static void test_clicked(S8Control *c, int part)
{
	(void)c;
	(void)part;
	s8_beep();
}

static void list_scrolled(S8Control *c, int part)
{
	switch (part) {
	case S8_SB_UP:
		list_scroll--;
		break;
	case S8_SB_DOWN:
		list_scroll++;
		break;
	case S8_SB_PAGE_UP:
		list_scroll -= VISIBLE_ROWS - 1;
		break;
	case S8_SB_PAGE_DOWN:
		list_scroll += VISIBLE_ROWS - 1;
		break;
	case S8_SB_THUMB:
		list_scroll = (int)c->value;
		break;
	}
	clamp_scroll();
	s8_control_value(c, list_scroll);
	s8_invalidate(win, list_rect());
}

static int window_event(S8Window *w, S8Event *ev)
{
	switch (ev->type) {
	case S8_EV_MOUSE_DOWN: {
		S8Rect inner = list_inner_rect();

		if (s8_rect_has(slider_hit_rect(), ev->x, ev->y)) {
			int mx = ev->x, my = ev->y;

			dragging_vol = 1;
			drag_vol = y_to_level(my);
			s8_invalidate(w, s8_rect(0, 0, WIDTH, 56));
			s8_invalidate(w, s8_rect(0, 56, DIVIDER_X,
						 HEIGHT - 56));
			while (s8_track(w, &mx, &my, -1)) {
				int nv = y_to_level(my);

				if (nv != drag_vol) {
					drag_vol = nv;
					s8_invalidate(w, s8_rect(0, 0,
								 WIDTH, 56));
					s8_invalidate(w, s8_rect(0, 56,
								 DIVIDER_X,
								 HEIGHT - 56));
				}
			}
			drag_vol = y_to_level(my);
			dragging_vol = 0;
			apply_volume(drag_vol, drag_vol > 0);
			return 1;
		}
		if (s8_rect_has(inner, ev->x, ev->y)) {
			int row = (ev->y - inner.y) / ROW_H;
			int idx = list_scroll + row;

			if (idx >= 0 && idx < sounds.count)
				select_alert(idx, 1);
			return 1;
		}
		return 0;
	}
	case S8_EV_KEY: {
		const S8SoundCfg *cfg = s8_sound();
		int cur_vol = cfg->muted ? 0 : (int)cfg->volume;
		int idx = selected_index();

		if (ev->key == S8_KEY_UP && idx > 0) {
			select_alert(idx - 1, 1);
			return 1;
		}
		if (ev->key == S8_KEY_DOWN && idx + 1 < sounds.count) {
			select_alert(idx + 1, 1);
			return 1;
		}
		if (ev->key == S8_KEY_LEFT || ev->ch == '-') {
			if (cur_vol > S8_SOUND_VOL_MIN)
				apply_volume(cur_vol - 1, cur_vol - 1 > 0);
			return 1;
		}
		if (ev->key == S8_KEY_RIGHT || ev->ch == '+' || ev->ch == '=') {
			if (cur_vol < S8_SOUND_VOL_MAX)
				apply_volume(cur_vol + 1, 1);
			return 1;
		}
		if (ev->key == S8_KEY_RETURN || ev->key == S8_KEY_ENTER ||
		    ev->ch == ' ') {
			s8_beep();
			return 1;
		}
		return 0;
	}
	case S8_EV_CLOSE:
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
	case S8_EV_SOUND:
	case S8_EV_LOOK:
		ensure_selected_visible();
		sync_controls();
		return 1;
	case S8_EV_APP:
		if (ev->what == S8_AE_FRONT || ev->what == S8_AE_OPEN) {
			refresh_sounds();
			s8_window_front(win);
		}
		break;
	}
	return 0;
}

int main(void)
{
	if (s8_init("Sound", "sound", 0)) {
		fprintf(stderr, "Sound: the window server is not running\n");
		return 1;
	}
	s8_on_event(app_event);
	s8_menus(menus, 2);
	win = s8_window_new(S8_WIN_DOCUMENT, S8_WF_CLOSE | S8_WF_COLLAPSE,
			    S8_POS_AUTO, S8_POS_AUTO, WIDTH, HEIGHT, "Sound");
	if (!win)
		return 1;
	win->draw = draw;
	win->event = window_event;

	chk_mute = s8_checkbox(win, s8_rect(26, 248, 86, 18), "Mute",
			       mute_clicked);
	sb_list = s8_scrollbar(win,
			       s8_rect(LIST_X + LIST_W - S8_SCROLL_W - 1,
				       LIST_Y + 1, S8_SCROLL_W, LIST_H - 2),
			       1, list_scrolled);
	btn_test = s8_button(win, s8_rect(LIST_X + LIST_W - 104, 246, 104, 20),
			     "Test Sound", test_clicked);

	refresh_sounds();
	s8_window_show(win, 1);
	s8_run();
	return 0;
}
