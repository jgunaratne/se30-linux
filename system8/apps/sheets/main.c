/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Sheets: a spreadsheet program for System 8.
 *
 *   Sheets [FILE]
 *
 * One spreadsheet window at a time, with a formula bar across the top,
 * resizable columns, 256 rows by 64 columns (A1..BL256), formulas with
 * classic spreadsheet functions, number formatting, fill, sort, Undo and
 * Copy/Paste. Native files are SYLK (ID;P...); CSV files open into an
 * unsaved sheet so they are not overwritten with SYLK unasked, and
 * File > Save As CSV writes RFC-4180 CSV.
 */
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

#include "sheets.h"

#define DOTS		"\xE2\x80\xA6"
#define LQ		"\xE2\x80\x9C"
#define RQ		"\xE2\x80\x9D"

#define MAX_FILE	(1024 * 1024)
#define BLINK_MS	500

enum { M_FILE = 1, M_EDIT, M_SHEET, M_FORMAT, M_VIEW };
enum {
	F_NEW = 1, F_OPEN, F_CLOSE, F_SAVE, F_SAVE_AS, F_SAVE_CSV, F_QUIT,
	E_UNDO, E_CUT, E_COPY, E_PASTE, E_CLEAR, E_SELECT_ALL,
	E_FILL_DOWN, E_FILL_RIGHT, E_FIND, E_FIND_AGAIN, E_GOTO,
	S_INS_ROW, S_DEL_ROW, S_INS_COL, S_DEL_COL,
	S_SORT_ASC, S_SORT_DESC, S_AUTOSUM,
	M_GENERAL, M_FIXED, M_CURRENCY, M_PERCENT, M_COMMA, M_INT,
	M_MORE_DEC, M_LESS_DEC,
	M_ALIGN_AUTO, M_ALIGN_LEFT, M_ALIGN_CENTER, M_ALIGN_RIGHT,
	M_BOLD, M_ITALIC, M_COL_WIDTH, M_AUTOFIT,
	V_GRID, V_FORMULAS,
};

static S8Item file_items[] = {
	{ F_NEW, "New", 'N' },
	{ F_OPEN, "Open" DOTS, 'O' },
	{ 0, "" },
	{ F_CLOSE, "Close", 'W' },
	{ F_SAVE, "Save", 'S' },
	{ F_SAVE_AS, "Save As" DOTS },
	{ F_SAVE_CSV, "Save As CSV" DOTS },
	{ 0, "" },
	{ F_QUIT, "Quit", 'Q' },
};

static S8Item edit_items[] = {
	{ E_UNDO, "Undo", 'Z' },
	{ 0, "" },
	{ E_CUT, "Cut", 'X' },
	{ E_COPY, "Copy", 'C' },
	{ E_PASTE, "Paste", 'V' },
	{ E_CLEAR, "Clear" },
	{ E_SELECT_ALL, "Select All", 'A' },
	{ 0, "" },
	{ E_FILL_DOWN, "Fill Down", 'D' },
	{ E_FILL_RIGHT, "Fill Right", 'R' },
	{ 0, "" },
	{ E_FIND, "Find" DOTS, 'F' },
	{ E_FIND_AGAIN, "Find Again", 'G' },
	{ E_GOTO, "Go To Cell" DOTS, 'J' },
};

static S8Item sheet_items[] = {
	{ S_INS_ROW, "Insert Row" },
	{ S_DEL_ROW, "Delete Row" },
	{ S_INS_COL, "Insert Column" },
	{ S_DEL_COL, "Delete Column" },
	{ 0, "" },
	{ S_SORT_ASC, "Sort Ascending" },
	{ S_SORT_DESC, "Sort Descending" },
	{ 0, "" },
	{ S_AUTOSUM, "Auto-Sum" },
};

static S8Item format_items[] = {
	{ M_GENERAL, "General" },
	{ M_FIXED, "Number (0.00)" },
	{ M_CURRENCY, "Currency ($0.00)" },
	{ M_PERCENT, "Percent (0.0%)" },
	{ M_COMMA, "Comma (1,234)" },
	{ M_INT, "Integer (0)" },
	{ 0, "" },
	{ M_MORE_DEC, "More Decimals" },
	{ M_LESS_DEC, "Fewer Decimals" },
	{ 0, "" },
	{ M_ALIGN_AUTO, "Align Auto" },
	{ M_ALIGN_LEFT, "Align Left" },
	{ M_ALIGN_CENTER, "Align Center" },
	{ M_ALIGN_RIGHT, "Align Right" },
	{ 0, "" },
	{ M_BOLD, "Bold", 'B' },
	{ M_ITALIC, "Italic", 'I' },
	{ 0, "" },
	{ M_COL_WIDTH, "Column Width" DOTS },
	{ M_AUTOFIT, "Auto-Fit Column" },
};

static S8Item view_items[] = {
	{ V_GRID, "Show Gridlines" },
	{ V_FORMULAS, "Show Formulas" },
};

#define COUNT(a) ((int)(sizeof(a) / sizeof((a)[0])))

static S8Menu menus[] = {
	{ M_FILE, "File", file_items, COUNT(file_items) },
	{ M_EDIT, "Edit", edit_items, COUNT(edit_items) },
	{ M_SHEET, "Sheet", sheet_items, COUNT(sheet_items) },
	{ M_FORMAT, "Format", format_items, COUNT(format_items) },
	{ M_VIEW, "View", view_items, COUNT(view_items) },
};

/* ---- shared UI state ---- */

S8Window *win;
Sheet sheet;
int cur_r, cur_c;
int anc_r, anc_c;
int scroll_r, scroll_c;
int show_grid = 1;
int show_formulas = 0;

int editing;
char edit_buf[MAX_RAW_LEN + 1];
int edit_len;
int edit_caret;
int edit_anchor;
int edit_scroll;
int caret_on = 1;
int btn_pressed;

static S8Control *vbar, *hbar;
static char path[512];
static char folder[512];
static char title[S8_TITLE_MAX] = "untitled";
static int changed;
static int lit;
static int self_check;

/* One level of Undo (swaps back and forth, as in Paint and Write). */
static Sheet undo_sheet;
static int undo_cur_r, undo_cur_c, undo_anc_r, undo_anc_c;
static int have_undo;

/* Internal formula-preserving clipboard, matched against the server's text. */
static SheetClip clip;
static char *clip_tsv;

static char find_text[64];

static void update_menus(void);
static void blink(void);

CellRange selection_range(void)
{
	CellRange r;

	r.r0 = cur_r < anc_r ? cur_r : anc_r;
	r.r1 = cur_r < anc_r ? anc_r : cur_r;
	r.c0 = cur_c < anc_c ? cur_c : anc_c;
	r.c1 = cur_c < anc_c ? anc_c : cur_c;
	return r;
}

static void run_self_check(const char *where)
{
	char msg[160];

	if (!self_check)
		return;
	if (sheet_self_check(&sheet, msg, sizeof(msg)))
		fprintf(stderr, "Sheets: self-check failed (%s): %s\n",
			where, msg);
}

/* ---- scrolling ---- */

static int visible_rows(void)
{
	int n = grid_area().h / ROW_H;

	return n > 1 ? n : 1;
}

static int visible_cols(void)
{
	int w = grid_area().w, x = 0, n = 0, c = scroll_c;

	while (c < SHEET_COLS && x + sheet.col_w[c] <= w) {
		x += sheet.col_w[c++];
		n++;
	}
	return n > 1 ? n : 1;
}

static void place_bars(void)
{
	int vpage = visible_rows();
	int vmax = SHEET_ROWS - vpage;
	int hpage = visible_cols();
	int hmax = SHEET_COLS - 1;
	int sw = STATUS_W;

	if (sw > win->w - 15 - 48)
		sw = win->w - 15 - 48;
	if (sw < 60)
		sw = 60;
	if (vmax < 0)
		vmax = 0;
	if (scroll_r > vmax)
		scroll_r = vmax;
	if (scroll_r < 0)
		scroll_r = 0;
	if (scroll_c > hmax)
		scroll_c = hmax;
	if (scroll_c < 0)
		scroll_c = 0;
	s8_control_place(vbar, s8_rect(win->w - 15, FORMULA_BAR_H - 1, 16,
				       win->h - FORMULA_BAR_H - 14));
	s8_control_range(vbar, vmax, vpage);
	s8_control_value(vbar, scroll_r);
	s8_control_place(hbar, s8_rect(sw - 1, win->h - 15,
				       win->w - sw - 14, 16));
	s8_control_range(hbar, hmax, hpage);
	s8_control_value(hbar, scroll_c);
}

static void scroll_to(int nr, int nc)
{
	int vmax = SHEET_ROWS - visible_rows();

	if (vmax < 0)
		vmax = 0;
	if (nr < 0)
		nr = 0;
	if (nr > vmax)
		nr = vmax;
	if (nc < 0)
		nc = 0;
	if (nc >= SHEET_COLS)
		nc = SHEET_COLS - 1;
	if (nr == scroll_r && nc == scroll_c)
		return;
	scroll_r = nr;
	scroll_c = nc;
	place_bars();
	invalidate_headers();
	invalidate_grid();
}

static int reveal_cell(int r, int c)
{
	int nr = scroll_r, nc = scroll_c;
	int vrows = visible_rows();
	S8Rect ga = grid_area();

	if (r < nr)
		nr = r;
	else if (r >= nr + vrows)
		nr = r - vrows + 1;

	if (c < nc) {
		nc = c;
	} else {
		while (nc < c) {
			int x = 0, k;

			for (k = nc; k <= c; k++)
				x += sheet.col_w[k];
			if (x <= ga.w)
				break;
			nc++;
		}
	}
	if (nr != scroll_r || nc != scroll_c) {
		scroll_to(nr, nc);
		return 1;
	}
	return 0;
}

static void scrolled(S8Control *c, int part)
{
	if (c == vbar) {
		int nr = scroll_r;

		switch (part) {
		case S8_SB_UP:        nr -= 1; break;
		case S8_SB_DOWN:      nr += 1; break;
		case S8_SB_PAGE_UP:   nr -= visible_rows(); break;
		case S8_SB_PAGE_DOWN: nr += visible_rows(); break;
		case S8_SB_THUMB:     nr = (int)c->value; break;
		}
		scroll_to(nr, scroll_c);
	} else {
		int nc = scroll_c;

		switch (part) {
		case S8_SB_UP:        nc -= 1; break;
		case S8_SB_DOWN:      nc += 1; break;
		case S8_SB_PAGE_UP:   nc -= visible_cols(); break;
		case S8_SB_PAGE_DOWN: nc += visible_cols(); break;
		case S8_SB_THUMB:     nc = (int)c->value; break;
		}
		scroll_to(scroll_r, nc);
	}
}

/* ---- selection & caret ---- */

static void caret_show(void)
{
	caret_on = 1;
	s8_on_idle(blink, BLINK_MS);
}

static void blink(void)
{
	caret_on = !caret_on;
	if (win->active && editing && edit_caret == edit_anchor)
		s8_invalidate(win, formula_input_rect());
}

static void set_selection(int cr, int cc, int ar, int ac)
{
	CellRange old_sel = selection_range();
	CellRange new_sel;
	int scrolled_now;

	if (cr < 0) cr = 0;
	if (cr >= SHEET_ROWS) cr = SHEET_ROWS - 1;
	if (cc < 0) cc = 0;
	if (cc >= SHEET_COLS) cc = SHEET_COLS - 1;
	if (ar < 0) ar = 0;
	if (ar >= SHEET_ROWS) ar = SHEET_ROWS - 1;
	if (ac < 0) ac = 0;
	if (ac >= SHEET_COLS) ac = SHEET_COLS - 1;
	if (cr == cur_r && cc == cur_c && ar == anc_r && ac == anc_c)
		return;
	cur_r = cr;
	cur_c = cc;
	anc_r = ar;
	anc_c = ac;
	new_sel = selection_range();
	scrolled_now = reveal_cell(anc_r, anc_c);
	if (!scrolled_now) {
		invalidate_range(old_sel);
		invalidate_range(new_sel);
		invalidate_headers();
	}
	invalidate_formula_bar();
	invalidate_status_bar();
	update_menus();
}

/* ---- undo ---- */

static void remember(void)
{
	have_undo = !sheet_copy(&undo_sheet, &sheet);
	undo_cur_r = cur_r;
	undo_cur_c = cur_c;
	undo_anc_r = anc_r;
	undo_anc_c = anc_c;
}

static void do_undo(void)
{
	Sheet tmp;
	int cr, cc, ar, ac;

	if (!have_undo)
		return;
	tmp = sheet;
	sheet = undo_sheet;
	undo_sheet = tmp;
	cr = cur_r; cc = cur_c; ar = anc_r; ac = anc_c;
	cur_r = undo_cur_r; cur_c = undo_cur_c;
	anc_r = undo_anc_r; anc_c = undo_anc_c;
	undo_cur_r = cr; undo_cur_c = cc;
	undo_anc_r = ar; undo_anc_c = ac;
	changed = 1;
	place_bars();
	reveal_cell(cur_r, cur_c);
	s8_invalidate_all(win);
	update_menus();
	run_self_check("undo");
}

/* ---- formula bar / cell editing ---- */

static void edit_reveal(void)
{
	const S8Font *font = s8_font_small();
	int room = s8_rect_inset(formula_input_rect(), 3, 2).w - 2;
	int cx = s8_text_width_n(font, edit_buf, edit_caret, 0);
	int total = s8_text_width_n(font, edit_buf, edit_len, 0);

	if (room < 10)
		room = 10;
	if (cx - edit_scroll > room)
		edit_scroll = cx - room;
	if (cx - edit_scroll < 0)
		edit_scroll = cx;
	if (total <= room)
		edit_scroll = 0;
}

static void edit_redraw(void)
{
	caret_show();
	edit_reveal();
	invalidate_formula_bar();
	invalidate_cell(cur_r, cur_c);
	invalidate_status_bar();
}

static void edit_begin(const char *initial, int select_all)
{
	reveal_cell(cur_r, cur_c);
	editing = 1;
	snprintf(edit_buf, sizeof(edit_buf), "%s", initial ? initial : "");
	edit_len = (int)strlen(edit_buf);
	edit_caret = edit_len;
	edit_anchor = select_all ? 0 : edit_len;
	edit_scroll = 0;
	edit_redraw();
	update_menus();
}

static void edit_begin_cell(void)
{
	const Cell *c = sheet_get(&sheet, cur_r, cur_c);

	edit_begin((c && c->raw) ? c->raw : "", 0);
}

static void edit_insert_str(const char *text, int bytes)
{
	int lo = edit_caret < edit_anchor ? edit_caret : edit_anchor;
	int hi = edit_caret < edit_anchor ? edit_anchor : edit_caret;

	if (edit_len - (hi - lo) + bytes > MAX_RAW_LEN) {
		s8_beep();
		return;
	}
	memmove(edit_buf + lo + bytes, edit_buf + hi,
		(size_t)(edit_len - hi + 1));
	if (bytes > 0)
		memcpy(edit_buf + lo, text, (size_t)bytes);
	edit_len = edit_len - (hi - lo) + bytes;
	edit_caret = edit_anchor = lo + bytes;
	edit_redraw();
}

static int edit_prev_char(int at)
{
	if (at > 0)
		at--;
	while (at > 0 && ((unsigned char)edit_buf[at] & 0xC0) == 0x80)
		at--;
	return at;
}

static int edit_next_char(int at)
{
	return at < edit_len ? at + s8_utf8_len(edit_buf + at) : at;
}

static void edit_cancel(void)
{
	if (!editing)
		return;
	editing = 0;
	edit_buf[0] = 0;
	edit_len = edit_caret = edit_anchor = edit_scroll = 0;
	invalidate_formula_bar();
	invalidate_cell(cur_r, cur_c);
	invalidate_status_bar();
	update_menus();
}

static void edit_commit(void)
{
	const Cell *old;
	int same;

	if (!editing)
		return;
	old = sheet_get(&sheet, cur_r, cur_c);
	same = old && old->raw ? !strcmp(old->raw, edit_buf) : !edit_buf[0];
	editing = 0;
	if (!same) {
		remember();
		sheet_set_raw(&sheet, cur_r, cur_c, edit_buf);
		changed = 1;
		/* Dependent formulas elsewhere in the grid may have changed. */
		invalidate_grid();
		run_self_check("commit");
	} else {
		invalidate_cell(cur_r, cur_c);
	}
	edit_buf[0] = 0;
	edit_len = edit_caret = edit_anchor = edit_scroll = 0;
	invalidate_formula_bar();
	invalidate_status_bar();
	update_menus();
}

/* Whether clicking a cell while editing a formula should insert a reference. */
static int formula_ref_context(void)
{
	int pos;

	if (!editing || edit_buf[0] != '=')
		return 0;
	pos = edit_caret < edit_anchor ? edit_caret : edit_anchor;
	while (pos > 1 && (edit_buf[pos - 1] == ' ' ||
			   edit_buf[pos - 1] == '\t'))
		pos--;
	if (pos <= 0)
		return 0;
	return strchr("=(,:+-*/^<>&", edit_buf[pos - 1]) != 0;
}

static int formula_pos_at_x(int x)
{
	const S8Font *font = s8_font_small();
	S8Rect inner = s8_rect_inset(formula_input_rect(), 3, 2);
	int target = x - inner.x + edit_scroll;
	int at = 0, i = 0;

	while (i < edit_len) {
		int len = s8_utf8_len(edit_buf + i);
		int w = s8_text_width_n(font, edit_buf + i, len, 0);

		if (target < at + w / 2)
			break;
		at += w;
		i += len;
	}
	return i;
}

/* ---- files ---- */

static const char *name_of(const char *full)
{
	const char *slash = strrchr(full, '/');

	return slash ? slash + 1 : full;
}

static void folder_of(const char *full)
{
	const char *slash = strrchr(full, '/');
	int n = slash ? (int)(slash - full) : 0;

	if (n == 0)
		n = slash ? 1 : 0;
	if (n >= (int)sizeof(folder))
		n = (int)sizeof(folder) - 1;
	memcpy(folder, full, (size_t)n);
	folder[n] = 0;
}

static void tell_finder(void)
{
	if (folder[0])
		s8_send("", S8_AE_REFRESH, folder);
}

static void complain(const char *what, const char *name, const char *why)
{
	char text[300];

	snprintf(text, sizeof(text), "%s " LQ "%s" RQ ": %s.", what, name, why);
	s8_alert("alert_caution", text, "OK", 0, 0);
}

static void reset_view(const char *new_path, const char *new_title)
{
	editing = 0;
	edit_buf[0] = 0;
	edit_len = edit_caret = edit_anchor = edit_scroll = 0;
	cur_r = cur_c = anc_r = anc_c = 0;
	scroll_r = scroll_c = 0;
	have_undo = 0;
	changed = 0;
	snprintf(path, sizeof(path), "%s", new_path);
	snprintf(title, sizeof(title), "%s", new_title);
	s8_window_title(win, title);
	place_bars();
	s8_invalidate_all(win);
	update_menus();
}

static int load(const char *from)
{
	Sheet fresh = { 0 };
	const char *why = 0;
	struct stat st;
	char *data = 0;
	int fd, n = -1, is_sylk;

	fd = open(from, O_RDONLY | O_CLOEXEC);
	if (fd < 0 || fstat(fd, &st)) {
		why = strerror(errno);
	} else if (st.st_size > MAX_FILE) {
		why = "it is too large for Sheets";
	} else {
		data = malloc((size_t)st.st_size + 1);
		n = data ? (int)read(fd, data, (size_t)st.st_size) : -1;
		if (n < 0)
			why = data ? strerror(errno) : "there is no memory";
	}
	if (fd >= 0)
		close(fd);
	if (why) {
		complain("Could not open", name_of(from), why);
		free(data);
		return -1;
	}
	is_sylk = n >= 4 && !memcmp(data, "ID;P", 4);
	if (is_sylk ? sylk_read(data, n, &fresh) : csv_read(data, n, &fresh))
		why = "the file could not be read";
	free(data);
	if (why) {
		complain("Could not open", name_of(from), why);
		sheet_free(&fresh);
		return -1;
	}
	sheet_free(&sheet);
	sheet = fresh;
	folder_of(from);
	/* Only native SYLK files save straight back where they came from;
	 * CSV files open as an unsaved sheet so they aren't overwritten. */
	reset_view(is_sylk ? from : "", name_of(from));
	run_self_check("load");
	return 0;
}

static int save_to(const char *to)
{
	if (sylk_write(to, &sheet)) {
		complain("Could not save", name_of(to), strerror(errno));
		return -1;
	}
	if (to != path)
		snprintf(path, sizeof(path), "%s", to);
	snprintf(title, sizeof(title), "%s", name_of(path));
	s8_window_title(win, title);
	changed = 0;
	folder_of(path);
	tell_finder();
	update_menus();
	return 0;
}

static int ask_where(const char *prompt, const char *suggest, int even,
		     char *to, int size)
{
	char name[64], text[200];

	snprintf(name, sizeof(name), "%s", suggest);
	if (s8_ask(prompt, name, sizeof(name), "Save", "Cancel") != 1 ||
	    !name[0])
		return -1;
	if (strchr(name, '/') || name[0] == '.') {
		complain("The name", name, "cannot be used: no slashes, and "
			 "no period at the start");
		return -1;
	}
	if (!folder[0]) {
		snprintf(folder, sizeof(folder), "%s/Documents",
			 strcmp(s8_root(), "/") ? s8_root() : "");
		mkdir(folder, 0755);
	}
	snprintf(to, (size_t)size, "%s/%s", folder, name);
	if ((even || strcmp(to, path)) && !access(to, F_OK)) {
		snprintf(text, sizeof(text), "Replace the existing " LQ "%s" RQ
			 "?", name);
		if (s8_alert("alert_caution", text, "Replace", "Cancel", 0)
		    != 1)
			return -1;
	}
	return 0;
}

static int save_as(void)
{
	char to[600];

	if (ask_where("Save this spreadsheet as:", title, 0, to, sizeof(to)))
		return -1;
	return save_to(to);
}

static int save(void)
{
	edit_commit();
	return path[0] ? save_to(path) : save_as();
}

static void save_as_csv(void)
{
	char to[600], suggest[64];

	edit_commit();
	snprintf(suggest, sizeof(suggest), "%.54s.csv", title);
	if (ask_where("Save as CSV:", suggest, 1, to, sizeof(to)))
		return;
	if (csv_write(to, &sheet)) {
		complain("Could not save", name_of(to), strerror(errno));
		return;
	}
	tell_finder();
}

static int let_go(void)
{
	char text[200];
	int answer;

	edit_commit();
	if (!changed)
		return 0;
	snprintf(text, sizeof(text), "Save changes to the spreadsheet "
		 LQ "%s" RQ " first?", title);
	answer = s8_alert("alert_caution", text, "Save", "Cancel",
			  "Don\xE2\x80\x99t Save");
	if (answer == 2)
		return -1;
	return answer == 1 ? save() : 0;
}

static void do_new(void)
{
	if (let_go())
		return;
	sheet_clear_all(&sheet);
	folder[0] = 0;
	reset_view("", "untitled");
}

static void do_open(void)
{
	char from[400];

	edit_commit();
	snprintf(from, sizeof(from), "%s/Documents/",
		 strcmp(s8_root(), "/") ? s8_root() : "");
	if (s8_ask("Open the spreadsheet at:", from, sizeof(from), "Open",
		   "Cancel") != 1 || !from[0] || let_go())
		return;
	load(from);
}

static void do_quit(void)
{
	if (!let_go())
		s8_quit();
}

/* ---- edit / sheet / format operations ---- */

static void do_copy(void)
{
	char *tsv = 0;

	if (editing) {
		int lo = edit_caret < edit_anchor ? edit_caret : edit_anchor;
		int hi = edit_caret < edit_anchor ? edit_anchor : edit_caret;

		if (lo != hi)
			s8_scrap_set(edit_buf + lo, hi - lo);
		return;
	}
	if (sheet_clip_copy(&sheet, selection_range(), &clip, &tsv)) {
		s8_beep();
		return;
	}
	free(clip_tsv);
	clip_tsv = tsv;
	s8_scrap_set(tsv, (int)strlen(tsv));
}

static void do_clear(void)
{
	if (editing) {
		edit_insert_str("", 0);
		return;
	}
	remember();
	sheet_clear_range(&sheet, selection_range(), 0);
	changed = 1;
	invalidate_grid();
	invalidate_formula_bar();
	invalidate_status_bar();
	update_menus();
	run_self_check("clear");
}

static void do_paste(void)
{
	int len = 0;
	char *text = s8_scrap_get(&len);

	if (!text)
		return;
	if (editing) {
		int i;

		for (i = 0; i < len; i++)
			if (text[i] == '\n' || text[i] == '\r')
				len = i;
		edit_insert_str(text, len);
		free(text);
		return;
	}
	remember();
	if (clip_tsv && clip.rows > 0 && !strcmp(text, clip_tsv)) {
		sheet_clip_paste(&sheet, cur_r, cur_c, &clip);
		set_selection(cur_r, cur_c,
			      cur_r + clip.rows - 1, cur_c + clip.cols - 1);
	} else {
		CellRange pasted;

		sheet_paste_tsv(&sheet, cur_r, cur_c, text, len, &pasted);
		set_selection(pasted.r0, pasted.c0, pasted.r1, pasted.c1);
	}
	free(text);
	changed = 1;
	invalidate_grid();
	invalidate_formula_bar();
	invalidate_status_bar();
	update_menus();
	run_self_check("paste");
}

static void do_fill(int right)
{
	CellRange sel = selection_range();

	edit_commit();
	if (right ? sel.c1 <= sel.c0 : sel.r1 <= sel.r0) {
		s8_beep();
		return;
	}
	remember();
	if (right)
		sheet_fill_right(&sheet, sel);
	else
		sheet_fill_down(&sheet, sel);
	changed = 1;
	invalidate_grid();
	invalidate_formula_bar();
	invalidate_status_bar();
	update_menus();
	run_self_check(right ? "fill_right" : "fill_down");
}

static void do_find_next(void)
{
	int fr, fc;

	if (!find_text[0])
		return;
	edit_commit();
	if (sheet_find(&sheet, find_text, cur_r, cur_c, &fr, &fc))
		set_selection(fr, fc, fr, fc);
	else
		s8_beep();
}

static void do_find(void)
{
	char query[64];

	edit_commit();
	snprintf(query, sizeof(query), "%s", find_text);
	if (s8_ask("Find in cells:", query, sizeof(query), "Find", "Cancel")
	    != 1 || !query[0])
		return;
	snprintf(find_text, sizeof(find_text), "%s", query);
	update_menus();
	do_find_next();
}

static void do_goto(void)
{
	char ref[32];
	CellRange rng;

	edit_commit();
	cell_ref_name(cur_r, cur_c, ref, sizeof(ref));
	if (s8_ask("Go to cell or range (e.g. B4 or A1:D10):", ref,
		   sizeof(ref), "Go To", "Cancel") != 1 || !ref[0])
		return;
	if (!parse_range_ref(ref, &rng)) {
		s8_beep();
		return;
	}
	set_selection(rng.r0, rng.c0, rng.r1, rng.c1);
}

static void do_structural(int op)
{
	edit_commit();
	remember();
	switch (op) {
	case S_INS_ROW: sheet_insert_row(&sheet, cur_r); break;
	case S_DEL_ROW: sheet_delete_row(&sheet, cur_r); break;
	case S_INS_COL: sheet_insert_col(&sheet, cur_c); break;
	case S_DEL_COL: sheet_delete_col(&sheet, cur_c); break;
	}
	changed = 1;
	place_bars();
	s8_invalidate_all(win);
	update_menus();
	run_self_check("structural");
}

static void do_sort(int ascending)
{
	CellRange sel = selection_range();

	edit_commit();
	if (sel.r1 <= sel.r0) {
		s8_beep();
		return;
	}
	remember();
	sheet_sort_range(&sheet, sel, cur_c, ascending);
	changed = 1;
	invalidate_grid();
	invalidate_formula_bar();
	invalidate_status_bar();
	update_menus();
	run_self_check("sort");
}

static void do_autosum(void)
{
	int r0 = cur_r - 1, c0 = cur_c - 1;
	char a[10], b[10], fml[48];

	edit_commit();
	/* First check contiguous numbers immediately above active cell. */
	if (r0 >= 0) {
		const Cell *c = sheet_get(&sheet, r0, cur_c);

		if (c && c->kind == CELL_NUM) {
			while (r0 > 0) {
				const Cell *up = sheet_get(&sheet, r0 - 1,
							   cur_c);

				if (!up || up->kind != CELL_NUM)
					break;
				r0--;
			}
			cell_ref_name(r0, cur_c, a, sizeof(a));
			cell_ref_name(cur_r - 1, cur_c, b, sizeof(b));
			snprintf(fml, sizeof(fml), "=SUM(%s:%s)", a, b);
			remember();
			sheet_set_raw(&sheet, cur_r, cur_c, fml);
			changed = 1;
			invalidate_grid();
			invalidate_formula_bar();
			invalidate_status_bar();
			update_menus();
			run_self_check("autosum");
			return;
		}
	}
	/* Otherwise check contiguous numbers immediately to the left. */
	if (c0 >= 0) {
		const Cell *c = sheet_get(&sheet, cur_r, c0);

		if (c && c->kind == CELL_NUM) {
			while (c0 > 0) {
				const Cell *lf = sheet_get(&sheet, cur_r,
							   c0 - 1);

				if (!lf || lf->kind != CELL_NUM)
					break;
				c0--;
			}
			cell_ref_name(cur_r, c0, a, sizeof(a));
			cell_ref_name(cur_r, cur_c - 1, b, sizeof(b));
			snprintf(fml, sizeof(fml), "=SUM(%s:%s)", a, b);
			remember();
			sheet_set_raw(&sheet, cur_r, cur_c, fml);
			changed = 1;
			invalidate_grid();
			invalidate_formula_bar();
			invalidate_status_bar();
			update_menus();
			run_self_check("autosum");
			return;
		}
	}
	/* Nothing adjacent: start editing "=SUM()" with caret inside parens. */
	edit_begin("=SUM()", 0);
	edit_caret = edit_anchor = 5;
	edit_redraw();
}

static void apply_format_selection(void (*fn)(CellFmt *f, int arg), int arg)
{
	CellRange sel = selection_range();
	int r, c;

	edit_commit();
	remember();
	for (r = sel.r0; r <= sel.r1; r++) {
		for (c = sel.c0; c <= sel.c1; c++) {
			const Cell *cell = sheet_get(&sheet, r, c);
			CellFmt fmt = cell ? cell->fmt : default_fmt;

			fn(&fmt, arg);
			sheet_set_fmt(&sheet, r, c, fmt);
		}
	}
	changed = 1;
	invalidate_range(sel);
	invalidate_status_bar();
	update_menus();
	run_self_check("format");
}

static void fmt_set_num(CellFmt *f, int nf)
{
	f->num_fmt = (uint8_t)nf;
	if (nf == NFMT_PERCENT)
		f->decimals = 1;
	else if (nf == NFMT_INT)
		f->decimals = 0;
	else if (nf == NFMT_FIXED || nf == NFMT_CURRENCY || nf == NFMT_COMMA)
		f->decimals = 2;
}

static void fmt_adj_dec(CellFmt *f, int delta)
{
	int d = (int)f->decimals + delta;

	if (f->num_fmt == NFMT_GENERAL || f->num_fmt == NFMT_INT)
		f->num_fmt = NFMT_FIXED;
	if (d < 0)
		d = 0;
	if (d > 6)
		d = 6;
	f->decimals = (uint8_t)d;
}

static void fmt_set_align(CellFmt *f, int al)
{
	f->align = (uint8_t)al;
}

static void fmt_toggle_style(CellFmt *f, int bit)
{
	if (bit < 0)
		f->style &= (uint8_t)~(-bit);
	else
		f->style |= (uint8_t)bit;
}

static void do_col_width(void)
{
	CellRange sel = selection_range();
	char buf[16];
	int px, c;

	edit_commit();
	snprintf(buf, sizeof(buf), "%d", sheet.col_w[cur_c]);
	if (s8_ask("Column width in pixels (24 to 276):", buf, sizeof(buf),
		   "OK", "Cancel") != 1)
		return;
	px = atoi(buf);
	if (px < COL_MIN_W)
		px = COL_MIN_W;
	if (px > COL_MAX_W)
		px = COL_MAX_W;
	remember();
	for (c = sel.c0; c <= sel.c1; c++)
		sheet.col_w[c] = (int16_t)px;
	changed = 1;
	place_bars();
	invalidate_headers();
	invalidate_grid();
	update_menus();
}

static void do_autofit(void)
{
	CellRange sel = selection_range();
	int c;

	edit_commit();
	remember();
	for (c = sel.c0; c <= sel.c1; c++)
		sheet.col_w[c] = (int16_t)col_autofit_width(&sheet, c);
	changed = 1;
	place_bars();
	invalidate_headers();
	invalidate_grid();
	update_menus();
}

/* ---- menus ---- */

static void set_flag(S8Item *items, int count, int id, int flag, int on)
{
	int i;

	for (i = 0; i < count; i++)
		if (items[i].id == id)
			items[i].flags = on ? items[i].flags | flag :
					      items[i].flags & ~flag;
}

static void update_menus(void)
{
	static unsigned sent = ~0u;
	const Cell *c = sheet_get(&sheet, cur_r, cur_c);
	CellFmt f = c ? c->fmt : default_fmt;
	CellRange sel = selection_range();
	int multi_r = sel.r1 > sel.r0;
	int multi_c = sel.c1 > sel.c0;
	unsigned now;

	now = (unsigned)have_undo | ((unsigned)(editing != 0) << 1) |
	      ((unsigned)(find_text[0] != 0) << 2) |
	      ((unsigned)multi_r << 3) | ((unsigned)multi_c << 4) |
	      ((unsigned)f.num_fmt << 5) | ((unsigned)f.align << 9) |
	      ((unsigned)f.style << 12) | ((unsigned)show_grid << 16) |
	      ((unsigned)show_formulas << 17);
	if (now == sent)
		return;
	sent = now;
#define DIM(items, id, off) \
	set_flag(items, COUNT(items), id, S8_MI_DISABLED, off)
#define TICK(items, id, on) \
	set_flag(items, COUNT(items), id, S8_MI_CHECKED, on)
	DIM(edit_items, E_UNDO, !have_undo && !editing);
	DIM(edit_items, E_FILL_DOWN, !multi_r);
	DIM(edit_items, E_FILL_RIGHT, !multi_c);
	DIM(edit_items, E_FIND_AGAIN, !find_text[0]);
	DIM(sheet_items, S_SORT_ASC, !multi_r);
	DIM(sheet_items, S_SORT_DESC, !multi_r);
	TICK(format_items, M_GENERAL, f.num_fmt == NFMT_GENERAL);
	TICK(format_items, M_FIXED, f.num_fmt == NFMT_FIXED);
	TICK(format_items, M_CURRENCY, f.num_fmt == NFMT_CURRENCY);
	TICK(format_items, M_PERCENT, f.num_fmt == NFMT_PERCENT);
	TICK(format_items, M_COMMA, f.num_fmt == NFMT_COMMA);
	TICK(format_items, M_INT, f.num_fmt == NFMT_INT);
	TICK(format_items, M_ALIGN_AUTO, f.align == HALIGN_AUTO);
	TICK(format_items, M_ALIGN_LEFT, f.align == HALIGN_LEFT);
	TICK(format_items, M_ALIGN_CENTER, f.align == HALIGN_CENTER);
	TICK(format_items, M_ALIGN_RIGHT, f.align == HALIGN_RIGHT);
	TICK(format_items, M_BOLD, f.style & S8_BOLD);
	TICK(format_items, M_ITALIC, f.style & S8_ITALIC);
	TICK(view_items, V_GRID, show_grid);
	TICK(view_items, V_FORMULAS, show_formulas);
#undef DIM
#undef TICK
	s8_menus(menus, COUNT(menus));
}

static void menu(int item)
{
	const Cell *c = sheet_get(&sheet, cur_r, cur_c);
	CellFmt f = c ? c->fmt : default_fmt;

	switch (item) {
	case F_NEW:         do_new(); break;
	case F_OPEN:        do_open(); break;
	case F_CLOSE:
	case F_QUIT:        do_quit(); break;
	case F_SAVE:        save(); break;
	case F_SAVE_AS:     edit_commit(); save_as(); break;
	case F_SAVE_CSV:    save_as_csv(); break;
	case E_UNDO:
		if (editing)
			edit_cancel();
		else
			do_undo();
		break;
	case E_CUT:
		do_copy();
		do_clear();
		break;
	case E_COPY:        do_copy(); break;
	case E_PASTE:       do_paste(); break;
	case E_CLEAR:       do_clear(); break;
	case E_SELECT_ALL:
		if (editing) {
			edit_anchor = 0;
			edit_caret = edit_len;
			edit_redraw();
		} else {
			int mr = 0, mc = 0;

			if (sheet_bounds(&sheet, &mr, &mc))
				set_selection(0, 0, mr, mc);
			else
				set_selection(0, 0, SHEET_ROWS - 1,
					      SHEET_COLS - 1);
		}
		break;
	case E_FILL_DOWN:   do_fill(0); break;
	case E_FILL_RIGHT:  do_fill(1); break;
	case E_FIND:        do_find(); break;
	case E_FIND_AGAIN:  do_find_next(); break;
	case E_GOTO:        do_goto(); break;
	case S_INS_ROW:
	case S_DEL_ROW:
	case S_INS_COL:
	case S_DEL_COL:     do_structural(item); break;
	case S_SORT_ASC:    do_sort(1); break;
	case S_SORT_DESC:   do_sort(0); break;
	case S_AUTOSUM:     do_autosum(); break;
	case M_GENERAL:     apply_format_selection(fmt_set_num, NFMT_GENERAL); break;
	case M_FIXED:       apply_format_selection(fmt_set_num, NFMT_FIXED); break;
	case M_CURRENCY:    apply_format_selection(fmt_set_num, NFMT_CURRENCY); break;
	case M_PERCENT:     apply_format_selection(fmt_set_num, NFMT_PERCENT); break;
	case M_COMMA:       apply_format_selection(fmt_set_num, NFMT_COMMA); break;
	case M_INT:         apply_format_selection(fmt_set_num, NFMT_INT); break;
	case M_MORE_DEC:    apply_format_selection(fmt_adj_dec, +1); break;
	case M_LESS_DEC:    apply_format_selection(fmt_adj_dec, -1); break;
	case M_ALIGN_AUTO:  apply_format_selection(fmt_set_align, HALIGN_AUTO); break;
	case M_ALIGN_LEFT:  apply_format_selection(fmt_set_align, HALIGN_LEFT); break;
	case M_ALIGN_CENTER:apply_format_selection(fmt_set_align, HALIGN_CENTER); break;
	case M_ALIGN_RIGHT: apply_format_selection(fmt_set_align, HALIGN_RIGHT); break;
	case M_BOLD:
		apply_format_selection(fmt_toggle_style,
				       (f.style & S8_BOLD) ? -S8_BOLD : S8_BOLD);
		break;
	case M_ITALIC:
		apply_format_selection(fmt_toggle_style,
				       (f.style & S8_ITALIC) ? -S8_ITALIC
							     : S8_ITALIC);
		break;
	case M_COL_WIDTH:   do_col_width(); break;
	case M_AUTOFIT:     do_autofit(); break;
	case V_GRID:
		show_grid = !show_grid;
		invalidate_grid();
		break;
	case V_FORMULAS:
		show_formulas = !show_formulas;
		invalidate_grid();
		break;
	}
	update_menus();
}

/* ---- keyboard handling ---- */

static int encode_utf8(unsigned ch, char out[4])
{
	if (ch < 0x80) {
		out[0] = (char)ch;
		return 1;
	}
	if (ch < 0x800) {
		out[0] = (char)(0xC0 | (ch >> 6));
		out[1] = (char)(0x80 | (ch & 0x3F));
		return 2;
	}
	out[0] = (char)(0xE0 | (ch >> 12));
	out[1] = (char)(0x80 | ((ch >> 6) & 0x3F));
	out[2] = (char)(0x80 | (ch & 0x3F));
	return 3;
}

static void key_editing(const S8Event *ev)
{
	int shift = ev->mods & S8_MOD_SHIFT;
	int lo = edit_caret < edit_anchor ? edit_caret : edit_anchor;
	int hi = edit_caret < edit_anchor ? edit_anchor : edit_caret;
	char u[4];

	if (ev->mods & S8_MOD_CMD)
		return;
	switch (ev->key) {
	case S8_KEY_RETURN:
	case S8_KEY_ENTER:
		edit_commit();
		set_selection(cur_r + (shift ? -1 : 1), cur_c,
			      cur_r + (shift ? -1 : 1), cur_c);
		return;
	case S8_KEY_TAB:
		edit_commit();
		set_selection(cur_r, cur_c + (shift ? -1 : 1),
			      cur_r, cur_c + (shift ? -1 : 1));
		return;
	case S8_KEY_ESCAPE:
		edit_cancel();
		return;
	case S8_KEY_LEFT:
		edit_caret = !shift && lo != hi ? lo : edit_prev_char(edit_caret);
		if (!shift)
			edit_anchor = edit_caret;
		edit_redraw();
		return;
	case S8_KEY_RIGHT:
		edit_caret = !shift && lo != hi ? hi : edit_next_char(edit_caret);
		if (!shift)
			edit_anchor = edit_caret;
		edit_redraw();
		return;
	case S8_KEY_HOME:
	case S8_KEY_UP:
		edit_caret = 0;
		if (!shift)
			edit_anchor = edit_caret;
		edit_redraw();
		return;
	case S8_KEY_END:
	case S8_KEY_DOWN:
		edit_caret = edit_len;
		if (!shift)
			edit_anchor = edit_caret;
		edit_redraw();
		return;
	case S8_KEY_BACKSPACE:
		if (lo == hi)
			edit_anchor = edit_prev_char(edit_caret);
		edit_insert_str("", 0);
		return;
	case S8_KEY_DELETE:
		if (lo == hi)
			edit_anchor = edit_next_char(edit_caret);
		edit_insert_str("", 0);
		return;
	case S8_KEY_NONE:
		if (ev->ch >= 0x20 && ev->ch != 0x7F) {
			int n = encode_utf8(ev->ch, u);

			edit_insert_str(u, n);
		}
		return;
	}
}

static void move_step(int dr, int dc, int shift)
{
	if (shift)
		set_selection(cur_r, cur_c, anc_r + dr, anc_c + dc);
	else
		set_selection(cur_r + dr, cur_c + dc, cur_r + dr, cur_c + dc);
}

static void key_nav(const S8Event *ev)
{
	int shift = ev->mods & S8_MOD_SHIFT;
	int cmd = ev->mods & S8_MOD_CMD;
	char u[4];

	if (cmd && ev->key == S8_KEY_NONE)
		return;
	switch (ev->key) {
	case S8_KEY_UP:
		move_step(cmd ? -cur_r : -1, 0, shift);
		return;
	case S8_KEY_DOWN:
		if (cmd) {
			int mr = 0;

			sheet_bounds(&sheet, &mr, 0);
			move_step((mr > cur_r ? mr : SHEET_ROWS - 1) - cur_r,
				  0, shift);
		} else {
			move_step(1, 0, shift);
		}
		return;
	case S8_KEY_LEFT:
		move_step(0, cmd ? -cur_c : -1, shift);
		return;
	case S8_KEY_RIGHT:
		if (cmd) {
			int mc = 0;

			sheet_bounds(&sheet, 0, &mc);
			move_step(0, (mc > cur_c ? mc : SHEET_COLS - 1) - cur_c,
				  shift);
		} else {
			move_step(0, 1, shift);
		}
		return;
	case S8_KEY_TAB:
		set_selection(cur_r, cur_c + (shift ? -1 : 1),
			      cur_r, cur_c + (shift ? -1 : 1));
		return;
	case S8_KEY_RETURN:
	case S8_KEY_ENTER:
		set_selection(cur_r + (shift ? -1 : 1), cur_c,
			      cur_r + (shift ? -1 : 1), cur_c);
		return;
	case S8_KEY_PAGE_UP:
		move_step(-visible_rows(), 0, shift);
		return;
	case S8_KEY_PAGE_DOWN:
		move_step(visible_rows(), 0, shift);
		return;
	case S8_KEY_HOME:
		if (cmd)
			set_selection(0, 0, 0, 0);
		else
			set_selection(cur_r, 0, cur_r, 0);
		return;
	case S8_KEY_END: {
		int mr = 0, mc = 0;

		if (sheet_bounds(&sheet, &mr, &mc)) {
			if (cmd)
				set_selection(mr, mc, mr, mc);
			else
				set_selection(cur_r, mc, cur_r, mc);
		}
		return;
	}
	case S8_KEY_BACKSPACE:
	case S8_KEY_DELETE:
		do_clear();
		return;
	case S8_KEY_F1 + 1:		/* F2 */
		edit_begin_cell();
		return;
	case S8_KEY_NONE:
		if (!cmd && ev->ch >= 0x20 && ev->ch != 0x7F) {
			int n = encode_utf8(ev->ch, u);

			u[n < 4 ? n : 3] = 0;
			edit_begin("", 0);
			edit_insert_str(u, n);
		}
		return;
	}
}

/* ---- mouse handling ---- */

static void mouse_formula_bar(const S8Event *ev)
{
	int x = ev->x, y = ev->y;

	if (s8_rect_has(name_box_rect(), x, y)) {
		do_goto();
		return;
	}
	if (editing && s8_rect_has(cancel_btn_rect(), x, y)) {
		S8Rect r = cancel_btn_rect();
		int in = 1;

		btn_pressed = 1;
		invalidate_formula_bar();
		while (s8_track(win, &x, &y, -1)) {
			int now = s8_rect_has(r, x, y);

			if (now != in) {
				in = now;
				btn_pressed = in ? 1 : 0;
				invalidate_formula_bar();
			}
		}
		btn_pressed = 0;
		if (in)
			edit_cancel();
		else
			invalidate_formula_bar();
		return;
	}
	if (editing && s8_rect_has(confirm_btn_rect(), x, y)) {
		S8Rect r = confirm_btn_rect();
		int in = 1;

		btn_pressed = 2;
		invalidate_formula_bar();
		while (s8_track(win, &x, &y, -1)) {
			int now = s8_rect_has(r, x, y);

			if (now != in) {
				in = now;
				btn_pressed = in ? 2 : 0;
				invalidate_formula_bar();
			}
		}
		btn_pressed = 0;
		if (in)
			edit_commit();
		else
			invalidate_formula_bar();
		return;
	}
	if (s8_rect_has(formula_input_rect(), x, y)) {
		if (!editing)
			edit_begin_cell();
		if (ev->clicks >= 2) {
			edit_anchor = 0;
			edit_caret = edit_len;
			edit_redraw();
			while (s8_track(win, &x, &y, -1))
				;
			return;
		}
		edit_caret = formula_pos_at_x(x);
		if (!(ev->mods & S8_MOD_SHIFT))
			edit_anchor = edit_caret;
		edit_redraw();
		while (s8_track(win, &x, &y, -1)) {
			int pos = formula_pos_at_x(x);

			if (pos != edit_caret) {
				edit_caret = pos;
				edit_redraw();
			}
		}
	}
}

static void mouse_col_resize(int col, int start_x, int clicks)
{
	int orig_w = sheet.col_w[col];
	int x = start_x, y = FORMULA_BAR_H + 8;

	edit_commit();
	if (clicks >= 2) {
		int best = col_autofit_width(&sheet, col);

		if (best != orig_w) {
			remember();
			sheet.col_w[col] = (int16_t)best;
			changed = 1;
			place_bars();
			invalidate_headers();
			invalidate_grid();
			update_menus();
		}
		return;
	}
	remember();
	while (s8_track(win, &x, &y, -1)) {
		int nw = orig_w + (x - start_x);

		if (nw < COL_MIN_W)
			nw = COL_MIN_W;
		if (nw > COL_MAX_W)
			nw = COL_MAX_W;
		if (nw != sheet.col_w[col]) {
			sheet.col_w[col] = (int16_t)nw;
			changed = 1;
			place_bars();
			invalidate_headers();
			invalidate_grid();
		}
	}
	update_menus();
}

static void mouse_fill_drag(int start_x, int start_y)
{
	CellRange base = selection_range();
	int x = start_x, y = start_y;
	int target_r = base.r1, target_c = base.c1;

	while (s8_track(win, &x, &y, -1)) {
		int r, c;

		grid_cell_at(x, y, &r, &c);
		if (r - base.r1 >= c - base.c1 && r > base.r1) {
			target_r = r;
			target_c = base.c1;
		} else if (c > base.c1) {
			target_r = base.r1;
			target_c = c;
		} else {
			target_r = base.r1;
			target_c = base.c1;
		}
		set_selection(base.r0, base.c0, target_r, target_c);
	}
	if (target_r > base.r1)
		do_fill(0);
	else if (target_c > base.c1)
		do_fill(1);
}

static void mouse_formula_pick(int r0, int c0)
{
	int insert_pos = edit_caret < edit_anchor ? edit_caret : edit_anchor;
	int ref_len;
	char ref[24];
	int x = 0, y = 0, r1 = r0, c1 = c0;

	cell_ref_name(r0, c0, ref, sizeof(ref));
	ref_len = (int)strlen(ref);
	edit_insert_str(ref, ref_len);
	while (s8_track(win, &x, &y, -1)) {
		int nr, nc;

		grid_cell_at(x, y, &nr, &nc);
		if (nr == r1 && nc == c1)
			continue;
		r1 = nr;
		c1 = nc;
		if (r1 == r0 && c1 == c0) {
			cell_ref_name(r0, c0, ref, sizeof(ref));
		} else {
			char a[10], b[10];
			int lo_r = r0 < r1 ? r0 : r1;
			int hi_r = r0 < r1 ? r1 : r0;
			int lo_c = c0 < c1 ? c0 : c1;
			int hi_c = c0 < c1 ? c1 : c0;

			cell_ref_name(lo_r, lo_c, a, sizeof(a));
			cell_ref_name(hi_r, hi_c, b, sizeof(b));
			snprintf(ref, sizeof(ref), "%s:%s", a, b);
		}
		edit_anchor = insert_pos;
		edit_caret = insert_pos + ref_len;
		ref_len = (int)strlen(ref);
		edit_insert_str(ref, ref_len);
	}
}

static void mouse_down(const S8Event *ev)
{
	S8Rect ga = grid_area();
	int x = ev->x, y = ev->y, div;

	if (y < FORMULA_BAR_H) {
		mouse_formula_bar(ev);
		return;
	}
	/* Column width resize divider. */
	div = col_divider_at(x, y);
	if (div >= 0) {
		mouse_col_resize(div, x, ev->clicks);
		return;
	}
	/* Top-left corner: Select All. */
	if (x < ROW_HDR_W && y < GRID_TOP) {
		edit_commit();
		set_selection(0, 0, SHEET_ROWS - 1, SHEET_COLS - 1);
		return;
	}
	/* Column header click: select whole column(s). */
	if (y < GRID_TOP && x >= ROW_HDR_W && x < ga.x + ga.w) {
		int r, c;

		edit_commit();
		grid_cell_at(x, GRID_TOP, &r, &c);
		if (ev->mods & S8_MOD_SHIFT) {
			set_selection(0, cur_c, SHEET_ROWS - 1, c);
		} else {
			set_selection(0, c, SHEET_ROWS - 1, c);
			while (s8_track(win, &x, &y, -1)) {
				grid_cell_at(x, GRID_TOP, &r, &c);
				set_selection(0, cur_c, SHEET_ROWS - 1, c);
			}
		}
		return;
	}
	/* Row header click: select whole row(s). */
	if (x < ROW_HDR_W && y >= GRID_TOP && y < ga.y + ga.h) {
		int r, c;

		edit_commit();
		grid_cell_at(ROW_HDR_W, y, &r, &c);
		if (ev->mods & S8_MOD_SHIFT) {
			set_selection(cur_r, 0, r, SHEET_COLS - 1);
		} else {
			set_selection(r, 0, r, SHEET_COLS - 1);
			while (s8_track(win, &x, &y, -1)) {
				grid_cell_at(ROW_HDR_W, y, &r, &c);
				set_selection(cur_r, 0, r, SHEET_COLS - 1);
			}
		}
		return;
	}
	/* Inside the cell grid. */
	if (!s8_rect_has(ga, x, y))
		return;
	if (fill_handle_hit(x, y)) {
		mouse_fill_drag(x, y);
		return;
	}
	{
		int r, c;

		grid_cell_at(x, y, &r, &c);
		if (formula_ref_context()) {
			mouse_formula_pick(r, c);
			return;
		}
		edit_commit();
		if (ev->clicks >= 2) {
			set_selection(r, c, r, c);
			edit_begin_cell();
			return;
		}
		if (ev->mods & S8_MOD_SHIFT) {
			set_selection(cur_r, cur_c, r, c);
			return;
		}
		set_selection(r, c, r, c);
		while (s8_track(win, &x, &y, -1)) {
			int nr, nc;

			grid_cell_at(x, y, &nr, &nc);
			set_selection(r, c, nr, nc);
		}
	}
}

/* ---- events & main ---- */

static int window_event(S8Window *w, S8Event *ev)
{
	switch (ev->type) {
	case S8_EV_MOUSE_DOWN:
		mouse_down(ev);
		return 1;
	case S8_EV_MOUSE_MOVE:
		if (s8_rect_has(formula_input_rect(), ev->x, ev->y))
			s8_cursor(S8_CURSOR_IBEAM);
		else if (col_divider_at(ev->x, ev->y) >= 0 ||
			 fill_handle_hit(ev->x, ev->y))
			s8_cursor(S8_CURSOR_CROSS);
		else
			s8_cursor(S8_CURSOR_ARROW);
		return 1;
	case S8_EV_KEY:
		if (editing)
			key_editing(ev);
		else
			key_nav(ev);
		return 1;
	case S8_EV_CLOSE:
		do_quit();
		return 1;
	case S8_EV_SIZED:
		place_bars();
		s8_invalidate_all(w);
		return 1;
	case S8_EV_ACTIVE:
	case S8_EV_IDLE:
		if (lit != w->active) {
			lit = w->active;
			caret_show();
			s8_invalidate_all(w);
		}
		update_menus();
		return 1;
	}
	return 0;
}

static int app_event(S8Event *ev)
{
	switch (ev->type) {
	case S8_EV_MENU:
		menu(ev->item);
		return 1;
	case S8_EV_APP:
		if (ev->what == S8_AE_OPEN) {
			if (!let_go())
				load(ev->text);
			return 1;
		}
		if (ev->what == S8_AE_QUIT) {
			do_quit();
			return 1;
		}
		break;
	case S8_EV_LOOK:
		caret_show();
		s8_invalidate_all(win);
		return 1;
	}
	return 0;
}

int main(int argc, char **argv)
{
	int small;

	if (s8_init("Sheets", "sheets", 0)) {
		fprintf(stderr, "Sheets: the window server is not running\n");
		return 1;
	}
	self_check = getenv("S8_SELF_CHECK") != 0;
	if (sheet_init(&sheet)) {
		fprintf(stderr, "Sheets: no memory for a spreadsheet\n");
		return 1;
	}
	small = s8_screen_w() < 600;
	win = s8_window_new(S8_WIN_DOCUMENT,
			    S8_WF_CLOSE | S8_WF_ZOOM | S8_WF_COLLAPSE |
			    S8_WF_GROW, small ? 12 : 36,
			    S8_MENUBAR_H + S8_TITLE_H + (small ? 6 : 16),
			    small ? 486 : 540, small ? 282 : 376, title);
	if (!win)
		return 1;
	win->draw = draw_window;
	win->event = window_event;
	lit = win->active;
	vbar = s8_scrollbar(win, s8_rect(0, 0, 16, 16), 1, scrolled);
	hbar = s8_scrollbar(win, s8_rect(0, 0, 16, 16), 0, scrolled);
	s8_window_limits(win, 240, 160, 0, 0);
	place_bars();
	s8_on_event(app_event);
	s8_on_idle(blink, BLINK_MS);
	update_menus();
	if (argc > 1)
		load(argv[1]);
	s8_window_show(win, 1);
	s8_run();
	sheet_clip_free(&clip);
	free(clip_tsv);
	sheet_free(&undo_sheet);
	sheet_free(&sheet);
	return 0;
}
