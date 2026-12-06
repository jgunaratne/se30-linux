/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Write: a word processor.
 *
 *   Write [FILE]
 *
 * There is one document at a time, in a window as wide as its text: a
 * column of six inches under a ruler. Type has a font, a size and a style,
 * which the Font and Style menus give to what is selected, or, with
 * nothing selected, to what is typed next. Paragraphs are set left,
 * centered, right or to both margins, with their lines single, one and a
 * half or double spaced, and are indented with the ruler's markers.
 *
 * Documents are kept as Rich Text (rtf.c). A file of plain text opens as
 * a new document with the file's name: saving that asks where, so that a
 * text file is not made into something else behind its owner's back.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

#include "write.h"

#define DOTS		"\xE2\x80\xA6"
#define LQ		"\xE2\x80\x9C"
#define RQ		"\xE2\x80\x9D"

#define WIN_W		(MARGIN + COL_W + MARGIN + 15)
#define MAX_BYTES	(256 * 1024)	/* of text in a document */
#define MAX_FILE	(4 * MAX_BYTES)	/* and of file that it may come in */
#define BLINK_MS	500
#define SCROLL_STEP	12		/* a line of ordinary text */
#define TO_THE_END	0x3FFFFFFF	/* as a last line: all there are */

enum { M_FILE = 1, M_EDIT, M_SEARCH, M_FORMAT, M_FONT, M_STYLE };
enum {
	F_NEW = 1, F_OPEN, F_CLOSE, F_SAVE, F_SAVE_AS, F_SAVE_TEXT, F_QUIT,
	E_UNDO, E_CUT, E_COPY, E_PASTE, E_CLEAR, E_SELECT_ALL,
	S_FIND, S_AGAIN, S_CHANGE,
	P_ALIGN,			/* and the alignments after it */
	P_SPACE = P_ALIGN + 4,		/* and the spacings */
	N_FONT = P_SPACE + 3,		/* and the fonts */
	Y_PLAIN = N_FONT + FONT_COUNT, Y_BOLD, Y_ITALIC, Y_UNDERLINE,
	Y_OUTLINE, Y_SHADOW, Y_SMALL, Y_LARGE,
};

static S8Item file_items[] = {
	{ F_NEW, "New", 'N' },
	{ F_OPEN, "Open" DOTS, 'O' },
	{ 0, "" },
	{ F_CLOSE, "Close", 'W' },
	{ F_SAVE, "Save", 'S' },
	{ F_SAVE_AS, "Save As" DOTS },
	{ F_SAVE_TEXT, "Save As Text" DOTS },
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
};

static S8Item search_items[] = {
	{ S_FIND, "Find" DOTS, 'F' },
	{ S_AGAIN, "Find Again", 'G' },
	{ 0, "" },
	{ S_CHANGE, "Change All" DOTS },
};

static S8Item format_items[] = {
	{ P_ALIGN + ALIGN_LEFT, "Align Left" },
	{ P_ALIGN + ALIGN_CENTER, "Center" },
	{ P_ALIGN + ALIGN_RIGHT, "Align Right" },
	{ P_ALIGN + ALIGN_FULL, "Justify" },
	{ 0, "" },
	{ P_SPACE + SPACE_SINGLE, "Single Space" },
	{ P_SPACE + SPACE_HALF, "One and a Half Space" },
	{ P_SPACE + SPACE_DOUBLE, "Double Space" },
};

static S8Item font_items[] = {
	{ N_FONT + FONT_SMALL, "Small" },
	{ N_FONT + FONT_SYSTEM, "System" },
	{ N_FONT + FONT_FIXED, "Fixed Width" },
};

static S8Item style_items[] = {
	{ Y_PLAIN, "Plain", 'T' },
	{ Y_BOLD, "Bold", 'B' },
	{ Y_ITALIC, "Italic", 'I' },
	{ Y_UNDERLINE, "Underline", 'U' },
	{ Y_OUTLINE, "Outline" },
	{ Y_SHADOW, "Shadow" },
	{ 0, "" },
	{ Y_SMALL, "Regular Size" },
	{ Y_LARGE, "Double Size" },
};

#define COUNT(a) ((int)(sizeof(a) / sizeof((a)[0])))

static S8Menu menus[] = {
	{ M_FILE, "File", file_items, COUNT(file_items) },
	{ M_EDIT, "Edit", edit_items, COUNT(edit_items) },
	{ M_SEARCH, "Search", search_items, COUNT(search_items) },
	{ M_FORMAT, "Format", format_items, COUNT(format_items) },
	{ M_FONT, "Font", font_items, COUNT(font_items) },
	{ M_STYLE, "Style", style_items, COUNT(style_items) },
};

/* ---- what there is ---- */

S8Window *win;
Content doc;
int caret, anchor;
int scroll;
int caret_on = 1;

static S8Control *bar;
static char path[512];		/* empty until it has been saved */
static char folder[512];	/* where it is kept, or was brought from */
static char title[S8_TITLE_MAX] = "untitled";
static int changed;		/* since it was last saved */
static int want_x = -1;		/* how far across Up and Down try to keep */
static int lit;			/* drawn as the window in front is */
static Para ruler_shows;	/* the format the ruler was last drawn for */

/* A face chosen with nothing selected to give it to: what is typed next
 * where the caret is has it. Moving the caret forgets it. */
static Face pending;
static int have_pending;

/* The document as it was before the last change, for Undo, which swaps
 * the two. Typing on without a pause is one change, and so is deleting
 * on. */
static Content undo;
static int undo_caret, undo_anchor;
static int have_undo;
enum { STREAK_NONE, STREAK_TYPING, STREAK_ERASING };
static int streak, streak_at;

/* What was last cut or copied, with its looks. The system's clipboard
 * carries only the characters: while those are still the same as these,
 * Paste puts this back, looks and all. */
static Content clip;
static int have_clip;

static char find_text[64], change_text[64];

static void update_menus(void);
static void blink(void);

static int low(void)
{
	return caret < anchor ? caret : anchor;
}

static int high(void)
{
	return caret < anchor ? anchor : caret;
}

/* ---- where things are ---- */

void selected_paras(int *first, int *last)
{
	int to = high();

	/* A selection that stops just after a paragraph's end does not
	 * touch the next one. */
	if (to > low() && doc.text[to - 1] == '\n')
		to--;
	*first = lines[line_of(low())].para;
	*last = lines[line_of(to)].para;
}

/* The face that typing has where the caret is: the one chosen for it, or
 * that of what is selected, or of the character before. */
static Face caret_face(void)
{
	if (have_pending)
		return pending;
	if (caret != anchor)
		return content_face(&doc, low());
	return content_face(&doc, caret > 0 ? caret - 1 : 0);
}

static int para_first_line(int line)
{
	while (line > 0 && lines[line - 1].para == lines[line].para)
		line--;
	return line;
}

/* The last line of the paragraphs from the one a line is of up to
 * another. */
static int para_last_line(int line, int para)
{
	while (line + 1 < nlines && lines[line + 1].para <= para)
		line++;
	return line;
}

static void place_bar(void)
{
	S8Rect area = text_area();
	int max = TOP_GAP + doc_height + TOP_GAP - area.h;

	if (max < 0)
		max = 0;
	if (scroll > max)
		scroll = max;
	if (scroll < 0)
		scroll = 0;
	s8_control_place(bar, s8_rect(win->w - 15, RULER_H - 1, 16,
				      win->h - RULER_H - 14));
	s8_control_range(bar, max, area.h);
	s8_control_value(bar, scroll);
}

/* Scrolls so that the caret is in the window. */
static void reveal(void)
{
	int line = line_of(caret);
	int top = line ? TOP_GAP + lines[line].y : 0;
	int bottom = TOP_GAP + lines[line].y + lines[line].height;
	int h = text_area().h;

	if (line == nlines - 1)
		bottom += TOP_GAP;
	if (top < scroll)
		scroll = top;
	else if (bottom > scroll + h)
		scroll = bottom - h;
	place_bar();
}

/* The caret shows at once, and for a full beat, wherever it has just been
 * put: it does not vanish under the hand that is typing. */
static void caret_show(void)
{
	caret_on = 1;
	s8_on_idle(blink, BLINK_MS);
}

static void blink(void)
{
	caret_on = !caret_on;
	if (win->active && caret == anchor) {
		int line = line_of(caret);
		S8Rect r = s8_rect(MARGIN + pos_x(caret) - 2,
				   RULER_H + TOP_GAP - scroll + lines[line].y,
				   4, lines[line].body);

		r = s8_rect_intersect(r, text_area());
		if (!s8_rect_empty(r))
			s8_invalidate(win, r);
	}
}

/* The ruler shows the format of the first paragraph selected: drawn again
 * when that is another format than it shows. */
static void ruler_check(void)
{
	int first, last;

	selected_paras(&first, &last);
	if (para_same(&doc.paras[first], &ruler_shows))
		return;
	ruler_shows = doc.paras[first];
	s8_invalidate(win, s8_rect(0, 0, win->w, RULER_H));
}

/*
 * After the caret has moved or the text changed: has the lines from first
 * to last drawn again, or all that shows, if keeping the caret in sight
 * took scrolling; and sees that the ruler and the menus say what is so
 * where the caret now is.
 */
static void refresh(int first, int last)
{
	int was = scroll;

	caret_show();
	reveal();
	if (scroll != was)
		s8_invalidate(win, text_area());
	else
		redraw_lines(first, last);
	ruler_check();
	update_menus();
}

/* The same when everything may have changed. */
static void refresh_all(void)
{
	place_bar();
	s8_invalidate(win, text_area());
	refresh(0, TO_THE_END);
}

static void draw(S8Window *w, S8Surface *s, S8Rect dirty)
{
	draw_ruler(s, dirty);
	draw_text(s, dirty);
	s8_fill(s, s8_rect(w->w - 15, w->h - 15, 15, 15), s8_theme()->face);
}

/* ---- changing the text ---- */

static void remember(void)
{
	have_undo = !content_copy(&undo, &doc);
	undo_caret = caret;
	undo_anchor = anchor;
	streak = STREAK_NONE;
}

static void do_undo(void)
{
	Content now = doc;
	int c = caret, a = anchor;

	if (!have_undo)
		return;
	doc = undo;
	undo = now;
	caret = undo_caret;
	anchor = undo_anchor;
	undo_caret = c;
	undo_anchor = a;
	have_pending = 0;
	streak = STREAK_NONE;
	want_x = -1;
	changed = 1;
	layout_all();
	refresh_all();
}

static int count_ends(const char *text, int n)
{
	int i, ends = 0;

	for (i = 0; i < n; i++)
		ends += text[i] == '\n';
	return ends;
}

/*
 * Puts something where the bytes from one place to another were, and the
 * caret after it: n bytes of text in a face, or else a piece that has its
 * own looks. Only the paragraphs that this touches are set out again, and
 * only the lines that can have changed are drawn again.
 */
static void replace(int from, int to, const char *text, int n, Face face,
		    const Content *piece)
{
	int first = line_of(from), para = lines[first].para;
	int gone = count_ends(doc.text + from, to - from);
	int came = piece ? piece->nparas - 1 : count_ends(text, n);
	int was_lines = nlines, was_height = doc_height, last = TO_THE_END;

	if (piece)
		n = piece->len;
	if (doc.len - (to - from) + n > MAX_BYTES) {
		s8_beep();
		return;
	}
	content_delete(&doc, from, to);
	if (piece ? content_paste(&doc, from, piece) :
		    content_insert(&doc, from, text, n, face)) {
		/* No memory for it: what was selected is gone, which Undo
		 * can bring back, and nothing is in its place. */
		s8_beep();
		n = came = 0;
	}
	layout_change(para, 1 + gone, 1 + came, n - (to - from));
	caret = anchor = from + n;
	changed = 1;
	want_x = -1;
	have_pending = 0;
	/* With as many lines as before, in as much room, what comes after
	 * these paragraphs is where it was; and at the end of the document,
	 * if it only grew, there is nothing below it to erase. A word may
	 * have moved up to the line before the first of them, though. */
	if (nlines == was_lines && doc_height == was_height)
		last = para_last_line(line_of(caret), para + came);
	else if (para + came == doc.nparas - 1 && doc_height >= was_height)
		last = nlines - 1;
	refresh(first - 1, last);
}

static void type_text(const char *text, int n)
{
	Face face = caret_face();

	if (caret != anchor || streak != STREAK_TYPING || streak_at != caret)
		remember();
	replace(low(), high(), text, n, face, 0);
	streak = STREAK_TYPING;
	streak_at = caret;
}

static int prev_char(int at)
{
	if (at > 0)
		at--;
	while (at > 0 && ((unsigned char)doc.text[at] & 0xC0) == 0x80)
		at--;
	return at;
}

static int next_char(int at)
{
	return at < doc.len ? at + s8_utf8_len(doc.text + at) : at;
}

/* Deletes what is selected; or, with nothing selected, the character
 * before the caret or the one after it. */
static void erase(int forward)
{
	int from = low(), to = high();

	if (from != to) {
		remember();
	} else {
		if (forward)
			to = next_char(to);
		else
			from = prev_char(from);
		if (from == to)
			return;
		if (streak != STREAK_ERASING || streak_at != caret)
			remember();
	}
	replace(from, to, "", 0, plain_face, 0);
	streak = STREAK_ERASING;
	streak_at = caret;
}

/* Selects from one place to another, the caret being at the second. */
static void select_range(int new_anchor, int new_caret)
{
	int from = low(), to = high();

	anchor = new_anchor;
	caret = new_caret;
	if (low() < from)
		from = low();
	if (high() > to)
		to = high();
	have_pending = 0;
	streak = STREAK_NONE;
	want_x = -1;
	refresh(line_of(from), line_of(to));
}

/* ---- faces and formats ---- */

static void add_style(Face *face, int bits)
{
	face->style |= bits;
	/* Outlined and shadowed are one or the other. */
	if (bits & S8_OUTLINE)
		face->style &= ~S8_SHADOW;
	if (bits & S8_SHADOW)
		face->style &= ~S8_OUTLINE;
}

static void drop_style(Face *face, int bits)
{
	face->style &= ~bits;
}

static void use_font(Face *face, int font)
{
	face->font = font;
}

static void use_scale(Face *face, int scale)
{
	face->scale = scale;
}

/* Sets out again the paragraphs from first to last, which have changed
 * in how they look but not in what they say, and shows them. */
static void reset_paras(int first, int last)
{
	int line = para_first_line(line_of(low()));
	int was_lines = nlines, was_height = doc_height;
	int to = TO_THE_END;

	changed = 1;
	layout_change(first, last - first + 1, last - first + 1, 0);
	if (nlines == was_lines && doc_height == was_height)
		to = para_last_line(line, last);
	else if (last == doc.nparas - 1 && doc_height >= was_height)
		to = nlines - 1;
	refresh(line, to);
}

/* Changes the face of what is selected, or of what will be typed. */
static void restyle(void (*change)(Face *face, int arg), int arg)
{
	int first, last;

	if (caret == anchor) {
		pending = caret_face();
		change(&pending, arg);
		have_pending = 1;
		update_menus();
		return;
	}
	remember();
	if (content_restyle(&doc, low(), high(), change, arg)) {
		s8_beep();
		return;
	}
	selected_paras(&first, &last);
	reset_paras(first, last);
}

void change_paras(void (*fn)(Para *para, int arg), int arg)
{
	int first, last, i;

	selected_paras(&first, &last);
	remember();
	for (i = first; i <= last; i++)
		fn(&doc.paras[i], arg);
	reset_paras(first, last);
}

static void set_align(Para *para, int align)
{
	para->align = align;
}

static void set_spacing(Para *para, int spacing)
{
	para->spacing = spacing;
}

/* ---- the clipboard ---- */

static void do_copy(void)
{
	if (caret == anchor)
		return;
	have_clip = !content_slice(&clip, &doc, low(), high());
	s8_scrap_set(doc.text + low(), high() - low());
}

static void do_clear(void)
{
	if (caret == anchor)
		return;
	remember();
	replace(low(), high(), "", 0, plain_face, 0);
}

static void do_paste(void)
{
	int n = 0, shown, m;
	char *text = s8_scrap_get(&n), *clean;

	if (!text)
		return;
	/* The clipboard takes only so much: the rest of ours it may not
	 * have. */
	shown = clip.len < S8_SCRAP_MAX ? clip.len : S8_SCRAP_MAX;
	if (have_clip && n == shown && !memcmp(text, clip.text, n)) {
		remember();
		replace(low(), high(), 0, 0, plain_face, &clip);
	} else if ((clean = utf8_clean(text, n, &m))) {
		Face face = caret_face();

		remember();
		replace(low(), high(), clean, m, face, 0);
		free(clean);
	}
	free(text);
}

/* ---- finding ---- */

static int same_letter(char a, char b)
{
	if (a >= 'A' && a <= 'Z')
		a += 'a' - 'A';
	if (b >= 'A' && b <= 'Z')
		b += 'a' - 'A';
	return a == b;
}

/* Where the text sought next is, from start on: -1 if nowhere. Capitals
 * and small letters are the same to it. */
static int find_from(int start)
{
	int n = strlen(find_text), i, k;

	for (i = start; n && i + n <= doc.len; i++) {
		for (k = 0; k < n &&
			    same_letter(doc.text[i + k], find_text[k]); )
			k++;
		if (k == n)
			return i;
	}
	return -1;
}

static void find_next(void)
{
	int at = find_from(high());

	if (at < 0)
		at = find_from(0);	/* and round again from the top */
	if (at < 0) {
		s8_beep();
		return;
	}
	select_range(at, at + strlen(find_text));
}

static void do_find(void)
{
	if (s8_ask("Find:", find_text, sizeof(find_text), "Find",
		   "Cancel") != 1)
		return;
	update_menus();
	find_next();
}

static void do_change_all(void)
{
	char text[80];
	char *with;
	int n, m, at = 0, last = 0, count = 0;

	if (s8_ask("Change every:", find_text, sizeof(find_text), "Next",
		   "Cancel") != 1 || !find_text[0])
		return;
	if (s8_ask("To:", change_text, sizeof(change_text), "Change All",
		   "Cancel") != 1)
		return;
	n = strlen(find_text);
	with = utf8_clean(change_text, strlen(change_text), &m);
	if (!with)
		return;
	while ((at = find_from(at)) >= 0 && doc.len - n + m <= MAX_BYTES) {
		Face face = content_face(&doc, at);

		if (!count++)
			remember();
		content_delete(&doc, at, at + n);
		if (content_insert(&doc, at, with, m, face))
			break;
		at += m;
		last = at;
	}
	free(with);
	update_menus();
	if (!count) {
		s8_beep();
		return;
	}
	caret = anchor = last;
	have_pending = 0;
	want_x = -1;
	changed = 1;
	layout_all();
	refresh_all();
	snprintf(text, sizeof(text), "Changed in %d place%s.", count,
		 count == 1 ? "" : "s");
	s8_alert("alert_note", text, "OK", 0, 0);
}

/* ---- the mouse and the keyboard ---- */

/* The place in the text nearest a point in the window. */
static int at_point(int x, int y)
{
	int down = y - (RULER_H + TOP_GAP - scroll);
	int line = down < 0 ? 0 : line_at(down);

	if (line == nlines - 1 && down >= lines[line].y + lines[line].height)
		return doc.len;
	return pos_at(line, x - MARGIN);
}

static int is_word(char c)
{
	return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
	       (c >= 'A' && c <= 'Z') || c == '_' || c == '\'' ||
	       (unsigned char)c >= 0x80;
}

/* What a click at a place picks out by itself: for one click the place,
 * for two the word there, for three the paragraph. */
static void pick(int at, int clicks, int *from, int *to)
{
	int a = at, b = at;

	if (clicks == 2) {
		while (a > 0 && is_word(doc.text[a - 1]))
			a--;
		while (b < doc.len && is_word(doc.text[b]))
			b++;
	} else if (clicks > 2) {
		while (a > 0 && doc.text[a - 1] != '\n')
			a--;
		while (b < doc.len && doc.text[b] != '\n')
			b++;
		if (b < doc.len)
			b++;
	}
	*from = a;
	*to = b;
}

static void mouse(S8Event *ev)
{
	int x = ev->x, y = ev->y, clicks = ev->clicks;
	int base_a, base_b, a, b, held = 1, first = 1;

	/* What the selection is stretched from: where it was begun, with
	 * Shift held; or else what this press picks out. */
	pick(at_point(x, y), clicks, &base_a, &base_b);
	if (ev->mods & S8_MOD_SHIFT)
		base_a = base_b = anchor;
	have_pending = 0;
	streak = STREAK_NONE;
	want_x = -1;
	caret_show();
	/* Dragging selects; past the top or bottom, it scrolls as well. */
	while (held) {
		int bottom = win->h, was = scroll;
		int new_anchor, new_caret, from = low(), to = high();

		if (!first) {
			held = s8_track(win, &x, &y, 60);
			if (held && y < RULER_H)
				scroll -= SCROLL_STEP;
			else if (held && y >= bottom)
				scroll += SCROLL_STEP;
			place_bar();
		}
		first = 0;
		pick(at_point(x, y < RULER_H ? RULER_H :
			      y >= bottom ? bottom - 1 : y), clicks, &a, &b);
		if (a < base_a) {
			new_anchor = base_b;
			new_caret = a;
		} else {
			new_anchor = base_a;
			new_caret = b > base_b ? b : base_b;
		}
		if (scroll != was) {
			anchor = new_anchor;
			caret = new_caret;
			s8_invalidate(win, text_area());
			continue;
		}
		if (new_anchor == anchor && new_caret == caret)
			continue;
		/* The lines between where the caret was and is; or, with
		 * the other end moved too, all that was or is selected. */
		if (new_anchor == anchor) {
			from = caret < new_caret ? caret : new_caret;
			to = caret < new_caret ? new_caret : caret;
		} else {
			if (new_anchor < from)
				from = new_anchor;
			if (new_caret < from)
				from = new_caret;
			if (new_anchor > to)
				to = new_anchor;
			if (new_caret > to)
				to = new_caret;
		}
		anchor = new_anchor;
		caret = new_caret;
		redraw_lines(line_of(from), line_of(to));
	}
	ruler_check();
	update_menus();
}

/* To another line, keeping as near as can be to the same place across. */
static void move_to_line(int line, int extend)
{
	int x = want_x < 0 ? pos_x(caret) : want_x;
	int to = line < 0 ? 0 : line >= nlines ? doc.len : pos_at(line, x);

	select_range(extend ? anchor : to, to);
	want_x = x;
}

/* Up or down by about a windowful. */
static void move_page(int direction, int extend)
{
	int line = line_of(caret);
	int y = lines[line].y +
		direction * (text_area().h - lines[line].height);
	int to = y < 0 ? 0 : y >= doc_height ? nlines - 1 : line_at(y);

	/* Not to stay where it is: at the top or the bottom, right to the
	 * beginning or the end. */
	if (to == line)
		to += direction;
	move_to_line(to, extend);
}

static int key(S8Event *ev)
{
	int shift = ev->mods & S8_MOD_SHIFT;
	int from = low(), to = high(), line = line_of(caret);
	char utf8[4];

	if (ev->mods & S8_MOD_CMD)
		return 0;
	switch (ev->key) {
	case S8_KEY_LEFT:
		to = !shift && from != to ? from : prev_char(caret);
		select_range(shift ? anchor : to, to);
		break;
	case S8_KEY_RIGHT:
		to = !shift && from != to ? to : next_char(caret);
		select_range(shift ? anchor : to, to);
		break;
	case S8_KEY_UP:
		move_to_line(line - 1, shift);
		break;
	case S8_KEY_DOWN:
		move_to_line(line + 1, shift);
		break;
	case S8_KEY_PAGE_UP:
		move_page(-1, shift);
		break;
	case S8_KEY_PAGE_DOWN:
		move_page(1, shift);
		break;
	case S8_KEY_HOME:
		to = lines[line].start;
		select_range(shift ? anchor : to, to);
		break;
	case S8_KEY_END:
		to = line_stop(line);
		select_range(shift ? anchor : to, to);
		break;
	case S8_KEY_BACKSPACE:
		erase(0);
		break;
	case S8_KEY_DELETE:
		erase(1);
		break;
	case S8_KEY_RETURN:
	case S8_KEY_ENTER:
		type_text("\n", 1);
		break;
	case S8_KEY_TAB:
		type_text("\t", 1);
		break;
	case S8_KEY_NONE:
		if (ev->ch < 0x20 || ev->ch == 0x7F || ev->ch > 0x10FFFF ||
		    (ev->ch >= 0xD800 && ev->ch < 0xE000))
			return 0;
		type_text(utf8, utf8_put(utf8, ev->ch));
		break;
	default:
		return 0;
	}
	return 1;
}

static void scrolled(S8Control *c, int part)
{
	int page = text_area().h - SCROLL_STEP;
	long value = c->value;

	switch (part) {
	case S8_SB_UP:
		value -= SCROLL_STEP;
		break;
	case S8_SB_DOWN:
		value += SCROLL_STEP;
		break;
	case S8_SB_PAGE_UP:
		value -= page;
		break;
	case S8_SB_PAGE_DOWN:
		value += page;
		break;
	}
	s8_control_value(c, value);
	scroll = c->value;
	s8_invalidate(win, text_area());
}

/* ---- files ---- */

static const char *name_of(const char *p)
{
	const char *slash = strrchr(p, '/');

	return slash ? slash + 1 : p;
}

static void complain(const char *what, const char *name, const char *why)
{
	char text[400];

	snprintf(text, sizeof(text), "%s " LQ "%s" RQ "%s%s.", what, name,
		 why ? ": " : "", why ? why : "");
	s8_alert("alert_caution", text, "OK", 0, 0);
}

/* The folder a file is in. */
static void folder_of(const char *file)
{
	char *slash;

	snprintf(folder, sizeof(folder), "%s", file);
	slash = strrchr(folder, '/');
	if (!slash)
		strcpy(folder, ".");
	else if (slash != folder)
		*slash = 0;
	else
		slash[1] = 0;
}

/* The Finder may have the folder open: it should see what is new there. */
static void tell_finder(void)
{
	s8_send("", S8_AE_REFRESH, folder);
}

/* Starts afresh with whatever document is now in doc. */
static void reset(const char *new_path, const char *new_title)
{
	caret = anchor = 0;
	scroll = 0;
	want_x = -1;
	have_pending = 0;
	have_undo = 0;
	streak = STREAK_NONE;
	changed = 0;
	snprintf(path, sizeof(path), "%s", new_path);
	snprintf(title, sizeof(title), "%s", new_title);
	s8_window_title(win, title);
	layout_all();
	ruler_shows = doc.paras[0];
	s8_invalidate_all(win);
	refresh_all();
}

static int load(const char *from)
{
	Content fresh = { 0 };
	const char *why = 0;
	struct stat st;
	char *data = 0;
	int fd, n = -1, rich;

	fd = open(from, O_RDONLY | O_CLOEXEC);
	if (fd < 0 || fstat(fd, &st)) {
		why = strerror(errno);
	} else if (st.st_size > MAX_FILE) {
		why = "it is too long for Write";
	} else {
		data = malloc(st.st_size + 1);
		n = data ? read(fd, data, st.st_size) : -1;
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
	rich = n >= 5 && !memcmp(data, "{\\rtf", 5);
	if (rich ? rtf_read(data, n, &fresh) : plain_read(data, n, &fresh))
		why = "there is no memory";
	else if (fresh.len > MAX_BYTES)
		why = "it is too long for Write";
	free(data);
	if (why) {
		complain("Could not open", name_of(from), why);
		content_free(&fresh);
		return -1;
	}
	content_free(&doc);
	doc = fresh;
	folder_of(from);
	/* Only a document of our own kind is saved back where it was. */
	reset(rich ? from : "", name_of(from));
	return 0;
}

static int save_to(const char *to)
{
	if (rtf_write(to, &doc)) {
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

/*
 * Asks for a name to save under: in the folder the document is kept in
 * or came from, or else the Documents folder. Returns 0 with the whole of
 * where in to; or -1. Asks again before writing over a file, other than
 * the document's own unless even is set.
 */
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
	snprintf(to, size, "%s/%s", folder, name);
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

	if (ask_where("Save this document as:", title, 0, to, sizeof(to)))
		return -1;
	return save_to(to);
}

static int save(void)
{
	return path[0] ? save_to(path) : save_as();
}

/* A copy of the words alone, for programs that read nothing else. The
 * document stays the one it was. */
static void save_as_text(void)
{
	char to[600], suggest[64];
	int fd, ok;

	snprintf(suggest, sizeof(suggest), "%.50s text", title);
	if (ask_where("Save the text alone as:", suggest, 1, to, sizeof(to)))
		return;
	fd = open(to, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	ok = fd >= 0 && write(fd, doc.text, doc.len) == doc.len;
	if (fd >= 0 && close(fd))
		ok = 0;
	if (!ok) {
		complain("Could not save", name_of(to), strerror(errno));
		return;
	}
	tell_finder();
}

/* Before the document is let go of: asks whether to save what has
 * changed. Returns 0 if it may go. */
static int let_go(void)
{
	char text[200];
	int answer;

	if (!changed)
		return 0;
	snprintf(text, sizeof(text), "Save changes to the document " LQ "%s" RQ
		 " first?", title);
	answer = s8_alert("alert_caution", text, "Save", "Cancel",
			  "Don\xE2\x80\x99t Save");
	if (answer == 2)
		return -1;
	return answer == 1 ? save() : 0;
}

static void do_new(void)
{
	Content fresh;

	if (let_go())
		return;
	if (content_init(&fresh)) {
		s8_beep();
		return;
	}
	content_free(&doc);
	doc = fresh;
	folder[0] = 0;
	reset("", "untitled");
}

static void do_open(void)
{
	char from[400];

	snprintf(from, sizeof(from), "%s/Documents/",
		 strcmp(s8_root(), "/") ? s8_root() : "");
	if (s8_ask("Open the document at:", from, sizeof(from), "Open",
		   "Cancel") != 1 || !from[0] || let_go())
		return;
	load(from);
}

static void do_quit(void)
{
	if (!let_go())
		s8_quit();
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
	Face face = caret_face();
	int first, last, i;
	const Para *para;
	unsigned now;

	selected_paras(&first, &last);
	para = &doc.paras[first];
	now = have_undo | (caret != anchor) << 1 | (find_text[0] != 0) << 2 |
	      face.font << 3 | (face.scale > 1) << 5 |
	      (unsigned)face.style << 6 | para->align << 11 |
	      para->spacing << 13;
	if (now == sent)
		return;
	sent = now;
#define DIM(items, id, off) \
	set_flag(items, COUNT(items), id, S8_MI_DISABLED, off)
#define TICK(items, id, on) \
	set_flag(items, COUNT(items), id, S8_MI_CHECKED, on)
	DIM(edit_items, E_UNDO, !have_undo);
	DIM(edit_items, E_CUT, caret == anchor);
	DIM(edit_items, E_COPY, caret == anchor);
	DIM(edit_items, E_CLEAR, caret == anchor);
	DIM(search_items, S_AGAIN, !find_text[0]);
	for (i = 0; i < 4; i++)
		TICK(format_items, P_ALIGN + i, para->align == i);
	for (i = 0; i < 3; i++)
		TICK(format_items, P_SPACE + i, para->spacing == i);
	for (i = 0; i < FONT_COUNT; i++)
		TICK(font_items, N_FONT + i, face.font == i);
	TICK(style_items, Y_PLAIN, !face.style);
	TICK(style_items, Y_BOLD, face.style & S8_BOLD);
	TICK(style_items, Y_ITALIC, face.style & S8_ITALIC);
	TICK(style_items, Y_UNDERLINE, face.style & S8_UNDERLINE);
	TICK(style_items, Y_OUTLINE, face.style & S8_OUTLINE);
	TICK(style_items, Y_SHADOW, face.style & S8_SHADOW);
	TICK(style_items, Y_SMALL, face.scale < 2);
	TICK(style_items, Y_LARGE, face.scale > 1);
#undef DIM
#undef TICK
	s8_menus(menus, COUNT(menus));
}

static void menu(int item)
{
	static const int bits[] = { S8_BOLD, S8_ITALIC, S8_UNDERLINE,
				    S8_OUTLINE, S8_SHADOW };

	switch (item) {
	case F_NEW:
		do_new();
		break;
	case F_OPEN:
		do_open();
		break;
	case F_CLOSE:
	case F_QUIT:
		do_quit();
		break;
	case F_SAVE:
		save();
		break;
	case F_SAVE_AS:
		save_as();
		break;
	case F_SAVE_TEXT:
		save_as_text();
		break;
	case E_UNDO:
		do_undo();
		break;
	case E_CUT:
		do_copy();
		do_clear();
		break;
	case E_COPY:
		do_copy();
		break;
	case E_PASTE:
		do_paste();
		break;
	case E_CLEAR:
		do_clear();
		break;
	case E_SELECT_ALL:
		select_range(0, doc.len);
		break;
	case S_FIND:
		do_find();
		break;
	case S_AGAIN:
		find_next();
		break;
	case S_CHANGE:
		do_change_all();
		break;
	case Y_PLAIN:
		restyle(drop_style, 0xFF);
		break;
	case Y_SMALL:
	case Y_LARGE:
		restyle(use_scale, item == Y_LARGE ? 2 : 1);
		break;
	default:
		if (item >= P_ALIGN && item < P_ALIGN + 4) {
			change_paras(set_align, item - P_ALIGN);
		} else if (item >= P_SPACE && item < P_SPACE + 3) {
			change_paras(set_spacing, item - P_SPACE);
		} else if (item >= N_FONT && item < N_FONT + FONT_COUNT) {
			restyle(use_font, item - N_FONT);
		} else if (item >= Y_BOLD && item <= Y_SHADOW) {
			int bit = bits[item - Y_BOLD];

			restyle(caret_face().style & bit ? drop_style :
				add_style, bit);
		}
		break;
	}
	update_menus();
}

/* ---- events ---- */

static int window_event(S8Window *w, S8Event *ev)
{
	int in_text = ev->y >= RULER_H && ev->x < text_area().w;

	switch (ev->type) {
	case S8_EV_MOUSE_DOWN:
		if (ev->y < RULER_H)
			ruler_down(ev);
		else if (in_text)
			mouse(ev);
		return 1;
	case S8_EV_MOUSE_MOVE:
		s8_cursor(in_text ? S8_CURSOR_IBEAM : S8_CURSOR_ARROW);
		return 1;
	case S8_EV_KEY:
		key(ev);
		return 1;
	case S8_EV_CLOSE:
		do_quit();
		return 1;
	case S8_EV_SIZED:
		place_bar();
		return 1;
	case S8_EV_ACTIVE:
	case S8_EV_IDLE:
		/* The selection is lit and the caret shown only while the
		 * window is in front: those lines change, and no others. */
		if (lit != w->active) {
			lit = w->active;
			caret_show();
			redraw_lines(line_of(low()), line_of(high()));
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

	if (s8_init("Write", "write", 0)) {
		fprintf(stderr, "Write: the window server is not running\n");
		return 1;
	}
	layout_init();
	if (content_init(&doc)) {
		fprintf(stderr, "Write: no memory for a document\n");
		return 1;
	}
	small = s8_screen_w() < 600;
	win = s8_window_new(S8_WIN_DOCUMENT,
			    S8_WF_CLOSE | S8_WF_ZOOM | S8_WF_COLLAPSE |
			    S8_WF_GROW, small ? 20 : 70,
			    S8_MENUBAR_H + S8_TITLE_H + (small ? 6 : 24),
			    WIN_W, small ? 280 : 360, title);
	if (!win)
		return 1;
	win->draw = draw;
	win->event = window_event;
	lit = win->active;
	bar = s8_scrollbar(win, s8_rect(0, 0, 16, 16), 1, scrolled);
	s8_window_limits(win, WIN_W, 140, WIN_W, 0);
	layout_all();
	ruler_shows = doc.paras[0];
	place_bar();
	s8_on_event(app_event);
	s8_on_idle(blink, BLINK_MS);
	update_menus();
	if (argc > 1)
		load(argv[1]);
	s8_window_show(win, 1);
	s8_run();
	return 0;
}
