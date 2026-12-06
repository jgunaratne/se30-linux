/* SPDX-License-Identifier: GPL-2.0 */
/*
 * SimpleText: reads and writes plain text.
 *
 *   SimpleText [FILE]
 *
 * Each document has a window. The Finder starts this with the document
 * that was double-clicked, or, when it is already running, sends word of
 * the next one to open.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

#include "s8/app.h"

#define DOTS		"\xE2\x80\xA6"
#define LQ		"\xE2\x80\x9C"
#define RQ		"\xE2\x80\x9D"
#define MARGIN		6
#define MAX_BYTES	(1024 * 1024)
#define TAB_SPACES	4

typedef struct Doc Doc;
struct Doc {
	Doc *next;
	S8Window *win;
	S8Control *bar;
	char path[512];		/* empty until it has been saved */
	char title[S8_TITLE_MAX];
	char *text;
	int len, room;
	int caret, anchor;	/* the selection runs between the two */
	int *lines;		/* where each line on the screen starts */
	int nlines, lines_room;
	int scroll;		/* pixels scrolled off the top */
	int changed;		/* since it was last saved */
	int want_x;		/* the column Up and Down try to keep */
	int lit;		/* drawn as the window in front is */
};

enum { M_FILE = 1, M_EDIT, M_FONT };
enum {
	F_NEW = 1, F_OPEN, F_CLOSE, F_SAVE, F_SAVE_AS, F_QUIT,
	E_UNDO, E_CUT, E_COPY, E_PASTE, E_CLEAR, E_SELECT_ALL,
	T_SMALL, T_SYSTEM, T_FIXED,
};

static S8Item file_items[] = {
	{ F_NEW, "New", 'N' },
	{ F_OPEN, "Open" DOTS, 'O' },
	{ 0, "" },
	{ F_CLOSE, "Close", 'W' },
	{ F_SAVE, "Save", 'S' },
	{ F_SAVE_AS, "Save As" DOTS },
	{ 0, "" },
	{ F_QUIT, "Quit", 'Q' },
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

static S8Item font_items[] = {
	{ T_SMALL, "Small" },
	{ T_SYSTEM, "System" },
	{ T_FIXED, "Fixed Width" },
};

static S8Menu menus[] = {
	{ M_FILE, "File", file_items, 8 },
	{ M_EDIT, "Edit", edit_items, 7 },
	{ M_FONT, "Font", font_items, 3 },
};

static Doc *docs;
static const S8Font *font;
static int font_choice = T_SMALL;
static int caret_on = 1;
static int untitled;

#define BLINK_MS	500
static void blink(void);

/* The caret shows at once, and for a full beat, wherever it has just been
 * put: it does not vanish under the hand that is typing. */
static void caret_show(void)
{
	caret_on = 1;
	s8_on_idle(blink, BLINK_MS);
}

/* ---- measuring and laying out ---- */

static int line_height(void)
{
	return s8_font_height(font) + 2;
}

static S8Rect text_area(const Doc *d)
{
	return s8_rect(0, 0, d->win->w - 15, d->win->h);
}

/* How wide one character is. Laying a document out asks this of every
 * character in it, and does so again at every key: so for the plain ones
 * the answers are kept. */
static int char_width(const char *text, int len)
{
	static uint8_t plain[0x7F - 0x20];
	static const S8Font *plain_font;
	unsigned char c = text[0];

	if (c == '\t')
		return TAB_SPACES * font->space;
	if (c < 0x20 || c >= 0x7F)
		return s8_text_width_n(font, text, len, 0);
	if (plain_font != font) {
		char one;
		int i;

		for (i = 0x20; i < 0x7F; i++) {
			one = i;
			plain[i - 0x20] = s8_text_width_n(font, &one, 1, 0);
		}
		plain_font = font;
	}
	return plain[c - 0x20];
}

/* The width of the text from one place to another on one line. A tab
 * counts for a few spaces. */
static int span_width(const Doc *d, int from, int to)
{
	int width = 0, start = from, i;

	for (i = from; i < to; i++) {
		if (d->text[i] != '\t')
			continue;
		width += s8_text_width_n(font, d->text + start, i - start, 0) +
			 TAB_SPACES * font->space;
		start = i + 1;
	}
	return width + s8_text_width_n(font, d->text + start, to - start, 0);
}

static void add_line(Doc *d, int start)
{
	if (d->nlines == d->lines_room) {
		int room = d->lines_room ? d->lines_room * 2 : 64;
		int *lines = realloc(d->lines, room * sizeof(*lines));

		if (!lines)
			return;
		d->lines = lines;
		d->lines_room = room;
	}
	d->lines[d->nlines++] = start;
}

/*
 * Works out where the lines break in the text from start, where a paragraph
 * begins, up to end: at each line end in the text, and between words where
 * the window is too narrow for more. The line that would begin at end
 * itself is left to whoever lays out what comes next.
 */
static void wrap(Doc *d, int start, int end)
{
	int room = text_area(d).w - 2 * MARGIN;
	int i = start, line = start, space = -1, width = 0;

	add_line(d, start);
	while (i < end) {
		unsigned char c = d->text[i];
		int len = c < 0x80 ? 1 : s8_utf8_len(d->text + i);
		int w;

		if (c == '\n') {
			i++;
			if (i < end)
				add_line(d, i);
			line = i;
			space = -1;
			width = 0;
			continue;
		}
		w = char_width(d->text + i, len);
		if (width + w > room && i > line) {
			/* After the last space, or right here in a word
			 * longer than the line. */
			if (space >= line && c != ' ') {
				i = space + 1;
			} else if (c == ' ') {
				i++;
			}
			add_line(d, i);
			line = i;
			space = -1;
			width = 0;
			continue;
		}
		if (c == ' ')
			space = i;
		width += w;
		i += len;
	}
}

/* Lays the whole document out. */
static void layout(Doc *d)
{
	d->nlines = 0;
	wrap(d, 0, d->len);
	/* After a last line end there is a line with nothing on it yet. */
	if (d->len && d->text[d->len - 1] == '\n')
		add_line(d, d->len);
}

/*
 * Lays out again what a change to the text can have changed, which is the
 * paragraph it was made in and no more: at "from", "added" bytes are where
 * "removed" were. The lines before are as they were, and the lines after
 * are only further along. (A key should cost what its paragraph costs, not
 * what the document does.)
 */
static void relayout(Doc *d, int from, int added, int removed)
{
	int *old = d->lines;
	int count = d->nlines, delta = added - removed;
	int first, next, a, b, i;

	for (first = from; first > 0 && d->text[first - 1] != '\n'; )
		first--;
	/* Where the paragraph after begins: past everything if none. */
	for (next = from + added; next < d->len && d->text[next] != '\n'; )
		next++;
	next = next < d->len ? next + 1 : d->len + 1;
	for (a = 0; a < count && old[a] < first; )
		a++;
	for (b = a; b < count && old[b] + delta < next; )
		b++;

	d->lines = 0;
	d->nlines = d->lines_room = 0;
	for (i = 0; i < a; i++)
		add_line(d, old[i]);
	if (next <= d->len) {
		wrap(d, first, next);
	} else {
		wrap(d, first, d->len);
		if (d->len && d->text[d->len - 1] == '\n')
			add_line(d, d->len);
	}
	for (i = b; i < count; i++)
		add_line(d, old[i] + delta);
	free(old);
}

static int line_end(const Doc *d, int line)
{
	int end = line + 1 < d->nlines ? d->lines[line + 1] : d->len;

	/* The line end itself is not part of what shows. */
	if (end > d->lines[line] && d->text[end - 1] == '\n')
		end--;
	return end;
}

static int line_of(const Doc *d, int at)
{
	int lo = 0, hi = d->nlines - 1;

	while (lo < hi) {
		int mid = (lo + hi + 1) / 2;

		if (d->lines[mid] <= at)
			lo = mid;
		else
			hi = mid - 1;
	}
	return lo;
}

static int x_of(const Doc *d, int at)
{
	return span_width(d, d->lines[line_of(d, at)], at);
}

/* The place in the text nearest a point in the window. */
static int at_point(const Doc *d, int x, int y)
{
	int line = (y + d->scroll - MARGIN) / line_height();
	int end, i, width = 0;

	if (y + d->scroll < MARGIN)
		line = 0;
	if (line >= d->nlines)
		return d->len;
	end = line_end(d, line);
	x -= MARGIN;
	for (i = d->lines[line]; i < end; ) {
		int len = s8_utf8_len(d->text + i);
		int w = char_width(d->text + i, len);

		if (x < width + w / 2)
			break;
		width += w;
		i += len;
	}
	return i;
}

static void place_bar(Doc *d)
{
	S8Rect area = text_area(d);
	int total = d->nlines * line_height() + 2 * MARGIN;
	int max = total - area.h;

	if (max < 0)
		max = 0;
	if (d->scroll > max)
		d->scroll = max;
	s8_control_place(d->bar, s8_rect(d->win->w - 15, -1, 16,
					 d->win->h - 14));
	s8_control_range(d->bar, max, area.h);
	s8_control_value(d->bar, d->scroll);
}

/* Scrolls so that the caret is in the window. */
static void reveal(Doc *d)
{
	int y = MARGIN + line_of(d, d->caret) * line_height();
	int h = text_area(d).h;

	if (y - 2 < d->scroll)
		d->scroll = y - 2 > 0 ? y - 2 : 0;
	else if (y + line_height() + 2 > d->scroll + h)
		d->scroll = y + line_height() + 2 - h;
	place_bar(d);
}

#define TO_THE_END	0x3FFFFFFF	/* as a last line: all there are */

/* Has the lines from first to last drawn again, and no more: a window full
 * of text is a long job for a slow Mac, and a key that changes one line
 * should not cost it. */
static void redraw_lines(Doc *d, int first, int last)
{
	S8Rect area = text_area(d);
	int lh = line_height();
	int top = first <= 0 ? 0 : MARGIN + first * lh - d->scroll;
	int bottom = last >= d->nlines ? area.h :
		     MARGIN + (last + 1) * lh - d->scroll;

	if (top < 0)
		top = 0;
	if (bottom > area.h)
		bottom = area.h;
	if (bottom > top)
		s8_invalidate(d->win, s8_rect(0, top, area.w, bottom - top));
}

/* The same after the caret has moved or the text changed, which may also
 * have to scroll to keep the caret in sight: and then it is all of it. */
static void refresh_lines(Doc *d, int first, int last)
{
	int scroll = d->scroll;

	caret_show();
	reveal(d);
	if (d->scroll != scroll)
		s8_invalidate_all(d->win);
	else
		redraw_lines(d, first, last);
}

/* ---- drawing ---- */

/* Draws the text from one place to another on one line, at (x, y). */
static void draw_span(const Doc *d, S8Surface *s, int x, int y, int from,
		      int to, int color)
{
	int start = from, i;

	for (i = from; i <= to; i++) {
		if (i < to && d->text[i] != '\t')
			continue;
		x = s8_text_n(s, x, y, font, d->text + start, i - start, color,
			      0);
		x += TAB_SPACES * font->space;
		start = i + 1;
	}
}

static void draw(S8Window *w, S8Surface *s, S8Rect dirty)
{
	const S8Theme *t = s8_theme();
	Doc *d = w->user;
	S8Rect area = text_area(d);
	int lh = line_height();
	int from = d->caret < d->anchor ? d->caret : d->anchor;
	int to = d->caret < d->anchor ? d->anchor : d->caret;
	int first = (dirty.y + d->scroll - MARGIN) / lh;
	int last = (dirty.y + dirty.h + d->scroll - MARGIN) / lh;
	int line;

	s8_fill(s, dirty, t->window);
	s8_fill(s, s8_rect(w->w - 15, w->h - 15, 15, 15), t->face);
	s8_clip(s, s8_rect_intersect(dirty, area));
	if (first < 0)
		first = 0;
	for (line = first; line <= last && line < d->nlines; line++) {
		int start = d->lines[line], end = line_end(d, line);
		int y = MARGIN + line * lh - d->scroll;
		int baseline = y + font->ascent;

		draw_span(d, s, MARGIN, baseline, start, end, t->window_text);
		if (w->active && from != to && from <= end && to >= start) {
			/* The selected part of this line, lit. */
			int a = from > start ? from : start;
			int b = to < end ? to : end;
			int x0 = MARGIN + span_width(d, start, a);
			int x1 = MARGIN + span_width(d, start, b);

			/* A line end that is selected shows as a bit more. */
			if (to > end && line + 1 < d->nlines)
				x1 += font->space;
			s8_fill(s, s8_rect(x0, y, x1 - x0, lh), t->hilite);
			draw_span(d, s, x0, baseline, a, b, t->hilite_text);
		}
	}
	if (w->active && from == to && caret_on) {
		line = line_of(d, d->caret);
		s8_vline(s, MARGIN + x_of(d, d->caret) - 1,
			 MARGIN + line * lh - d->scroll, lh, t->window_text);
	}
	s8_clip(s, dirty);
}

/* ---- changing the text ---- */

/* Puts text in place of the selection. */
static void insert(Doc *d, const char *text, int n)
{
	int from = d->caret < d->anchor ? d->caret : d->anchor;
	int to = d->caret < d->anchor ? d->anchor : d->caret;
	int len = d->len - (to - from) + n;
	/* A word may move up to the line before as well. */
	int first = line_of(d, from) - 1, lines = d->nlines, last, end;

	if (len > MAX_BYTES) {
		s8_beep();
		return;
	}
	if (len + 1 > d->room) {
		int room = len + 4096;
		char *bigger = realloc(d->text, room);

		if (!bigger) {
			s8_beep();
			return;
		}
		d->text = bigger;
		d->room = room;
	}
	memmove(d->text + from + n, d->text + to, d->len - to);
	memcpy(d->text + from, text, n);
	d->len = len;
	d->caret = d->anchor = from + n;
	d->want_x = -1;
	d->changed = 1;
	relayout(d, from, n, to - from);
	/* With as many lines as before, what comes after this paragraph is
	 * where it was, and as it was. */
	last = TO_THE_END;
	if (d->nlines == lines) {
		for (end = d->caret; end < d->len && d->text[end] != '\n'; )
			end++;
		last = line_of(d, end);
	}
	refresh_lines(d, first, last);
}

static int prev_char(const Doc *d, int at)
{
	if (at > 0)
		at--;
	while (at > 0 && ((unsigned char)d->text[at] & 0xC0) == 0x80)
		at--;
	return at;
}

static int next_char(const Doc *d, int at)
{
	return at < d->len ? at + s8_utf8_len(d->text + at) : at;
}

static void copy(Doc *d)
{
	int from = d->caret < d->anchor ? d->caret : d->anchor;
	int to = d->caret < d->anchor ? d->anchor : d->caret;

	if (to > from)
		s8_scrap_set(d->text + from, to - from);
}

static void paste(Doc *d)
{
	int n = 0;
	char *text = s8_scrap_get(&n);

	if (text)
		insert(d, text, n);
	free(text);
}

static int is_word(char c)
{
	return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
	       (c >= 'A' && c <= 'Z') || c == '_' || c == '\'' ||
	       (unsigned char)c >= 0x80;
}

/* ---- the mouse and the keyboard ---- */

static void mouse(Doc *d, S8Event *ev)
{
	int x = ev->x, y = ev->y;
	int at = at_point(d, x, y);
	int low = d->caret < d->anchor ? d->caret : d->anchor;
	int high = d->caret < d->anchor ? d->anchor : d->caret;

	if (x >= text_area(d).w)
		return;
	if (ev->clicks >= 2) {
		/* The word that was clicked. */
		int a = at, b = at;

		while (a > 0 && is_word(d->text[a - 1]))
			a--;
		while (b < d->len && is_word(d->text[b]))
			b++;
		d->anchor = a;
		d->caret = b;
	} else {
		d->caret = at;
		if (!(ev->mods & S8_MOD_SHIFT))
			d->anchor = at;
	}
	d->want_x = -1;
	caret_show();
	/* What was selected, and what is now. */
	if (d->caret < low)
		low = d->caret;
	if (d->anchor < low)
		low = d->anchor;
	if (d->caret > high)
		high = d->caret;
	if (d->anchor > high)
		high = d->anchor;
	redraw_lines(d, line_of(d, low), line_of(d, high));
	/* Dragging selects; past the top or bottom, it scrolls as well. */
	while (s8_track(d->win, &x, &y, 60)) {
		int h = text_area(d).h;
		int scroll = d->scroll;

		if (y < 0)
			d->scroll -= line_height();
		else if (y >= h)
			d->scroll += line_height();
		if (d->scroll < 0)
			d->scroll = 0;
		place_bar(d);
		at = at_point(d, x, y < 0 ? 0 : y >= h ? h - 1 : y);
		if (d->scroll != scroll) {
			d->caret = at;
			s8_invalidate_all(d->win);
		} else if (at != d->caret) {
			int was = d->caret;

			d->caret = at;
			redraw_lines(d, line_of(d, was < at ? was : at),
				     line_of(d, was < at ? at : was));
		}
	}
}

static void move_caret(Doc *d, int to, int extend)
{
	int low = d->caret < d->anchor ? d->caret : d->anchor;
	int high = d->caret < d->anchor ? d->anchor : d->caret;

	d->caret = to;
	if (!extend)
		d->anchor = to;
	/* From what was selected to where the caret is now. */
	refresh_lines(d, line_of(d, low < to ? low : to),
		      line_of(d, high > to ? high : to));
}

/* Up or down by a number of lines, keeping to the same column. */
static void move_lines(Doc *d, int by, int extend)
{
	int line = line_of(d, d->caret) + by;
	int x, y;

	if (d->want_x < 0)
		d->want_x = x_of(d, d->caret);
	if (line < 0) {
		move_caret(d, 0, extend);
		return;
	}
	if (line >= d->nlines) {
		move_caret(d, d->len, extend);
		return;
	}
	x = d->want_x;
	y = MARGIN + line * line_height() - d->scroll;
	move_caret(d, at_point(d, x + MARGIN, y), extend);
	d->want_x = x;
}

static int key(Doc *d, S8Event *ev)
{
	int shift = ev->mods & S8_MOD_SHIFT;
	int from = d->caret < d->anchor ? d->caret : d->anchor;
	int to = d->caret < d->anchor ? d->anchor : d->caret;
	int page = text_area(d).h / line_height() - 1;
	char utf8[4];
	int n = 0;

	if (ev->mods & S8_MOD_CMD)
		return 0;
	switch (ev->key) {
	case S8_KEY_LEFT:
		move_caret(d, !shift && from != to ? from :
			   prev_char(d, d->caret), shift);
		break;
	case S8_KEY_RIGHT:
		move_caret(d, !shift && from != to ? to :
			   next_char(d, d->caret), shift);
		break;
	case S8_KEY_UP:
		move_lines(d, -1, shift);
		return 1;
	case S8_KEY_DOWN:
		move_lines(d, 1, shift);
		return 1;
	case S8_KEY_PAGE_UP:
		move_lines(d, -page, shift);
		return 1;
	case S8_KEY_PAGE_DOWN:
		move_lines(d, page, shift);
		return 1;
	case S8_KEY_HOME:
		move_caret(d, d->lines[line_of(d, d->caret)], shift);
		break;
	case S8_KEY_END:
		move_caret(d, line_end(d, line_of(d, d->caret)), shift);
		break;
	case S8_KEY_BACKSPACE:
		if (from == to)
			d->anchor = prev_char(d, d->caret);
		insert(d, "", 0);
		break;
	case S8_KEY_DELETE:
		if (from == to)
			d->anchor = next_char(d, d->caret);
		insert(d, "", 0);
		break;
	case S8_KEY_RETURN:
	case S8_KEY_ENTER:
		insert(d, "\n", 1);
		break;
	case S8_KEY_TAB:
		insert(d, "\t", 1);
		break;
	case S8_KEY_NONE:
		if (ev->ch < 0x20 || ev->ch == 0x7F)
			return 0;
		if (ev->ch < 0x80) {
			utf8[n++] = ev->ch;
		} else if (ev->ch < 0x800) {
			utf8[n++] = 0xC0 | ev->ch >> 6;
			utf8[n++] = 0x80 | (ev->ch & 0x3F);
		} else {
			utf8[n++] = 0xE0 | ev->ch >> 12;
			utf8[n++] = 0x80 | (ev->ch >> 6 & 0x3F);
			utf8[n++] = 0x80 | (ev->ch & 0x3F);
		}
		insert(d, utf8, n);
		break;
	default:
		return 0;
	}
	d->want_x = -1;
	return 1;
}

static void scrolled(S8Control *c, int part)
{
	Doc *d = c->win->user;
	int page = text_area(d).h - line_height();
	long value = c->value;

	switch (part) {
	case S8_SB_UP:
		value -= line_height();
		break;
	case S8_SB_DOWN:
		value += line_height();
		break;
	case S8_SB_PAGE_UP:
		value -= page;
		break;
	case S8_SB_PAGE_DOWN:
		value += page;
		break;
	}
	s8_control_value(c, value);
	d->scroll = c->value;
	s8_invalidate(d->win, text_area(d));
}

/* ---- documents ---- */

static Doc *front_doc(void)
{
	Doc *d;

	for (d = docs; d; d = d->next)
		if (d->win->active)
			return d;
	return docs;
}

static void update_menus(void)
{
	static int sent = -1;
	Doc *d = front_doc();
	int state = (d != 0) | (d && d->changed) << 1 | font_choice << 2;
	int i;

	if (state == sent)
		return;
	sent = state;
	for (i = 0; i < 8; i++)
		if (file_items[i].id == F_CLOSE || file_items[i].id == F_SAVE ||
		    file_items[i].id == F_SAVE_AS)
			file_items[i].flags = d ? 0 : S8_MI_DISABLED;
	for (i = 2; i < 7; i++)
		edit_items[i].flags = d ? 0 : S8_MI_DISABLED;
	for (i = 0; i < 3; i++)
		font_items[i].flags = font_items[i].id == font_choice ?
				      S8_MI_CHECKED : 0;
	s8_menus(menus, 3);
}

static int doc_event(S8Window *w, S8Event *ev);

static Doc *doc_new(const char *title)
{
	static int opened;
	Doc *d = calloc(1, sizeof(*d));
	int small = s8_screen_w() < 600;
	int width = small ? 360 : 440, height = small ? 220 : 300;

	if (!d)
		return 0;
	snprintf(d->title, sizeof(d->title), "%s", title);
	d->want_x = -1;
	d->text = malloc(4096);
	d->room = d->text ? 4096 : 0;
	d->win = s8_window_new(S8_WIN_DOCUMENT,
			       S8_WF_CLOSE | S8_WF_ZOOM | S8_WF_COLLAPSE |
			       S8_WF_GROW,
			       (small ? 30 : 90) + 18 * (opened % 5),
			       S8_MENUBAR_H + S8_TITLE_H + (small ? 14 : 36) +
			       18 * (opened % 5),
			       width, height, title);
	if (!d->win || !d->text) {
		free(d->text);
		free(d);
		return 0;
	}
	opened++;
	d->win->user = d;
	d->win->draw = draw;
	d->win->event = doc_event;
	d->lit = d->win->active;
	d->bar = s8_scrollbar(d->win, s8_rect(0, 0, 16, 16), 1, scrolled);
	s8_window_limits(d->win, 160, 100, 0, 0);
	d->next = docs;
	docs = d;
	layout(d);
	place_bar(d);
	return d;
}

static void doc_free(Doc *d)
{
	Doc **link;

	for (link = &docs; *link; link = &(*link)->next) {
		if (*link == d) {
			*link = d->next;
			break;
		}
	}
	s8_window_free(d->win);
	free(d->text);
	free(d->lines);
	free(d);
	update_menus();
}

static const char *name_of(const char *path)
{
	const char *slash = strrchr(path, '/');

	return slash ? slash + 1 : path;
}

static void complain(const char *what, const char *name, const char *why)
{
	char text[400];

	snprintf(text, sizeof(text), "%s " LQ "%s" RQ "%s%s.", what, name,
		 why ? ": " : "", why ? why : "");
	s8_alert("alert_caution", text, "OK", 0, 0);
}

static Doc *doc_open(const char *path)
{
	struct stat st;
	Doc *d;
	char *text;
	int fd, n, i, j;

	for (d = docs; d; d = d->next) {
		if (!strcmp(d->path, path)) {
			s8_window_front(d->win);
			return d;
		}
	}
	fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0 || fstat(fd, &st)) {
		complain("Could not open", name_of(path), strerror(errno));
		if (fd >= 0)
			close(fd);
		return 0;
	}
	if (st.st_size > MAX_BYTES) {
		complain("Could not open", name_of(path),
			 "it is too long for SimpleText");
		close(fd);
		return 0;
	}
	text = malloc(st.st_size + 4096);
	n = text ? read(fd, text, st.st_size) : -1;
	close(fd);
	if (n < 0) {
		complain("Could not read", name_of(path), strerror(errno));
		free(text);
		return 0;
	}
	/* Lines may end the Macintosh way, or the DOS way: make them ours. */
	for (i = 0, j = 0; i < n; i++) {
		if (text[i] == '\r') {
			text[j++] = '\n';
			if (i + 1 < n && text[i + 1] == '\n')
				i++;
		} else {
			text[j++] = text[i];
		}
	}
	d = doc_new(name_of(path));
	if (!d) {
		free(text);
		return 0;
	}
	free(d->text);
	d->text = text;
	d->len = j;
	d->room = st.st_size + 4096;
	snprintf(d->path, sizeof(d->path), "%s", path);
	layout(d);
	place_bar(d);
	s8_window_show(d->win, 1);
	update_menus();
	return d;
}

static int doc_write(Doc *d, const char *path)
{
	char dir[512];
	char *slash;
	int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	int ok;

	if (fd < 0) {
		complain("Could not save", name_of(path), strerror(errno));
		return -1;
	}
	ok = write(fd, d->text, d->len) == d->len;
	if (close(fd))
		ok = 0;
	if (!ok) {
		complain("Could not save", name_of(path), strerror(errno));
		return -1;
	}
	/* Saved again where it already is, path is d->path itself. */
	if (path != d->path)
		snprintf(d->path, sizeof(d->path), "%s", path);
	snprintf(d->title, sizeof(d->title), "%s", name_of(d->path));
	s8_window_title(d->win, d->title);
	d->changed = 0;
	/* The Finder may have the folder open: it should see the file. */
	snprintf(dir, sizeof(dir), "%s", d->path);
	slash = strrchr(dir, '/');
	if (slash && slash != dir)
		*slash = 0;
	s8_send("", S8_AE_REFRESH, dir);
	update_menus();
	return 0;
}

/* Asks for a name and saves under it, beside where the document is or in
 * the Documents folder. Returns 0 if it was saved. */
static int doc_save_as(Doc *d)
{
	char name[64], path[600], dir[512];
	char *slash;

	snprintf(name, sizeof(name), "%s", d->title);
	if (s8_ask("Save this document as:", name, sizeof(name), "Save",
		   "Cancel") != 1 || !name[0])
		return -1;
	if (strchr(name, '/') || name[0] == '.') {
		complain("The name", name, "cannot be used: no slashes, and "
			 "no period at the start");
		return -1;
	}
	if (d->path[0]) {
		snprintf(dir, sizeof(dir), "%s", d->path);
		slash = strrchr(dir, '/');
		if (slash)
			*slash = 0;
	} else {
		snprintf(dir, sizeof(dir), "%s/Documents",
			 strcmp(s8_root(), "/") ? s8_root() : "");
		mkdir(dir, 0755);
	}
	snprintf(path, sizeof(path), "%s/%s", dir, name);
	if (strcmp(path, d->path) && !access(path, F_OK)) {
		char text[200];

		snprintf(text, sizeof(text), "Replace the existing " LQ "%s" RQ
			 "?", name);
		if (s8_alert("alert_caution", text, "Replace", "Cancel", 0) != 1)
			return -1;
	}
	return doc_write(d, path);
}

static int doc_save(Doc *d)
{
	return d->path[0] ? doc_write(d, d->path) : doc_save_as(d);
}

/* Closes a document, asking first if it has changes. Returns 0 if it was
 * closed. */
static int doc_close(Doc *d)
{
	char text[200];
	int answer;

	if (d->changed) {
		snprintf(text, sizeof(text), "Save changes to the document "
			 LQ "%s" RQ " before closing?", d->title);
		s8_window_front(d->win);
		answer = s8_alert("alert_caution", text, "Save", "Cancel",
				  "Don\xE2\x80\x99t Save");
		if (answer == 2)
			return -1;
		if (answer == 1 && doc_save(d))
			return -1;
	}
	doc_free(d);
	return 0;
}

static void do_new(void)
{
	char title[32];
	Doc *d;

	if (untitled++)
		snprintf(title, sizeof(title), "untitled %d", untitled);
	else
		strcpy(title, "untitled");
	d = doc_new(title);
	if (d)
		s8_window_show(d->win, 1);
	update_menus();
}

static void do_open(void)
{
	char path[400];

	snprintf(path, sizeof(path), "%s/Documents/",
		 strcmp(s8_root(), "/") ? s8_root() : "");
	if (s8_ask("Open the document at:", path, sizeof(path), "Open",
		   "Cancel") == 1 && path[0])
		doc_open(path);
}

static void do_quit(void)
{
	while (docs)
		if (doc_close(docs))
			return;		/* thought better of it */
	s8_quit();
}

static void set_font(int choice)
{
	Doc *d;

	font_choice = choice;
	font = choice == T_SYSTEM ? s8_font_system() :
	       choice == T_FIXED ? s8_font_mono() : s8_font_small();
	for (d = docs; d; d = d->next) {
		layout(d);
		place_bar(d);
		s8_invalidate_all(d->win);
	}
	caret_show();
	update_menus();
}

static int doc_event(S8Window *w, S8Event *ev)
{
	Doc *d = w->user;

	switch (ev->type) {
	case S8_EV_MOUSE_DOWN:
		mouse(d, ev);
		return 1;
	case S8_EV_MOUSE_MOVE:
		s8_cursor(ev->x < text_area(d).w ? S8_CURSOR_IBEAM
						 : S8_CURSOR_ARROW);
		return 1;
	case S8_EV_KEY:
		if (key(d, ev))
			update_menus();
		return 1;
	case S8_EV_CLOSE:
		doc_close(d);
		return 1;
	case S8_EV_SIZED:
		layout(d);
		place_bar(d);
		return 1;
	case S8_EV_ACTIVE:
	case S8_EV_IDLE:
		/* The selection is lit and the caret shown only in the
		 * window in front: those lines change, and no others. */
		if (d->lit != w->active) {
			int low = d->caret < d->anchor ? d->caret : d->anchor;
			int high = d->caret < d->anchor ? d->anchor : d->caret;

			d->lit = w->active;
			caret_show();
			redraw_lines(d, line_of(d, low), line_of(d, high));
		}
		update_menus();
		return 1;
	}
	return 0;
}

static void menu(int item)
{
	Doc *d = front_doc();

	switch (item) {
	case F_NEW:
		do_new();
		return;
	case F_OPEN:
		do_open();
		return;
	case F_QUIT:
		do_quit();
		return;
	case T_SMALL:
	case T_SYSTEM:
	case T_FIXED:
		set_font(item);
		return;
	}
	if (!d)
		return;
	switch (item) {
	case F_CLOSE:
		doc_close(d);
		break;
	case F_SAVE:
		doc_save(d);
		break;
	case F_SAVE_AS:
		doc_save_as(d);
		break;
	case E_CUT:
		copy(d);
		insert(d, "", 0);
		break;
	case E_COPY:
		copy(d);
		break;
	case E_PASTE:
		paste(d);
		break;
	case E_CLEAR:
		insert(d, "", 0);
		break;
	case E_SELECT_ALL:
		d->anchor = 0;
		d->caret = d->len;
		s8_invalidate_all(d->win);
		break;
	}
	update_menus();
}

static int app_event(S8Event *ev)
{
	switch (ev->type) {
	case S8_EV_MENU:
		menu(ev->item);
		return 1;
	case S8_EV_APP:
		if (ev->what == S8_AE_OPEN) {
			doc_open(ev->text);
			return 1;
		}
		if (ev->what == S8_AE_QUIT) {
			do_quit();
			return 1;
		}
		break;
	}
	return 0;
}

static void blink(void)
{
	Doc *d = front_doc();

	caret_on = !caret_on;
	if (d && d->win->active && d->caret == d->anchor) {
		int line = line_of(d, d->caret);

		s8_invalidate(d->win,
			      s8_rect(MARGIN + x_of(d, d->caret) - 2,
				      MARGIN + line * line_height() - d->scroll,
				      4, line_height()));
	}
}

int main(int argc, char **argv)
{
	if (s8_init("SimpleText", "simpletext", 0)) {
		fprintf(stderr, "SimpleText: the window server is not "
			"running\n");
		return 1;
	}
	font = s8_font_small();
	s8_on_event(app_event);
	s8_on_idle(blink, BLINK_MS);
	update_menus();
	if (argc > 1)
		doc_open(argv[1]);
	if (!docs)
		do_new();
	s8_run();
	return 0;
}
